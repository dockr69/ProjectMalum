#pragma once
/* QEMU test backend for the Q8B USB gadget: a scripted host (usb_loopback.cpp), only in --usb-loopback builds. */

#include "usb_hw.hpp"

namespace ravyn::usb_loopback {

/* Starts the scripted host's thread on first use; it waits for the controller to go on the bus. */
usbdev_q8b::UsbHw backend() noexcept;

} // namespace ravyn::usb_loopback
