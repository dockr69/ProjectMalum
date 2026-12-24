#pragma once
/* MT7925 Bluetooth on the Q8B's xHCI: boot-arg malum_bt=1. The driver calls the three *_locked functions with the
 * controller's lock held. */
#include "mt7925_bt.hpp"
#include "xhci_raw.hpp"

namespace malum::bt_usb {

/* An enumerated device and its configuration descriptor; takes it if it is the Bluetooth controller. */
void offer_locked(const xhci::raw::Device &dev, uint16_t vid, uint16_t pid, const uint8_t *cfg,
                  uint32_t len) noexcept;
/* A Transfer Event that no other driver claimed. residual: bytes not transferred. */
void transfer_event_locked(uint8_t hc, uint8_t slot, uint8_t dci, uint32_t code, uint32_t residual) noexcept;
/* The slot was torn down. disabled false: the controller may still use its memory. */
void slot_gone_locked(uint8_t hc, uint8_t slot, bool disabled) noexcept;

/* On the bsd_init thread. prepare() before the USB host starts, so that an early enumeration finds the driver;
 * start() once the host runs: it connects the serial port (bt_port_q8b.hpp) and starts the driver's thread.
 * Both do nothing without malum_bt=1. */
void prepare() noexcept;
void start() noexcept;

} // namespace malum::bt_usb
