#pragma once
/* SC8280XP CPU clock governor, free of kernel calls (host-testable).
 *
 * Without it both EPSS domains stay at the clock the firmware left: 2438 and 2995 MHz, idle or not. Registers as in
 * q8b_thermal.hpp; the request is an index into the domain's frequency table, written to PERF_STATE (+0x320). With
 * DCVS_CTRL (+0xb0) bit 0 set every core of the domain has a request of its own, 4 bytes apart (Linux,
 * qcom-cpufreq-hw.c), and the domain runs at the highest one. The voltage follows in hardware.
 *
 * The policy is the Pi 5's (cpu_dvfs_governor.hpp): the busiest core of a domain above half load asks for the top at
 * once, else the domain runs the same work at 40 % load. Two changes for a desktop that must answer at once: samples
 * are 50 ms apart, and the clock does not go under kFloorHz, where the voltage hardly falls any more.
 */

#include "cpu_dvfs_governor.hpp"
#include "q8b_thermal.hpp"

namespace malum::q8b_cpufreq {

inline constexpr uint32_t kDomains = 2, kCores = 4, kCpus = 8;
inline constexpr uint32_t kDcvsCtrl = 0xb0, kSampleMs = 50, kFloorHz = 1000000000u;
inline constexpr uint32_t kHoldSamples = 10; /* at the top for half a second before the load counts again */

struct Bus {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t domain, uint32_t off);
    void (*wr)(void *ctx, uint32_t domain, uint32_t off, uint32_t value);
};

/* XNU's CPU n is core (0, 4, 5, 6, 7, 1, 2, 3)[n] (q8b_dt.py): 0 and 5-7 are A78C, 1-4 X1C. */
inline constexpr uint32_t domain_of_cpu(uint32_t cpu) noexcept { return cpu >= 1u && cpu <= 4u ? 1u : 0u; }

class Governor {
public:
    /* Reads the tables. False: a domain is off or its table is not usable; nothing is ever written then. */
    bool start(const Bus &b) noexcept;
    /* One sample: the load of every CPU in permille. Writes a domain's request when it changes. */
    void sample(const uint32_t (&load)[kCpus]) noexcept;
    /* Back to the top level of both domains. */
    void release() noexcept;
    uint32_t requested_mhz(uint32_t domain) const noexcept;
    uint32_t running_mhz(uint32_t domain) const noexcept;
    uint32_t floor_mhz(uint32_t domain) const noexcept { return d_[domain].table.hz[0] / 1000000u; }
    uint32_t changes() const noexcept { return changes_; }

private:
    struct Domain {
        dvfs::Table table; /* the levels from the floor up */
        dvfs::State state;
        uint32_t first;    /* hardware index of table.hz[0] */
        bool per_core;
    };
    void request(uint32_t domain, uint32_t level) noexcept;

    Bus b_{};
    Domain d_[kDomains]{};
    uint32_t changes_ = 0;
};

} // namespace malum::q8b_cpufreq
