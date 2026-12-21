#pragma once
/* Q8B thermal guard (q8b_thermal.hpp) on a kernel thread: true when it watches at least one sensor. */
namespace ravyn::q8b_thermal_kext {
bool start() noexcept;
/* The GPU zones are at 85 C or more (until under 80 C): the GPU service delays submissions. */
bool gpu_hot() noexcept;
}
