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

using namespace ravyn;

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
uint32_t g_evt_pos = 0, g_evt_pending = 0;
alignas(4096) uint8_t g_dma[ravyn::dwc3::kDmaBytes];
std::vector<std::string> g_calls;

constexpr uint32_t dep_cmd_reg(uint32_t phys) {
    return 0xc80cu + 0x10u * phys;
}

uint32_t core_rd(uint32_t off) noexcept {
    if (off == GEVNTCOUNT) return g_evt_pending;
    return g_core[off];
}
void core_wr(uint32_t off, uint32_t v) noexcept {
    g_writes.push_back({true, off, v});
    if (off == DCTL && (v & kCsftrst) && !g_csftrst_sticks) v &= ~kCsftrst;
    if (off >= 0xc800u && off < 0xca00u && (off & 0xfu) == 0xcu) {
        const uint32_t phys = (off - 0xc80cu) / 0x10u;
        v = (v & ~kCmdAct) | (phys << 16); /* resource index = physical endpoint */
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
void nop_delay(uint32_t) noexcept {}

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

/* GET_DESCRIPTOR(device, 18): setup, IN data, then the OUT status only after XferNotReady(Status). */
bool control_in_transfer() {
    CHECK(dwc3::dev_init(env()));
    const uint8_t setup[8] = {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00};
    std::memcpy(g_dma + 4096 + 1024, setup, 8);
    inject(ep_event(0, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "setup 80 06");
    const auto hw = dwc3::dev_backend();
    CHECK(hw.queue(0x80, 0x90000000ull, 18, false));
    CHECK(cmds(1).back().first == 6u);
    uint32_t trb[4];
    std::memcpy(trb, g_dma + 4096 + 32, 16);
    CHECK(((trb[3] >> 4) & 0x3fu) == 5u && trb[2] == 18u); /* ControlData, 18 bytes */
    trb[2] = 0;                                            /* all moved */
    std::memcpy(g_dma + 4096 + 32, trb, 16);
    inject(ep_event(1, 1));
    dwc3::dev_poll();
    CHECK(g_calls.back() == "complete 128 18 ok");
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
    CHECK(g_calls.back() == "complete 0 0 ok");
    hw.ep0_idle();
    std::memcpy(trb, g_dma + 4096, 16);
    CHECK(((trb[3] >> 4) & 0x3fu) == 2u && cmds(0).back().first == 6u); /* the next setup */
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
    {"disconnect_ends_transfers", disconnect_ends_transfers},
    {"control_in_transfer", control_in_transfer},
};

} // namespace

/* usbdev_q8b's side, recorded. */
namespace ravyn::usbdev_q8b {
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
void on_complete(uint8_t addr, uint32_t actual, bool ok) noexcept {
    g_calls.push_back("complete " + std::to_string(addr) + " " + std::to_string(actual) +
                      (ok ? " ok" : " err"));
}
} // namespace ravyn::usbdev_q8b

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    for (const Case &c : kCases)
        if (std::strcmp(c.name, argv[1]) == 0) return c.fn() ? 0 : 1;
    std::fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
