#pragma once
/* Clean-room RP1 Synopsys DWC3 / USB 3.0 xHCI Host Controller & Native macOS IOHIDDevice
 * Keyboard/Mouse Driver for Project Malum (Raspberry Pi 5 / BCM2712 + RP1). */

#ifdef MALUM_Q8B
#include <stdint.h>
#endif

namespace ravyn::xhci {

#ifdef MALUM_Q8B
/* Q8B: one xHCI at `phys` (`size` bytes mapped; DWC3 globals only when the window reaches them). */
bool register_usb_at(uint64_t phys, uint32_t size) noexcept;
#else
bool register_usb() noexcept;
#endif
/* Halt/restart path only: halt both controllers (RS off, wait HCH) and leave them offline. */
void quiesce() noexcept;

}  // namespace ravyn::xhci
