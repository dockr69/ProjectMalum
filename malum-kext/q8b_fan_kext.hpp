#pragma once
/* Q8B fan control (q8b_fan.hpp), driven by the thermal guard's thread. */
namespace malum::q8b_fan_kext {
/* Maps the SPMI arbiter and takes the fan's PWM channel over if everything checks out (see q8b_fan.hpp). */
void start(int crit_deci) noexcept;
/* Once a second. */
void poll(bool sensors_ok, int hottest_deci) noexcept;
/* Before halt or restart: full speed, then no further writes. */
void release() noexcept;
} // namespace malum::q8b_fan_kext
