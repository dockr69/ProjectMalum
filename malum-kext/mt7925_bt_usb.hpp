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

/* Supplied by other parts; the weak defaults in mt7925_bt_usb.cpp have neither firmware nor port. */
/* The image `name` (mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin); the bytes must stay valid. */
mt7925bt::Firmware firmware(const char *name) noexcept;
/* Called once, before the first bring-up: hands the port its controller and returns the port's side. */
bt::Host port_attach(const bt::Controller &controller) noexcept;

} // namespace malum::bt_usb
