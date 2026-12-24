#pragma once
/* The Q8B's CPU clock governor in the kernel (q8b_cpufreq.hpp). Boot-arg malum_cpufreq=0: the clocks stay as the
 * firmware left them. */

#include "vma2_kpi.hpp"

namespace malum::q8b_cpufreq_kext {

/* epss: the two mapped EPSS domains, which must stay mapped. */
void start(const MmioRegion (&epss)[2]) noexcept;

} // namespace malum::q8b_cpufreq_kext
