#pragma once
/* DWC3 (Synopsys DWC_usb3x) in device mode behind the Q8B USB gadget: the UsbHw backend usbdev_q8b drives.
 * No KPI calls: register access, DMA memory, cache maintenance, locking and delays come in through Env, so
 * tests/dwc3_dev_driver.cpp runs it against a register model. Register facts: Linux drivers/usb/dwc3/core.h and
 * gadget.h (facts only). One transfer per endpoint at a time; events are polled, not taken by interrupt. */

#include "usb_hw.hpp"

#include <stdint.h>

namespace malum::dwc3 {

struct Mmio {
    uint32_t (*rd)(uint32_t off) noexcept;
    void (*wr)(uint32_t off, uint32_t v) noexcept;
};

/* Physically contiguous, 4 KiB aligned, at least kDmaBytes: the event buffer, the TRBs and the setup packet. */
struct DmaArea {
    uint8_t *va;
    uint64_t pa;
    uint32_t bytes;
};
inline constexpr uint32_t kDmaBytes = 16384u;

struct Env {
    Mmio core, qscratch;
    DmaArea dma;
    void (*sync)(void *va, uint32_t len) noexcept; /* clean+invalidate: the controller is not DMA-coherent */
    void (*lock)() noexcept;
    void (*unlock)() noexcept;
    void (*delay_us)(uint32_t us) noexcept;
};

/* Soft reset, device mode, VBUS valid forced through qscratch, high speed, event buffer, endpoint 0 and its
 * first setup TRB. The controller stays off the bus until UsbHw::connect(true) sets DCTL.RUN_STOP. False when
 * a bounded poll times out or a command fails; nothing is started then. */
bool dev_init(const Env &env) noexcept;

usbdev_q8b::UsbHw dev_backend() noexcept;

/* One pass over the pending events; reports them through usbdev_q8b::on_* with the lock released. Call it about
 * once a millisecond: it also counts the time a host has been silent. A gadget on the bus that no host has
 * addressed, whose start-of-frame count stands still, or whose bulk endpoints no host opened (the Mac gave up after
 * three SET_CONFIGURATIONs while the board was busy starting), goes off the bus for half a second, is started anew
 * and goes back on (the Mac missed the board after some restarts, and replugging the cable did not help). First
 * after kQuietMs, after kQuickReplugs attempts only every kSlowQuietMs, so a sleeping or absent host is left alone.
 * True on each such attempt. */
inline constexpr uint32_t kQuietMs = 10000u, kSlowQuietMs = 300000u, kQuickReplugs = 5u, kOffBusMs = 500u;
bool dev_poll() noexcept;

} // namespace malum::dwc3
