// dwc3_dev against a register model, one case per host unittest (tests/test_q8b_usb.py TestDwc3Dev).
// The model records every register write; DCTL.CSFTRST and DEPCMD.CMDACT clear on their own unless a case
// says otherwise, and events are injected into the event buffer as the hardware would write them.
#include "dwc3_dev.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace malum;

#define CHECK(expr)                                                                                          \
    do {                                                                                                     \
        if (!(expr)) {                                                                                       \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                          \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

constexpr uint32_t DCFG = 0xc700, DCTL = 0xc704, DEVTEN = 0xc708, DSTS = 0xc70c, DALEPENA = 0xc720;
constexpr uint32_t GCTL = 0xc110, GEVNTADRLO = 0xc400, GEVNTADRHI = 0xc404, GEVNTSIZ = 0xc408,
                   GEVNTCOUNT = 0xc40c;
constexpr uint32_t kRunStop = 1u << 31, kCsftrst = 1u << 30, kCmdAct = 1u << 10;
constexpr uint64_t kDmaPa = 0x80000000ull;

struct Write {
    bool core;
    uint32_t off, val;
};

std::map<uint32_t, uint32_t> g_core, g_qs;
std::vector<Write> g_writes;
bool g_csftrst_sticks = false;
bool g_never_halts = false; /* a core that keeps DEVCTRLHLT clear */
uint32_t g_evt_pos = 0, g_evt_pending = 0;
alignas(4096) uint8_t g_dma[malum::dwc3::kDmaBytes];
std::vector<std::string> g_calls;
uint32_t g_last_ticket = 0;
bool g_start_too_soon = false;
int g_end_pending_phys = -1;
uint32_t g_last_end_wait[32] = {};

constexpr uint32_t dep_cmd_reg(uint32_t phys) {
    return 0xc80cu + 0x10u * phys;
}

uint32_t g_dsts_reads_halted = 0; /* DSTS reads that saw HALTED, the wait connect(false) must do */
uint32_t core_rd(uint32_t off) noexcept {
    if (off == GEVNTCOUNT) return g_evt_pending;
    if (off == DSTS) { /* the controller halts once RUN_STOP is clear: DSTS.DEVCTRLHLT (bit 22) */
        /* the core halts once RUN_STOP is clear and every event is acknowledged (GEVNTCOUNT 0) */
        const bool halted = !(g_core[DCTL] & kRunStop) && g_evt_pending == 0 && !g_never_halts;
        const uint32_t v = (g_core[DSTS] & ~(1u << 22)) | (halted ? (1u << 22) : 0u);
        if (v & (1u << 22)) ++g_dsts_reads_halted;
        return v;
    }
    return g_core[off];
}
void core_wr(uint32_t off, uint32_t v) noexcept {
    g_writes.push_back({true, off, v});
    if (off >= 0xc800u && off < 0xca00u && (off & 0xfu) == 0xcu && (v & 0xfu) == 6u) {
        const uint32_t phys = (off - 0xc80cu) / 0x10u;
        /* a StartTransfer right after an EndTransfer on the same endpoint, without the wait, is an error */
        for (size_t i = g_writes.size() - 1; i-- > 0;)
            if (g_writes[i].core && g_writes[i].off == off) {
                if ((g_writes[i].val & 0xfu) == 8u && g_last_end_wait[phys] < 100u) g_start_too_soon = true;
                break;
            }
    }
    if (off >= 0xc800u && off < 0xca00u && (off & 0xfu) == 0xcu && (v & 0xfu) == 8u)
        g_end_pending_phys = static_cast<int>((off - 0xc80cu) / 0x10u),
        g_last_end_wait[g_end_pending_phys] = 0;
    if (off == DCTL && (v & kCsftrst) && !g_csftrst_sticks) v &= ~kCsftrst;
    if (off == GEVNTADRLO) g_evt_pos = 0; /* a new event buffer is written from its start */
    if (off >= 0xc800u && off < 0xca00u && (off & 0xfu) == 0xcu) {
        const uint32_t phys = (off - 0xc80cu) / 0x10u;
        /* DEPCMD reads back the parameter bits as written; StartTransfer returns its resource index. */
        v &= ~kCmdAct;
        if ((v & 0xfu) == 6u) v = (v & ~(0x7fu << 16)) | ((phys + 1u) << 16);
    }
    if (off == GEVNTCOUNT) {
        g_evt_pending -= v;
        g_evt_pos = (g_evt_pos + v) % 4096u;
        return;
    }
    g_core[off] = v;
}
uint32_t qs_rd(uint32_t off) noexcept {
    return g_qs[off];
}
void qs_wr(uint32_t off, uint32_t v) noexcept {
    g_writes.push_back({false, off, v});
    g_qs[off] = v;
}
void nop_sync(void *, uint32_t) noexcept {}
void nop() noexcept {}
/* Time waited after the last EndTransfer, per endpoint. */
void nop_delay(uint32_t us) noexcept {
    if (g_end_pending_phys >= 0) g_last_end_wait[g_end_pending_phys] += us;
}

void inject(uint32_t raw) {
    std::memcpy(g_dma + (g_evt_pos + g_evt_pending) % 4096u, &raw, 4);
    g_evt_pending += 4;
}
constexpr uint32_t dev_event(uint32_t type, uint32_t info = 0) {
    return 1u | (type << 8) | (info << 16);
}
constexpr uint32_t ep_event(uint32_t phys, uint32_t type, uint32_t status = 0, uint32_t param = 0) {
    return (phys << 1) | (type << 6) | (status << 12) | (param << 16);
}

dwc3::Env env() {
    return dwc3::Env{{core_rd, core_wr}, {qs_rd, qs_wr}, {g_dma, kDmaPa, sizeof(g_dma)}, nop_sync, nop, nop,
                     nop_delay};
}

/* Index of the first write to `off` with all of `bits` set, at or after `from`; -1 if none. */
int find(bool core, uint32_t off, uint32_t bits = 0, int from = 0) {
    for (size_t i = static_cast<size_t>(from); i < g_writes.size(); ++i)
        if (g_writes[i].core == core && g_writes[i].off == off && (g_writes[i].val & bits) == bits)
            return static_cast<int>(i);
    return -1;
}
/* DEPCMD writes for a physical endpoint, as (command code, par0). */
std::vector<std::pair<uint32_t, uint32_t>> cmds(uint32_t phys) {
    std::vector<std::pair<uint32_t, uint32_t>> out;
    for (size_t i = 0; i < g_writes.size(); ++i)
        if (g_writes[i].core && g_writes[i].off == dep_cmd_reg(phys)) {
            uint32_t par0 = 0;
            for (size_t j = i; j-- > 0;)
                if (g_writes[j].core && g_writes[j].off == dep_cmd_reg(phys) - 4u) {
                    par0 = g_writes[j].val;
                    break;
                }
            out.push_back({g_writes[i].val & 0xfu, par0});
        }
    return out;
}

bool init_sequence() {
    CHECK(dwc3::dev_init(env()));
    const int rst = find(true, DCTL, kCsftrst);
    const int gctl = find(true, GCTL);
    CHECK(rst >= 0 && gctl > rst && ((g_core[GCTL] >> 12) & 3u) == 2u);
    const int hs = find(false, 0x10, (1u << 20) | (1u << 28)), ss = find(false, 0x30, 1u << 24);
    CHECK(hs > gctl && ss > gctl);
    CHECK(find(true, DCFG) > gctl && (g_core[DCFG] & 7u) == 0u);
    CHECK(g_core[GEVNTADRLO] == static_cast<uint32_t>(kDmaPa) && g_core[GEVNTADRHI] == 0u);
    CHECK((g_core[GEVNTSIZ] & 0xffffu) == 4096u && !(g_core[GEVNTSIZ] & (1u << 31)));
    CHECK(g_core[DEVTEN] == 0x0fu); /* disconnect, reset, connect done, link state */
    const auto ep0 = cmds(0), ep1 = cmds(1);
    CHECK(ep0.size() >= 4 && ep0[0].first == 9u); /* DEPSTARTCFG, DEPCFG, DEPXFERCFG, STARTTRANSFER */
    CHECK(ep0[1].first == 1u && ep1.size() >= 2 && ep1[0].first == 1u);
    CHECK(ep0[2].first == 2u && ep1[1].first == 2u);
    CHECK(ep0.back().first == 6u); /* the first setup TRB */
    CHECK((g_core[DALEPENA] & 3u) == 3u);
    CHECK(find(true, DCTL, kRunStop) < 0);
    dwc3::dev_backend().connect(true);
    CHECK(find(true, DCTL, kRunStop) >= 0);
    return true;
}

bool soft_reset_timeout_is_bounded() {
    g_csftrst_sticks = true;
    CHECK(!dwc3::dev_init(env()));
    CHECK(find(true, DCTL, kRunStop) < 0);
    CHECK(cmds(0).empty());
    return true;
}

bool full_speed_uses_mps_64() {
    CHECK(dwc3::dev_init(env()));
    g_core[DSTS] = 1u; /* CONNECTSPD full speed */
    inject(dev_event(2));
    dwc3::dev_poll();
    CHECK(!g_calls.empty() && g_calls.back() == "connect_done 1");
    CHECK(dwc3::dev_backend().activate(0x81, 2, 512));
    const auto ep3 = cmds(3);
    CHECK(!ep3.empty() && ep3[0].first == 1u && ((ep3[0].second >> 3) & 0x7ffu) == 64u);
    return true;
}

bool reset_returns_ep0_to_setup() {
    CHECK(dwc3::dev_init(env()));
    const size_t starts = cmds(0).size();
    inject(ep_event(0, 1)); /* setup TRB completes */
    dwc3::dev_poll();
    CHECK(!g_calls.empty() && g_calls.back().rfind("setup", 0) == 0);
    inject(dev_event(1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "reset");
    const auto ep0 = cmds(0);
    CHECK(ep0.size() > starts && ep0.back().first == 6u);
    CHECK((g_core[DCFG] & (0x7fu << 3)) == 0u);
    return true;
}

/* Before power goes away (shutdown_q8b) the gadget leaves the bus: RUN_STOP clear, then the wait for
 * DSTS.DEVCTRLHLT, as Linux's dwc3_gadget_run_stop(false). */
bool disconnect_halts_the_controller() {
    CHECK(dwc3::dev_init(env()));
    dwc3::dev_backend().connect(true);
    CHECK(g_core[DCTL] & kRunStop);
    g_dsts_reads_halted = 0;
    dwc3::dev_backend().connect(false);
    CHECK(!(g_core[DCTL] & kRunStop));
    CHECK(g_dsts_reads_halted >= 1u);
    return true;
}

/* shutdown_q8b: halt() acknowledges the events that hold the halt off, and the gadget stays off the bus. */
bool halt_acks_events_and_latches() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    hw.connect(true);
    inject(dev_event(0));
    inject(dev_event(4));
    CHECK(hw.halt());
    CHECK(!(g_core[DCTL] & kRunStop) && g_evt_pending == 0);
    const size_t before = g_writes.size();
    hw.connect(true); /* the stack asking to go on the bus again, e.g. a racing goOnBus */
    CHECK(!(g_core[DCTL] & kRunStop));
    for (size_t i = before; i < g_writes.size(); ++i)
        CHECK(!(g_writes[i].core && g_writes[i].off == DCTL && (g_writes[i].val & kRunStop)));
    return true;
}

/* No DEVCTRLHLT in time: a core soft reset stops the DMA, and halt() says the halt was not clean. */
bool halt_falls_back_to_soft_reset() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    hw.connect(true);
    g_never_halts = true;
    const size_t before = g_writes.size();
    CHECK(!hw.halt());
    bool reset = false;
    for (size_t i = before; i < g_writes.size(); ++i)
        reset |= g_writes[i].core && g_writes[i].off == DCTL && (g_writes[i].val & kCsftrst);
    CHECK(reset && !(g_core[DCTL] & kRunStop));
    return true;
}

bool disconnect_ends_transfers() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    CHECK(hw.activate(0x81, 2, 512));
    CHECK(hw.queue(0x81, 0x90000000ull, 1500, false));
    CHECK(cmds(3).back().first == 6u);
    inject(dev_event(0));
    dwc3::dev_poll();
    CHECK(cmds(3).back().first == 8u); /* ENDTRANSFER */
    int cable_off = 0;
    for (const auto &c : g_calls)
        cable_off += c == "cable 0";
    CHECK(cable_off == 1);
    return true;
}

