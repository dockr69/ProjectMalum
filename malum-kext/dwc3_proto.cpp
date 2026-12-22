#include "dwc3_proto.hpp"

namespace malum::dwc3 {
namespace {

constexpr uint32_t kTrbHwo = 1u << 0, kTrbLst = 1u << 1, kTrbChn = 1u << 2, kTrbIoc = 1u << 11;
constexpr uint32_t kTrbSizeMask = 0x00ffffffu;

constexpr uint32_t kCmdSetEpConfig = 1, kCmdSetXferResource = 2, kCmdSetStall = 4, kCmdClearStall = 5,
                   kCmdStartTransfer = 6, kCmdEndTransfer = 8, kCmdStartConfig = 9;
constexpr uint32_t kCmdIoc = 1u << 8, kCmdAct = 1u << 10, kCmdForceRm = 1u << 11;

constexpr uint32_t kCfgXferCompleteEn = 1u << 8, kCfgXferNotReadyEn = 1u << 10;
constexpr uint32_t kCfgActionModify = 2u << 30;

DepCmd command(uint32_t cmd) noexcept {
    return DepCmd{0, 0, 0, cmd | kCmdAct};
}

} // namespace

Trb make_trb(uint64_t dma, uint32_t len, TrbType type, bool last, bool ioc, bool chain) noexcept {
    uint32_t ctrl = kTrbHwo | ((static_cast<uint32_t>(type) & 0x3fu) << 4);
    if (last) ctrl |= kTrbLst;
    if (chain) ctrl |= kTrbChn;
    if (ioc) ctrl |= kTrbIoc;
    return Trb{static_cast<uint32_t>(dma), static_cast<uint32_t>(dma >> 32), len & kTrbSizeMask, ctrl};
}

bool trb_owned_by_hw(const Trb &trb) noexcept {
    return (trb.ctrl & kTrbHwo) != 0;
}

uint32_t trb_remaining(const Trb &trb) noexcept {
    return trb.size & kTrbSizeMask;
}

uint8_t phys_ep(uint8_t num, bool in) noexcept {
    return static_cast<uint8_t>(2u * num + (in ? 1u : 0u));
}

Event decode_event(uint32_t raw) noexcept {
    Event e{};
    e.device = (raw & 1u) != 0;
    if (e.device) {
        e.type = static_cast<uint8_t>((raw >> 8) & 0xfu);
        e.info = static_cast<uint16_t>((raw >> 16) & 0x1ffu);
    } else {
        e.ep = static_cast<uint8_t>((raw >> 1) & 0x1fu);
        e.type = static_cast<uint8_t>((raw >> 6) & 0xfu);
        e.status = static_cast<uint8_t>((raw >> 12) & 0xfu);
        e.param = static_cast<uint16_t>(raw >> 16);
    }
    return e;
}

DepCmd depcfg(uint8_t phys, uint8_t ep_type, uint16_t mps, uint8_t fifo, uint8_t burst,
              bool modify) noexcept {
    DepCmd c = command(kCmdSetEpConfig);
    c.par0 =
        ((ep_type & 0x3u) << 1) | ((mps & 0x7ffu) << 3) | ((fifo & 0x1fu) << 17) | ((burst & 0xfu) << 22);
    if (modify) c.par0 |= kCfgActionModify;
    c.par1 = kCfgXferCompleteEn | ((phys & 0x1fu) << 25);
    if (phys <= 1) c.par1 |= kCfgXferNotReadyEn;
    return c;
}

DepCmd depxfercfg() noexcept {
    DepCmd c = command(kCmdSetXferResource);
    c.par0 = 1; /* one transfer resource */
    return c;
}

DepCmd depstartcfg() noexcept {
    return command(kCmdStartConfig);
}

DepCmd start_transfer(uint64_t trb_dma) noexcept {
    DepCmd c = command(kCmdStartTransfer);
    c.par0 = static_cast<uint32_t>(trb_dma >> 32);
    c.par1 = static_cast<uint32_t>(trb_dma);
    return c;
}

DepCmd end_transfer(uint8_t resource, bool force) noexcept {
    DepCmd c = command(kCmdEndTransfer | kCmdIoc | (static_cast<uint32_t>(resource & 0x7fu) << 16));
    if (force) c.cmd |= kCmdForceRm;
    return c;
}

DepCmd set_stall() noexcept {
    return command(kCmdSetStall);
}

DepCmd clear_stall() noexcept {
    return command(kCmdClearStall);
}

Ep0Plan ep0_plan(const uint8_t setup[8]) noexcept {
    Ep0Plan p{};
    p.length = static_cast<uint16_t>(setup[6] | (setup[7] << 8));
    p.has_data = p.length != 0;
    p.data_in = p.has_data && (setup[0] & 0x80u) != 0;
    /* The status stage runs against the data direction; with no data stage it is IN. */
    p.status_in = !p.data_in;
    p.status_type = p.has_data ? TrbType::ControlStatus3 : TrbType::ControlStatus2;
    return p;
}

bool zlp_needed(uint32_t len, uint16_t mps) noexcept {
    return mps != 0 && len != 0 && len % mps == 0;
}

} // namespace malum::dwc3
