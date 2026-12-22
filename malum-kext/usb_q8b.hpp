#pragma once
/* Q8B USB gadget on the board: dwc3_dev under usbdev_q8b, from /chosen/malum-usb (usb_q8b.cpp). */

namespace malum::usb_q8b {

/* Silent false without /chosen/malum-usb; otherwise logs [Q8B-USB] lines and starts the gadget. */
bool start_gadget() noexcept;

} // namespace malum::usb_q8b