/* No host: off the bus after kQuietMs, back kOffBusMs later; after kQuickReplugs attempts the slow pace. */
bool silent_host_replugs() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    for (uint32_t i = 0; i < 2 * dwc3::kQuietMs; ++i)
        CHECK(!dwc3::dev_poll()); /* off the bus: nothing to watch */
    hw.connect(true);
    uint32_t replugs = 0, off = 0;
    for (uint32_t i = 0; i < 100000u; ++i) {
        replugs += dwc3::dev_poll();
        off += !(g_core[DCTL] & kRunStop);
    }
    CHECK(replugs == dwc3::kQuickReplugs);
    CHECK(off == replugs * dwc3::kOffBusMs);
    CHECK(g_core[DCTL] & kRunStop);
    int resets = 0;
    for (const auto &w : g_writes)
        resets += w.core && w.off == DCTL && (w.val & kCsftrst);
    CHECK(resets == 1 + int(replugs)); /* the controller is started anew each time */
    int on = 0, gone = 0;
    for (const auto &c : g_calls)
        on += c == "cable 1", gone += c == "cable 0";
    CHECK(on == int(replugs) && gone == int(replugs));
    return true;
}
/* An address and running frames: left alone. The frames stop: replug. halt(): never back on the bus. */
bool live_host_is_left_alone() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    hw.connect(true);
    hw.set_address(5);
    CHECK(hw.activate(0x81, 2, 512));
    for (uint32_t t = 1; t <= 2; ++t) {
        CHECK(hw.queue(0x81, 0x90000000ull, 100, false));
        inject(ep_event(3, 1));
        (void)dwc3::dev_poll();
        CHECK(g_last_ticket == t);
    }
    for (uint32_t i = 0; i < 3 * dwc3::kQuietMs; ++i) {
        g_core[DSTS] = (g_core[DSTS] & ~(0x3fffu << 3)) | ((i * 8u) & 0x3fffu) << 3;
        CHECK(!dwc3::dev_poll());
    }
    uint32_t replugs = 0;
    for (uint32_t i = 0; i < dwc3::kQuietMs + 100u; ++i)
        replugs += dwc3::dev_poll();
    CHECK(replugs == 1u && !(g_core[DCTL] & kRunStop) && !(g_core[DCFG] & (0x7fu << 3)));
    for (uint32_t i = 0; i < dwc3::kOffBusMs; ++i)
        (void)dwc3::dev_poll();
    CHECK(g_core[DCTL] & kRunStop);
    CHECK(hw.activate(0x81, 2, 512) && hw.queue(0x81, 0x90000000ull, 100, false));
    inject(ep_event(3, 1));
    (void)dwc3::dev_poll();
    CHECK(g_last_ticket == 3u); /* two starts before the restart: the count goes on */
    (void)hw.halt();
    for (uint32_t i = 0; i < 2 * dwc3::kQuietMs; ++i)
        CHECK(!dwc3::dev_poll());
    CHECK(!(g_core[DCTL] & kRunStop));
    return true;
}

