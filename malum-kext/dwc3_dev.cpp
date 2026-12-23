/* DWC3 device mode for the Q8B USB gadget: the UsbHw backend under usbdev_q8b. Register and field facts follow
 * Linux drivers/usb/dwc3/core.h and gadget.h (facts only, no code taken); the control-transfer phases follow
 * the databook as Linux documents it: the data stage starts when the function queues it, the status stage
 * only after the controller reported XferNotReady(Status).
 *
 * DMA area layout: event buffer (4 KiB), two TRBs per physical endpoint, the 8-byte setup packet. */

#include "dwc3_dev.hpp"
#include "dwc3_proto.hpp"

namespace malum::dwc3 {

namespace {

using usbdev_q8b::UsbHw;

constexpr uint32_t GCTL = 0xc110u, GUSB2PHYCFG = 0xc200u, GEVNTADRLO = 0xc400u, GEVNTADRHI = 0xc404u, GEVNTSIZ = 0xc408u,
                   GEVNTCOUNT = 0xc40cu, DCFG = 0xc700u, DCTL = 0xc704u, DEVTEN = 0xc708u, DSTS = 0xc70cu,
                   DALEPENA = 0xc720u;
constexpr uint32_t kGctlPrtcapMask = 3u << 12, kGctlPrtcapDevice = 2u << 12;
constexpr uint32_t kDctlRunStop = 1u << 31, kDctlCsftrst = 1u << 30;
constexpr uint32_t kDcfgSpeedMask = 7u, kDcfgDevaddrMask = 0x7fu << 3;
constexpr uint32_t kDstsHalted = 1u << 22;
constexpr uint32_t kDevtenDisconnect = 1u << 0, kDevtenReset = 1u << 1, kDevtenConnectDone = 1u << 2,
                   kDevtenLinkState = 1u << 3;
constexpr uint32_t kCmdAct = 1u << 10;
/* Qualcomm qscratch (Linux dwc3-qcom.c): VBUS valid and session valid forced, SuperSpeed lane power present. */
constexpr uint32_t QS_HS_PHY_CTRL = 0x10u, QS_SS_PHY_CTRL = 0x30u;
constexpr uint32_t kQsUtmiVbusValid = 1u << 20, kQsSwSessvldSel = 1u << 28, kQsLane0PwrPresent = 1u << 24;

constexpr uint32_t kEventBytes = 4096u;
/* 64 bytes (one cache line) per physical endpoint: the controller is not coherent, so two endpoints' TRBs must
 * never share a line that one side's clean could write back over the other's completion. */
constexpr uint32_t kTrbStride = 64u, kTrbOffset = 4096u, kSetupOffset = kTrbOffset + 32u * kTrbStride;
constexpr uint32_t kEndTransferWaitUs = 100u; /* databook, as Linux documents it: EndTransfer without IOC */
constexpr uint32_t kPollStepUs = 100u, kPollSteps = 1000u; /* 100 ms */
constexpr uint32_t kCmdSteps = 1000u;                      /* 1 ms at 1 us */
constexpr uint32_t kChunk = 32u;                           /* events handled per locked pass */

enum class Ep0 : uint8_t { Idle, Setup, Data, StatusWait, Status };

struct EpState {
    bool active, busy;
    uint8_t type, resource;
    uint16_t mps;
    uint32_t req_len, trb_len;
    uint32_t starts; /* accepted queue calls: the completion ticket (usb_hw.hpp on_complete) */
};

struct Action {
    enum Kind : uint8_t { Cable, Reset, ConnectDone, Setup, Complete } kind;
    uint8_t addr;
    bool ok;
    uint32_t value, ticket;
    uint8_t setup[8];
};

Env g_env{};
bool g_ready = false, g_cable_pending = false;
bool g_stopped = false; /* hw_halt ran: the gadget never goes back on the bus */
EpState g_ep[32]{};
uint32_t g_evt_pos = 0, g_dsts_speed = 0;
uint32_t g_ticks = 0, g_frame = 0, g_quiet = 0, g_replugs = 0, g_off_bus = 0; /* host watch, in dev_poll calls */
Ep0 g_ep0 = Ep0::Idle;
Ep0Plan g_plan{};
bool g_status_ready = false, g_status_req = false;
uint8_t g_status_addr = 0;

uint32_t rd(uint32_t off) noexcept {
    return g_env.core.rd(off);
}
void wr(uint32_t off, uint32_t v) noexcept {
    g_env.core.wr(off, v);
}
uint8_t phys_of(uint8_t addr) noexcept {
    return phys_ep(addr & 0x0fu, (addr & 0x80u) != 0);
}
uint8_t addr_of(uint8_t phys) noexcept {
    return static_cast<uint8_t>((phys >> 1) | ((phys & 1u) << 7));
}
Trb *trbs(uint8_t phys) noexcept {
    return reinterpret_cast<Trb *>(g_env.dma.va + kTrbOffset + kTrbStride * phys);
}
uint64_t trb_pa(uint8_t phys) noexcept {
    return g_env.dma.pa + kTrbOffset + kTrbStride * phys;
}
uint16_t ep0_mps() noexcept {
    return g_dsts_speed >= 4u ? 512u : 64u;
}
uint32_t round_up(uint32_t len, uint16_t mps) noexcept {
    return mps ? (len + mps - 1u) / mps * mps : len;
}

/* Polls until (reg & mask) == want, at most kPollSteps * kPollStepUs. */
bool poll(uint32_t off, uint32_t mask, uint32_t want) noexcept {
    for (uint32_t i = 0; i < kPollSteps; ++i) {
        if ((rd(off) & mask) == want) return true;
        g_env.delay_us(kPollStepUs);
    }
    return (rd(off) & mask) == want;
}

/* DEPCMDPAR2/1/0 then DEPCMD; true when CMDACT cleared with status 0. */
bool dep_cmd(uint8_t phys, const DepCmd &c) noexcept {
    const uint32_t base = 0xc800u + 0x10u * phys;
    wr(base + 0x0u, c.par2);
    wr(base + 0x4u, c.par1);
    wr(base + 0x8u, c.par0);
    wr(base + 0xcu, c.cmd);
    for (uint32_t i = 0; i < kCmdSteps; ++i) {
        const uint32_t v = rd(base + 0xcu);
        if (!(v & kCmdAct)) {
            if ((c.cmd & 0xfu) == 6u)
                g_ep[phys].resource = static_cast<uint8_t>((v >> 16) & 0x7fu); /* StartTransfer */
            return ((v >> 12) & 0xfu) == 0u;
        }
        g_env.delay_us(1u);
    }
    return false;
}

bool start_trbs(uint8_t phys, uint32_t count) noexcept {
    g_env.sync(trbs(phys), 16u * count);
    g_ep[phys].busy = dep_cmd(phys, start_transfer(trb_pa(phys)));
    return g_ep[phys].busy;
}

void end_transfer_on(uint8_t phys) noexcept {
    if (!g_ep[phys].busy) return;
    DepCmd c = end_transfer(g_ep[phys].resource, true);
    c.cmd &= ~(1u << 8); /* no CMDIOC: wait the fixed time instead of the CmdComplete event */
    (void)dep_cmd(phys, c);
    g_env.delay_us(kEndTransferWaitUs); /* before the next StartTransfer on this endpoint */
    g_ep[phys].busy = false;
}

/* The next setup packet: an 8-byte ControlSetup TRB on physical endpoint 0. */
void arm_setup() noexcept {
    if (g_ep0 == Ep0::Setup && g_ep[0].busy) { /* already waiting for a setup packet: keep that TRB */
        g_status_ready = g_status_req = false;
        return;
    }
    end_transfer_on(0);
    end_transfer_on(1);
    trbs(0)[0] = make_trb(g_env.dma.pa + kSetupOffset, 8u, TrbType::ControlSetup, true, true, false);
    g_ep[0].req_len = g_ep[0].trb_len = 8u;
    g_ep0 = start_trbs(0, 1) ? Ep0::Setup : Ep0::Idle;
    g_status_ready = g_status_req = false;
}

void start_status() noexcept {
    const uint8_t phys = g_plan.status_in ? 1u : 0u;
    trbs(phys)[0] = make_trb(g_env.dma.pa + kSetupOffset, 0u, g_plan.status_type, true, true, false);
    g_ep[phys].req_len = g_ep[phys].trb_len = 0u;
    if (start_trbs(phys, 1)) g_ep0 = Ep0::Status;
}

void end_all(bool include_ep0) noexcept {
    for (uint8_t phys = include_ep0 ? 0u : 2u; phys < 32u; ++phys)
        end_transfer_on(phys);
}

uint32_t usb_speed() noexcept {
    switch (g_dsts_speed) {
    case 1u:
        return 1u; /* full */
    case 4u:
    case 5u:
        return 3u; /* SuperSpeed (Plus) */
    default:
        return 2u; /* high */
    }
}

/* ---- UsbHw ---- */

struct Locked {
    Locked() noexcept { g_env.lock(); }
    ~Locked() { g_env.unlock(); }
};

bool hw_activate(uint8_t addr, uint8_t type, uint16_t mps) noexcept {
    Locked l;
    const uint8_t phys = phys_of(addr), num = addr & 0x0fu;
    if (num == 0u) return true;
    if (type == 2u) mps = g_dsts_speed == 1u ? 64u : g_dsts_speed >= 4u ? 1024u : 512u;
    if (type == 3u && g_dsts_speed == 1u && mps > 64u) mps = 64u;
    const bool in = (addr & 0x80u) != 0;
    if (g_ep[phys].busy) end_transfer_on(phys); /* M5: reconfigured while a transfer runs */
    if (!dep_cmd(phys, depcfg(phys, type, mps, in ? num : 0u, 0u, false)) || !dep_cmd(phys, depxfercfg()))
        return false;
    wr(DALEPENA, rd(DALEPENA) | (1u << phys));
    g_ep[phys] = EpState{true, false, type, g_ep[phys].resource, mps, 0u, 0u, g_ep[phys].starts};
    return true;
}

void hw_abort(uint8_t addr) noexcept {
    Locked l;
    if ((addr & 0x0fu) == 0u)
        arm_setup();
    else
        end_transfer_on(phys_of(addr));
}

void hw_deactivate(uint8_t addr) noexcept {
    hw_abort(addr);
    Locked l;
    const uint8_t phys = phys_of(addr);
    if (phys < 2u) return;
    wr(DALEPENA, rd(DALEPENA) & ~(1u << phys));
    g_ep[phys].active = false;
}

bool queue_ep0(uint8_t addr, uint64_t dma, uint32_t len, bool zlp) noexcept {
    const bool in = (addr & 0x80u) != 0;
    if (g_ep0 == Ep0::Data && in == g_plan.data_in) {
        const uint8_t phys = in ? 1u : 0u;
        const bool extra = in && zlp; /* IN data short of wLength in whole packets ends with a zero-length one */
        const uint32_t trb_len = in ? len : round_up(len, ep0_mps());
        trbs(phys)[0] = make_trb(dma, trb_len, TrbType::ControlData, !extra, !extra, extra);
        if (extra) trbs(phys)[1] = make_trb(dma, 0u, TrbType::ControlData, true, true, false);
        g_ep[phys].req_len = len;
        g_ep[phys].trb_len = trb_len;
        if (!start_trbs(phys, extra ? 2u : 1u)) return false;
        ++g_ep[phys].starts;
        return true;
    }
    if (g_ep0 == Ep0::StatusWait && len == 0u && in == g_plan.status_in) {
        g_status_req = true;
        g_status_addr = addr;
        ++g_ep[phys_of(addr)].starts;
        if (g_status_ready) start_status();
        return true;
    }
    return false;
}

bool hw_queue(uint8_t addr, uint64_t dma, uint32_t len, bool zlp) noexcept {
    Locked l;
    if ((addr & 0x0fu) == 0u) return queue_ep0(addr, dma, len, zlp);
    const uint8_t phys = phys_of(addr);
    EpState &e = g_ep[phys];
    if (!e.active || e.busy) return false;
    const bool in = (addr & 0x80u) != 0, extra = in && zlp;
    e.req_len = len;
    e.trb_len = in ? len : round_up(len, e.mps); /* an OUT TRB takes whole packets */
    trbs(phys)[0] = make_trb(dma, e.trb_len, TrbType::Normal, !extra, !extra, extra);
    if (extra) trbs(phys)[1] = make_trb(dma, 0u, TrbType::Normal, true, true, false);
    if (!start_trbs(phys, extra ? 2u : 1u)) return false;
    ++e.starts;
    return true;
}

void hw_stall(uint8_t addr, bool on) noexcept {
    Locked l;
    if ((addr & 0x0fu) == 0u) {
        if (on) {
            (void)dep_cmd(0, set_stall()); /* a control endpoint clears its own stall at the next setup */
            g_ep[0].busy = g_ep[1].busy = false;
            arm_setup();
        }
        return;
    }
    (void)dep_cmd(phys_of(addr), on ? set_stall() : clear_stall());
}

void hw_set_address(uint8_t addr) noexcept {
    Locked l;
    wr(DCFG, (rd(DCFG) & ~kDcfgDevaddrMask) | (static_cast<uint32_t>(addr & 0x7fu) << 3));
}

void hw_connect(bool on) noexcept {
    Locked l;
    if (on && g_stopped) return; /* tested under the same lock hw_halt sets it under: no racing reconnect */
    const uint32_t dctl = rd(DCTL) & ~kDctlCsftrst;
    wr(DCTL, on ? (dctl | kDctlRunStop) : (dctl & ~kDctlRunStop));
    if (!on) (void)poll(DSTS, kDstsHalted, kDstsHalted);
}

void hw_ep0_idle() noexcept {
    Locked l;
    if (g_ep0 == Ep0::Idle) arm_setup();
}

void hw_ready() noexcept {
    Locked l;
    g_cable_pending = true; /* VBUS is forced valid: the cable is reported from the poll thread */
}

/* ---- events ---- */

void push(Action *out, uint32_t &n, Action a) noexcept {
    if (n < 2u * kChunk) out[n++] = a;
}

void device_event(const Event &e, Action *out, uint32_t &n) noexcept {
    switch (e.type) {
    case kDevEvtDisconnect:
        end_all(false);
        wr(DCFG, rd(DCFG) & ~kDcfgDevaddrMask);
        arm_setup();
        push(out, n, Action{Action::Cable, 0, false, 0, 0, {}});
        push(out, n, Action{Action::Cable, 0, true, 1, 0, {}}); /* ready for the next host */
        break;
    case kDevEvtReset:
        end_all(false);
        wr(DCFG, rd(DCFG) & ~kDcfgDevaddrMask);
        arm_setup();
        push(out, n, Action{Action::Reset, 0, true, 0, 0, {}});
        break;
    case kDevEvtConnectDone:
        g_dsts_speed = rd(DSTS) & 7u;
        (void)dep_cmd(0, depcfg(0, 0, ep0_mps(), 0, 0, true));
        (void)dep_cmd(1, depcfg(1, 0, ep0_mps(), 0, 0, true));
        push(out, n, Action{Action::ConnectDone, 0, true, usb_speed(), 0, {}});
        break;
    default: /* link state changes need no action at high speed */
        break;
    }
}

/* From soft reset to an armed endpoint 0, off the bus. The caller holds the lock. */
bool core_start() noexcept {
    for (EpState &e : g_ep) {
        const uint32_t starts = e.starts; /* the completion ticket goes on: the family's queues count along */
        e = EpState{};
        e.starts = starts;
    }
    wr(DCTL, (rd(DCTL) & ~kDctlRunStop) | kDctlCsftrst);
    if (!poll(DCTL, kDctlCsftrst, 0u)) return false;
    wr(GCTL, (rd(GCTL) & ~kGctlPrtcapMask) | kGctlPrtcapDevice);
    g_env.qscratch.wr(QS_HS_PHY_CTRL, g_env.qscratch.rd(QS_HS_PHY_CTRL) | kQsUtmiVbusValid | kQsSwSessvldSel);
    g_env.qscratch.wr(QS_SS_PHY_CTRL, g_env.qscratch.rd(QS_SS_PHY_CTRL) | kQsLane0PwrPresent);
    /* The PHY's clock stays on (SUSPHY, ENBLSLPM clear): the firmware leaves these differently from start to start. */
    wr(GUSB2PHYCFG, rd(GUSB2PHYCFG) & ~(1u << 6 | 1u << 8));
    wr(DCFG, rd(DCFG) & ~(kDcfgSpeedMask | kDcfgDevaddrMask)); /* high speed (0), address 0 */
    for (uint32_t i = 0; i < kEventBytes; ++i)
        g_env.dma.va[i] = 0u;
    g_env.sync(g_env.dma.va, kEventBytes);
    wr(GEVNTADRLO, static_cast<uint32_t>(g_env.dma.pa));
    wr(GEVNTADRHI, static_cast<uint32_t>(g_env.dma.pa >> 32));
    wr(GEVNTSIZ, kEventBytes); /* interrupt mask clear; the events are polled */
    wr(GEVNTCOUNT, rd(GEVNTCOUNT) & 0xfffcu);
    g_evt_pos = 0u;
    wr(DEVTEN, kDevtenDisconnect | kDevtenReset | kDevtenConnectDone | kDevtenLinkState);
    g_dsts_speed = 0u;
    if (!dep_cmd(0, depstartcfg()) || !dep_cmd(0, depcfg(0, 0, 64, 0, 0, false)) ||
        !dep_cmd(1, depcfg(1, 0, 64, 0, 0, false)) || !dep_cmd(0, depxfercfg()) || !dep_cmd(1, depxfercfg()))
        return false;
    wr(DALEPENA, rd(DALEPENA) | 3u);
    g_ep[0].active = g_ep[1].active = true;
    arm_setup();
    g_ready = g_ep0 == Ep0::Setup;
    return g_ready;
}

/* The host watch (dwc3_dev.hpp dev_poll). True: went off the bus. `back`: time to return. */
bool host_watch(Action *out, uint32_t &n, bool &back) noexcept {
    constexpr uint32_t kEvery = 64u;
    if (g_off_bus) {
        if (--g_off_bus) return false;
        back = core_start(); /* a new start of the controller: replugging the cable alone did not bring it back */
        if (!back) { /* tried again at the next interval */
            g_ready = true;
            g_off_bus = kQuietMs;
        }
        if (back) push(out, n, Action{Action::Cable, 0, true, 1, 0, {}});
        return false;
    }
    if (++g_ticks % kEvery) return false;
    if (!(rd(DCTL) & kDctlRunStop)) {
        g_quiet = 0;
        return false;
    }
    const uint32_t frame = (rd(DSTS) >> 3) & 0x3fffu;
    bool bulk = false; /* the network is open: the host set the interface with the data endpoints */
    for (const EpState &e : g_ep)
        bulk |= e.active && e.type == 2u;
    const bool alive = bulk && frame != g_frame && (rd(DCFG) & kDcfgDevaddrMask);
    g_frame = frame;
    if (alive) {
        g_quiet = g_replugs = 0;
        return false;
    }
    g_quiet += kEvery;
    if (g_quiet < (g_replugs < kQuickReplugs ? kQuietMs : kSlowQuietMs)) return false;
    g_quiet = 0;
    ++g_replugs;
    end_all(false);
    wr(DCFG, rd(DCFG) & ~kDcfgDevaddrMask);
    wr(DCTL, rd(DCTL) & ~(kDctlRunStop | kDctlCsftrst));
    push(out, n, Action{Action::Cable, 0, false, 0, 0, {}});
    g_off_bus = kOffBusMs;
    return true;
}

void ep0_event(const Event &e, Action *out, uint32_t &n) noexcept {
    if (e.type == kEpEvtXferNotReady) {
        if ((e.status & 3u) == 2u) { /* Status phase */
            g_status_ready = true;
            if (g_ep0 == Ep0::StatusWait && g_status_req) start_status();
        }
        return;
    }
    if (e.type != kEpEvtXferComplete) return;
    EpState &ep = g_ep[e.ep];
    ep.busy = false;
    const bool ok = (e.status & 1u) == 0u;
    if (g_ep0 == Ep0::Setup && e.ep == 0u) {
        g_env.sync(g_env.dma.va + kSetupOffset, 8u);
        Action a{Action::Setup, 0, ok, 0, 0, {}};
        for (int i = 0; i < 8; ++i)
            a.setup[i] = g_env.dma.va[kSetupOffset + i];
        g_plan = ep0_plan(a.setup);
        g_ep0 = g_plan.has_data ? Ep0::Data : Ep0::StatusWait;
        push(out, n, a);
    } else if (g_ep0 == Ep0::Data) {
        g_env.sync(trbs(e.ep), 16u);
        const uint32_t moved = ep.trb_len - trb_remaining(trbs(e.ep)[0]);
        g_ep0 = Ep0::StatusWait;
        push(
            out, n,
            Action{
                Action::Complete, addr_of(e.ep), ok, moved < ep.req_len ? moved : ep.req_len, ep.starts, {}});
    } else if (g_ep0 == Ep0::Status) {
        g_ep0 = Ep0::Idle;
        push(out, n, Action{Action::Complete, g_status_addr, ok, 0, g_ep[phys_of(g_status_addr)].starts, {}});
    }
}

void ep_event(const Event &e, Action *out, uint32_t &n) noexcept {
    if (e.ep < 2u) {
        ep0_event(e, out, n);
        return;
    }
    EpState &ep = g_ep[e.ep];
    if (e.type != kEpEvtXferComplete || !ep.busy) return; /* an ended transfer's late event */
    ep.busy = false;
    g_env.sync(trbs(e.ep), 32u);
    const uint32_t moved = ep.trb_len - trb_remaining(trbs(e.ep)[0]);
    push(out, n,
         Action{Action::Complete,
                addr_of(e.ep),
                (e.status & 1u) == 0u,
                moved < ep.req_len ? moved : ep.req_len,
                ep.starts,
                {}});
}

void run(const Action &a) noexcept {
    switch (a.kind) {
    case Action::Cable:
        usbdev_q8b::on_cable(a.value != 0u);
        break;
    case Action::Reset:
        usbdev_q8b::on_reset();
        break;
    case Action::ConnectDone:
        usbdev_q8b::on_connect_done(a.value);
        break;
    case Action::Setup:
        usbdev_q8b::on_setup(a.setup);
        break;
    case Action::Complete:
        usbdev_q8b::on_complete(a.addr, a.value, a.ok, a.ticket);
        break;
    }
}

} // namespace

bool dev_init(const Env &env) noexcept {
    if (!env.dma.va || env.dma.bytes < kDmaBytes || (env.dma.pa & 0xfffu)) return false;
    g_env = env;
    Locked l;
    g_ready = false;
    g_stopped = false;
    g_ticks = g_frame = g_quiet = g_replugs = g_off_bus = 0u;
    for (EpState &e : g_ep)
        e.starts = 0u;
    return core_start();
}

/* The core holds DEVCTRLHLT off while events are unacknowledged, so they are dropped while it halts (nothing is
 * reported any more). Without a halt within the poll budget a core soft reset stops the device DMA. */
bool hw_halt() noexcept {
    Locked l;
    g_stopped = true;
    g_ready = false; /* dev_poll reports nothing more */
    wr(DCTL, rd(DCTL) & ~(kDctlRunStop | kDctlCsftrst));
    for (uint32_t i = 0; i < kPollSteps; ++i) {
        if (rd(DSTS) & kDstsHalted) return true;
        const uint32_t pending = rd(GEVNTCOUNT) & 0xfffcu;
        if (pending) {
            g_evt_pos = (g_evt_pos + pending) % kEventBytes;
            wr(GEVNTCOUNT, pending);
        }
        g_env.delay_us(kPollStepUs);
    }
    wr(DCTL, (rd(DCTL) & ~kDctlRunStop) | kDctlCsftrst);
    (void)poll(DCTL, kDctlCsftrst, 0u);
    return false;
}

UsbHw dev_backend() noexcept {
    return UsbHw{hw_activate,    hw_deactivate, hw_abort,    hw_queue, hw_stall,
                 hw_set_address, hw_connect,    hw_ep0_idle, hw_ready, hw_halt};
}

bool dev_poll() noexcept {
    if (!g_ready) return false;
    bool replugged = false, back = false, first = true;
    Action actions[2u * kChunk];
    for (;;) {
        uint32_t n = 0u;
        bool more;
        {
            Locked l;
            if (g_cable_pending) {
                g_cable_pending = false;
                push(actions, n, Action{Action::Cable, 0, true, 1, 0, {}});
            }
            if (first) replugged = host_watch(actions, n, back);
            first = false;
            const uint32_t pending = rd(GEVNTCOUNT) & 0xfffcu;
            const uint32_t take = pending < 4u * kChunk ? pending : 4u * kChunk;
            if (take) g_env.sync(g_env.dma.va, kEventBytes);
            for (uint32_t done = 0; done < take; done += 4u) {
                const uint8_t *p = g_env.dma.va + (g_evt_pos + done) % kEventBytes;
                const uint32_t raw = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
                const Event e = decode_event(raw);
                if (e.device && ((raw >> 1) & 0x7fu) != 0u) continue; /* not a device-specific event */
                if (e.device)
                    device_event(e, actions, n);
                else
                    ep_event(e, actions, n);
            }
            if (take) {
                g_evt_pos = (g_evt_pos + take) % kEventBytes;
                wr(GEVNTCOUNT, take);
            }
            more = take < pending;
        }
        for (uint32_t i = 0; i < n; ++i)
            run(actions[i]);
        if (back) hw_connect(true); /* the family's goOnBus normally did it already */
        if (!more) return replugged;
    }
}

} // namespace malum::dwc3
