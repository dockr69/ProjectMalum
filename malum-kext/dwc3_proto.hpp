#pragma once
/* DWC3 (Synopsys DWC_usb3x) device-mode encoders and decoders: TRBs, events, endpoint commands and the
 * EP0 control-transfer plan. Pure functions, no MMIO; host-tested in tests/test_q8b_usb.py.
 * Field positions follow the Synopsys databook as documented in Linux drivers/usb/dwc3/{core,gadget}.h
 * (facts only; no code taken). */

#include <stdint.h>

namespace ravyn::dwc3 {

struct Trb {
    uint32_t bpl, bph, size, ctrl;
};

enum class TrbType : uint8_t {
    Normal = 1,
    ControlSetup = 2,
    ControlStatus2 = 3,
    ControlStatus3 = 4,
    ControlData = 5
};

/* A TRB the hardware owns (HWO set). */
Trb make_trb(uint64_t dma, uint32_t len, TrbType type, bool last, bool ioc, bool chain) noexcept;
bool trb_owned_by_hw(const Trb &trb) noexcept;
/* Bytes the hardware did not transfer, after completion. */
uint32_t trb_remaining(const Trb &trb) noexcept;

/* Physical endpoint index: 2 * number + direction (IN = 1). */
uint8_t phys_ep(uint8_t num, bool in) noexcept;

inline constexpr uint8_t kDevEvtDisconnect = 0, kDevEvtReset = 1, kDevEvtConnectDone = 2,
                         kDevEvtLinkStatus = 3;
inline constexpr uint8_t kEpEvtXferComplete = 1, kEpEvtXferInProgress = 2, kEpEvtXferNotReady = 3,
                         kEpEvtCmdComplete = 7;

/* device: a device event (type, info); otherwise an endpoint event (ep, type, status, param). */
struct Event {
    bool device;
    uint8_t type;
    uint8_t ep;
    uint8_t status;
    uint16_t param;
    uint16_t info;
};
Event decode_event(uint32_t raw) noexcept;

/* Parameters and command word for DEPCMDPAR2/1/0 and DEPCMD. */
struct DepCmd {
    uint32_t par0, par1, par2, cmd;
};
/* ep_type: 0 control, 1 isochronous, 2 bulk, 3 interrupt. */
DepCmd depcfg(uint8_t phys, uint8_t ep_type, uint16_t mps, uint8_t fifo, uint8_t burst, bool modify) noexcept;
DepCmd depxfercfg() noexcept;
DepCmd depstartcfg() noexcept;
DepCmd start_transfer(uint64_t trb_dma) noexcept;
DepCmd end_transfer(uint8_t resource, bool force) noexcept;
DepCmd set_stall() noexcept;
DepCmd clear_stall() noexcept;

/* What follows a setup packet: an optional data stage, then the status stage in the other direction. */
struct Ep0Plan {
    bool has_data, data_in, status_in;
    TrbType status_type;
    uint16_t length;
};
Ep0Plan ep0_plan(const uint8_t setup[8]) noexcept;

/* A bulk transfer that is a non-zero multiple of the max packet size needs a zero-length packet. */
bool zlp_needed(uint32_t len, uint16_t mps) noexcept;

} // namespace ravyn::dwc3
