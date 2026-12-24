#pragma once
/* Radxa Dragon Q8B: the serial port /dev/cu.BLTH that macOS's bluetoothd opens, over the controller half of
 * bt_link.hpp. Only with boot-arg malum_bt=1; without it both calls do nothing. */
#include "bt_link.hpp"

namespace malum::bt::q8b {

bool enabled() noexcept;

/* The port's OSMetaClass, registered with the suite's other classes. True when there is nothing to do. */
bool register_port() noexcept;

/* The controller half calls this once, after register_port(). `controller` is copied. Returns where to report
 * packets and readiness, or nullptr: not enabled, or no port. The service is published at the first
 * ready(true). From this call on bluetoothd is told it does not run in a virtual machine; a ready(false)
 * before the first ready(true) takes that back. */
const Host *connect(const Controller &controller) noexcept;

} // namespace malum::bt::q8b