/* The host is there and sends frames, but gave up before it opened the network's bulk endpoints: replug. */
bool half_configured_host_replugs() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    hw.connect(true);
    hw.set_address(5);
    CHECK(hw.activate(0x82, 3, 16)); /* the notification endpoint alone is not a network */
    uint32_t replugs = 0;
    for (uint32_t i = 0; i < dwc3::kQuietMs + 100u; ++i) {
        g_core[DSTS] = (g_core[DSTS] & ~(0x3fffu << 3)) | ((i * 8u) & 0x3fffu) << 3;
        replugs += dwc3::dev_poll();
    }
    CHECK(replugs == 1u);
    return true;
}

/* GET_DESCRIPTOR(device, 18): setup, IN data, then the OUT status only after XferNotReady(Status). */
bool control_in_transfer() {
    CHECK(dwc3::dev_init(env()));
    const uint8_t setup[8] = {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00};
    std::memcpy(g_dma + 4096 + 2048, setup, 8);
    inject(ep_event(0, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "setup 80 06");
    const auto hw = dwc3::dev_backend();
    CHECK(hw.queue(0x80, 0x90000000ull, 18, false));
    CHECK(cmds(1).back().first == 6u);
    uint32_t trb[4];
    std::memcpy(trb, g_dma + 4096 + 64, 16);
    CHECK(((trb[3] >> 4) & 0x3fu) == 5u && trb[2] == 18u); /* ControlData, 18 bytes */
    trb[2] = 0;                                            /* all moved */
    std::memcpy(g_dma + 4096 + 64, trb, 16);
    inject(ep_event(1, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "complete 128 18 ok" && g_last_ticket == 1u); /* first start on phys 1 */
    const size_t before = cmds(0).size();
    CHECK(hw.queue(0x00, 0x90000000ull, 0, false));
    CHECK(cmds(0).size() == before); /* not before XferNotReady(Status) */
    inject(ep_event(0, 3, 2));
    dwc3::dev_poll();
    CHECK(cmds(0).size() == before + 1 && cmds(0).back().first == 6u);
    std::memcpy(trb, g_dma + 4096, 16);
    CHECK(((trb[3] >> 4) & 0x3fu) == 4u); /* ControlStatus3 */
    inject(ep_event(0, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "complete 0 0 ok" && g_last_ticket == 1u); /* first start on phys 0 */
    hw.ep0_idle();
    std::memcpy(trb, g_dma + 4096, 16);
    CHECK(((trb[3] >> 4) & 0x3fu) == 2u && cmds(0).back().first == 6u); /* the next setup */
    return true;
}

/* Final review M2: control IN data shorter than wLength and a whole number of packets ends with a zero-length
 * packet: a chained ControlData TRB pair, the length counted from the first TRB. */
bool control_in_zlp() {
    constexpr uint32_t kLst = 1u << 1, kChn = 1u << 2, kIoc = 1u << 11; /* TRB control (dwc3 databook) */
    CHECK(dwc3::dev_init(env()));
    const uint8_t setup[8] = {0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 0xff, 0x00}; /* wLength 255 */
    std::memcpy(g_dma + 4096 + 2048, setup, 8);
    inject(ep_event(0, 1));
    dwc3::dev_poll();
    const auto hw = dwc3::dev_backend();
    CHECK(hw.queue(0x80, 0x90000000ull, 64, true));
    uint32_t t0[4], t1[4];
    std::memcpy(t0, g_dma + 4096 + 64, 16);
    std::memcpy(t1, g_dma + 4096 + 64 + 16, 16);
    CHECK(((t0[3] >> 4) & 0x3fu) == 5u && t0[2] == 64u);
    CHECK((t0[3] & kChn) && !(t0[3] & kLst) && !(t0[3] & kIoc));
    CHECK(((t1[3] >> 4) & 0x3fu) == 5u && t1[2] == 0u && (t1[3] & kLst) && (t1[3] & kIoc));
    t0[2] = 0;
    std::memcpy(g_dma + 4096 + 64, t0, 16);
    inject(ep_event(1, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "complete 128 64 ok");
    return true;
}

/* The StartTransfer parameter 1 (TRB address low word) last written for an endpoint. */
uint32_t last_start_trb(uint32_t phys) {
    uint32_t par1 = 0;
    for (size_t i = 0; i < g_writes.size(); ++i) {
        if (g_writes[i].core && g_writes[i].off == dep_cmd_reg(phys) - 8u) par1 = g_writes[i].val;
    }
    return par1;
}

/* Review finding 1: an endpoint pair's TRBs must not share a 64-byte cache line (no dma-coherent). */
bool trbs_do_not_share_cache_lines() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    CHECK(hw.activate(0x02, 2, 512) && hw.activate(0x82, 2, 512));
    CHECK(hw.queue(0x02, 0x90000000ull, 512, false) && hw.queue(0x82, 0x90010000ull, 512, false));
    const uint32_t out = last_start_trb(4), in = last_start_trb(5);
    CHECK(out % 64u == 0u && in % 64u == 0u && out / 64u != in / 64u);
    return true;
}

/* Review finding 2: only StartTransfer yields the resource index EndTransfer must name. */
bool resource_survives_other_commands() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    CHECK(hw.activate(0x81, 2, 512));
    CHECK(hw.queue(0x81, 0x90000000ull, 1500, false));
    hw.stall(0x81, true);
    hw.stall(0x81, false);
    hw.abort(0x81);
    uint32_t end = 0;
    for (const auto &w : g_writes)
        if (w.core && w.off == dep_cmd_reg(3) && (w.val & 0xfu) == 8u) end = w.val;
    CHECK(((end >> 16) & 0x7fu) == 4u); /* the model's resource for physical endpoint 3 */
    return true;
}

/* Review finding 3: no StartTransfer right after an EndTransfer; an armed setup TRB survives a reset. */
bool end_transfer_is_waited_for() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    CHECK(hw.activate(0x81, 2, 512));
    CHECK(hw.queue(0x81, 0x90000000ull, 1500, false));
    hw.abort(0x81);
    CHECK(hw.queue(0x81, 0x90000000ull, 1500, false));
    CHECK(!g_start_too_soon);
    const size_t ep0_cmds = cmds(0).size();
    inject(dev_event(1)); /* reset while the first setup TRB is armed */
    dwc3::dev_poll();
    CHECK(cmds(0).size() == ep0_cmds);
    CHECK(!g_start_too_soon);
    return true;
}

/* Final review M5: reactivating an endpoint with a transfer running ends that transfer first. */
bool activate_ends_running_transfer() {
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    CHECK(hw.activate(0x81, 2, 512));
    CHECK(hw.queue(0x81, 0x90000000ull, 1500, false));
    const uint32_t phys = 3; /* 0x81 */
    const size_t before = cmds(phys).size();
    CHECK(hw.activate(0x81, 2, 512));
    CHECK(cmds(phys).size() > before && cmds(phys)[before].first == 8u); /* EndTransfer before SetEpConfig */
    CHECK(hw.queue(0x81, 0x90000000ull, 1500, false));
    CHECK(!g_start_too_soon);
    return true;
}

/* Final review M8: a bulk IN transfer of whole packets is a Normal TRB chained to a zero-length one. */
bool bulk_in_zlp_pair() {
    constexpr uint32_t kLst = 1u << 1, kChn = 1u << 2, kIoc = 1u << 11;
    CHECK(dwc3::dev_init(env()));
    const auto hw = dwc3::dev_backend();
    CHECK(hw.activate(0x81, 2, 512));
    CHECK(hw.queue(0x81, 0x90000000ull, 1024, true));
    const uint32_t phys = 3;
    uint32_t t0[4], t1[4];
    std::memcpy(t0, g_dma + 4096 + 64 * phys, 16);
    std::memcpy(t1, g_dma + 4096 + 64 * phys + 16, 16);
    CHECK(((t0[3] >> 4) & 0x3fu) == 1u && t0[2] == 1024u && (t0[3] & kChn) && !(t0[3] & (kLst | kIoc)));
    CHECK(((t1[3] >> 4) & 0x3fu) == 1u && t1[2] == 0u && (t1[3] & kLst) && (t1[3] & kIoc));
    t0[2] = 0;
    std::memcpy(g_dma + 4096 + 64 * phys, t0, 16);
    inject(ep_event(phys, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "complete 129 1024 ok");
    CHECK(hw.queue(0x81, 0x90000000ull, 1000, false)); /* not whole packets: one TRB, last */
    std::memcpy(t0, g_dma + 4096 + 64 * phys, 16);
    CHECK(t0[2] == 1000u && (t0[3] & kLst) && !(t0[3] & kChn));
    return true;
}

/* Final review M8: a control OUT data stage takes whole packets and reports the bytes that came. */
bool control_out_data_stage() {
    CHECK(dwc3::dev_init(env()));
    const uint8_t setup[8] = {0x21, 0x20, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00}; /* class OUT, 7 bytes */
    std::memcpy(g_dma + 4096 + 2048, setup, 8);
    inject(ep_event(0, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "setup 21 20");
    const auto hw = dwc3::dev_backend();
    CHECK(!hw.queue(0x80, 0x90000000ull, 7, false)); /* wrong direction for this setup */
    CHECK(hw.queue(0x00, 0x90000000ull, 7, false));
    uint32_t t[4];
    std::memcpy(t, g_dma + 4096, 16);
    CHECK(((t[3] >> 4) & 0x3fu) == 5u && t[2] == 64u); /* ControlData, one whole packet */
    t[2] = 64u - 7u;
    std::memcpy(g_dma + 4096, t, 16);
    inject(ep_event(0, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "complete 0 7 ok");
    return true;
}

struct Case {
    const char *name;
    bool (*fn)();
};

const Case kCases[] = {
    {"init_sequence", init_sequence},
    {"soft_reset_timeout_is_bounded", soft_reset_timeout_is_bounded},
    {"full_speed_uses_mps_64", full_speed_uses_mps_64},
    {"reset_returns_ep0_to_setup", reset_returns_ep0_to_setup},
    {"disconnect_halts_the_controller", disconnect_halts_the_controller},
    {"halt_acks_events_and_latches", halt_acks_events_and_latches},
    {"halt_falls_back_to_soft_reset", halt_falls_back_to_soft_reset},
    {"disconnect_ends_transfers", disconnect_ends_transfers},
    {"silent_host_replugs", silent_host_replugs},
    {"live_host_is_left_alone", live_host_is_left_alone},
    {"half_configured_host_replugs", half_configured_host_replugs},
    {"control_in_transfer", control_in_transfer},
    {"control_in_zlp", control_in_zlp},
    {"activate_ends_running_transfer", activate_ends_running_transfer},
    {"bulk_in_zlp_pair", bulk_in_zlp_pair},
    {"control_out_data_stage", control_out_data_stage},
    {"trbs_do_not_share_cache_lines", trbs_do_not_share_cache_lines},
    {"resource_survives_other_commands", resource_survives_other_commands},
    {"end_transfer_is_waited_for", end_transfer_is_waited_for},
};

} // namespace

/* usbdev_q8b's side, recorded. */
namespace malum::usbdev_q8b {
void on_cable(bool attached) noexcept {
    g_calls.push_back(attached ? "cable 1" : "cable 0");
}
void on_reset() noexcept {
    g_calls.push_back("reset");
}
void on_connect_done(uint32_t speed) noexcept {
    g_calls.push_back("connect_done " + std::to_string(speed));
}
void on_setup(const uint8_t setup[8]) noexcept {
    char b[32];
    std::snprintf(b, sizeof(b), "setup %02x %02x", setup[0], setup[1]);
    g_calls.push_back(b);
}
void on_complete(uint8_t addr, uint32_t actual, bool ok, uint32_t ticket) noexcept {
    g_last_ticket = ticket;
    g_calls.push_back("complete " + std::to_string(addr) + " " + std::to_string(actual) +
                      (ok ? " ok" : " err"));
}
} // namespace malum::usbdev_q8b

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    for (const Case &c : kCases)
        if (std::strcmp(c.name, argv[1]) == 0) return c.fn() ? 0 : 1;
    std::fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
