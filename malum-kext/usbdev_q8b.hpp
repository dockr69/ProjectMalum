#pragma once
/* Q8B USB gadget, Apple side: an IOUSBDeviceController subclass (MalumQ8BUSBDevice) whose hardware hooks drive a
 * UsbHw backend, described as one configuration with Apple's NCM function pair (AppleUSBDeviceNCM), so a Mac or
 * Linux host sees a CDC-NCM network interface. Contract: usbdev_abi.hpp. */

#include "usb_hw.hpp"

namespace ravyn::usbdev_q8b {

/* Registers the controller's OSMetaClass (idempotent; start calls it again). */
bool register_classes() noexcept;

/* Loads IOUSBDeviceFamily, then creates, describes and starts the controller on `hw` from a thread of its own.
 * False when the family or the class is missing; everything later is logged with [Q8B-USB]. */
bool start(const UsbHw &hw) noexcept;

/* Before power goes away (shutdown_q8b): off the bus and the controller halted; later goOnBus calls fail. */
void quiesce() noexcept;

} // namespace ravyn::usbdev_q8b
