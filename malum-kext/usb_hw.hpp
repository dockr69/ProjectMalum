#pragma once
/* The hardware side of the Q8B USB gadget: what usbdev_q8b (Apple's device stack) asks of a device controller.
 * dwc3_dev implements it on the board, usb_loopback (test builds only) under QEMU. Endpoint addresses are USB
 * addresses (bit 7 = IN). A backend reports events from its own thread through the usbdev_q8b::on_* functions,
 * never from inside one of these calls. */

#include <stdint.h>

namespace malum::usbdev_q8b {

struct UsbHw {
    bool (*activate)(uint8_t addr, uint8_t type, uint16_t mps) noexcept; /* type in USB numbering, 2 = bulk */
    void (*deactivate)(uint8_t addr) noexcept; /* ends a transfer in flight without reporting it */
    void (*abort)(uint8_t addr) noexcept;      /* the same, the endpoint stays configured */
    /* One transfer per endpoint at a time, reported by on_complete. On endpoint 0 a zero length is the status
     * stage; zlp asks for a zero-length packet after a bulk IN transfer that fills its last packet. */
    bool (*queue)(uint8_t addr, uint64_t dma, uint32_t len, bool zlp) noexcept;
    void (*stall)(uint8_t addr, bool on) noexcept;
    void (*set_address)(uint8_t addr) noexcept;
    void (*connect)(bool on) noexcept;
    void (*ep0_idle)() noexcept; /* the control transfer is over: take the next setup packet */
    void (*ready)() noexcept; /* Apple's stack is up: report the cable (on_cable), which puts it on the bus */
    /* Before power goes away: off the bus for good (later connect(true) calls do nothing) and no more DMA.
     * True when the controller halted cleanly, false when it took a core reset to stop it. */
    bool (*halt)() noexcept;
};

/* Backend -> Apple's stack. Callable from any thread; each runs on the controller's work loop. */
void on_cable(bool attached) noexcept;
void on_reset() noexcept;
void on_connect_done(uint32_t speed) noexcept; /* usbdev::abi::kSpeed* */
void on_setup(const uint8_t setup[8]) noexcept;
/* ticket: how many queue calls this endpoint had accepted when it accepted the one this ends (1 for the first),
 * so a completion that raced an abort cannot end the request queued after it. */
void on_complete(uint8_t addr, uint32_t actual, bool ok, uint32_t ticket) noexcept;

} // namespace malum::usbdev_q8b
