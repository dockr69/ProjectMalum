#pragma once
/* SC8280XP thermal guard and CPU clock report, free of kernel calls (host-testable).
 *
 * Temperature: the four tsens v2 controllers of sc8280xp.dtsi (TM and SROT windows below). Linux
 * (drivers/thermal/qcom/tsens-v2.c, tsens.c) reads TM_Sn_STATUS = TM + 0xa0 + 4*n: bits 11:0 the last
 * temperature in signed deci-degrees C, bit 21 VALID; up to three reads for a valid sample, else the stable
 * one of them. SROT_CTRL (SROT + 4): bit 0 TSENS_EN, bits 18:3 SENSOR_EN, bit 21 CODE_OR_TEMP (1 = degrees).
 * This guard only reads: a controller the firmware left off or in raw-code mode is reported, not programmed.
 *
 * The SoC zones in sc8280xp.dtsi are critical-only at 110 C for the CPUs (passive 85 C for the GPU), and on
 * SC8280XP Linux relies on a firmware-configured LMh/EPSS loop for CPU throttling (LKML 2025-01, X13s) without
 * a guarantee that the Q8B firmware sets it up. So the guard powers the board off itself: the hottest plausible
 * sensor at or above the critical limit on two polls in a row (one second apart) asks for PSCI SYSTEM_OFF.
 *
 * CPU clock: EPSS (qcom-cpufreq-hw.c, epss_soc_data): per domain ENABLE +0x0 bit 0, DOMAIN_STATE +0x20 bits 7:0
 * the running L-value (x 19.2 MHz), FREQ_LUT +0x100 rows of 4 bytes (bits 31:30 source, 18:16 core count,
 * 7:0 L-value), PERF_STATE +0x320 the requested index. Report only; nothing is written.
 */

#include <stddef.h>
#include <stdint.h>

namespace malum::q8b_thermal {

/* One tsens controller: TM and SROT physical bases, sensor count (sc8280xp.dtsi). */
struct Block {
    uint64_t tm, srot;
    uint32_t sensors;
};
inline constexpr Block kBlocks[] = {
    {0x0c263000, 0x0c222000, 14}, /* tsens0 */
    {0x0c265000, 0x0c223000, 16}, /* tsens1 */
    {0x0c251000, 0x0c224000, 11}, /* tsens2: gpuss-0..3 are sensors 1-4 */
    {0x0c252000, 0x0c225000, 5},  /* tsens3: gpuss-4..7 are sensors 1-4 */
};
inline constexpr uint32_t kNumBlocks = sizeof(kBlocks) / sizeof(kBlocks[0]);
inline constexpr uint32_t kTmSize = 0x200, kSrotSize = 0x8;
inline constexpr uint32_t kSrotCtrl = 0x4, kTmStatus = 0xa0;

/* EPSS frequency domains: 0 the four Cortex-A78C, 1 the four Cortex-X1C (sc8280xp.dtsi cpufreq@18591000). */
inline constexpr uint64_t kEpss[] = {0x18591000, 0x18592000};
inline constexpr uint32_t kEpssSize = 0x1000;
inline constexpr uint32_t kEpssEnable = 0x0, kEpssDomainState = 0x20, kEpssLut = 0x100, kEpssPerfState = 0x320;
inline constexpr uint32_t kLutMax = 40, kXoKhz = 19200, kAltKhz = 300000; /* GPLL0 600 MHz / CLK_HW_DIV 2 */

/* Limits in deci-degrees C. */
inline constexpr int kCritDefault = 1050; /* 5 C under the dtsi's 110 C critical trips */
inline constexpr int kCritMin = 400, kCritMax = 1050; /* a boot-arg may lower the limit (to test the path) */
inline constexpr int kWarn = 950;
inline constexpr int kWarnHyst = 50;
inline constexpr int kPlausibleMin = -400, kPlausibleMax = 1500; /* outside: a broken read, never a shutdown */
/* GPU zones gpuss-0..7 = tsens2 and tsens3 sensors 1-4 (sc8280xp.dtsi); Linux's passive trip is 85 C. */
inline constexpr int kGpuHot = 850, kGpuCool = 800;
inline constexpr uint32_t kCritPolls = 2;
inline constexpr uint32_t kReportEvery = 60; /* polls between "hottest sensor" lines */

enum class Win : uint32_t { Tm, Srot, Epss };

struct Bus {
    void *ctx;
    /* index: the tsens block for Tm/Srot, the domain for Epss */
    uint32_t (*rd)(void *ctx, Win w, uint32_t index, uint32_t off);
    void (*log)(const char *fmt, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
};

/* Deci-degrees from a TM_Sn_STATUS word (12-bit signed). */
int decode(uint32_t status) noexcept;
/* Sensors the controller measures in degrees, as a bit mask (0: off or raw-code mode). */
uint32_t enabled_mask(uint32_t srot_ctrl, uint32_t sensors) noexcept;
/* Linux's read: false when three reads give no valid and no stable value. */
bool read_sensor(const Bus &b, uint32_t block, uint32_t sensor, int &deci) noexcept;
/* A boot-arg critical limit in whole degrees, clamped into [kCritMin, kCritMax]; returns deci-degrees. */
int crit_from_bootarg(int degrees) noexcept;

enum class Action { None, PowerOff };

class Guard {
public:
    /* Reads every SROT_CTRL; returns the number of sensors it will watch (0: no protection, logged). */
    uint32_t start(const Bus &b, int crit_deci) noexcept;
    /* One poll; PowerOff once the hottest sensor stayed at or above the limit for kCritPolls polls. */
    Action poll() noexcept;
    int hottest() const noexcept { return hot_; }
    /* the last poll got a plausible value from every watched sensor, and every controller is watched */
    bool complete() const noexcept { return complete_; }
    /* GPU zones at 85 C or more, until they are under 80 C again */
    bool gpu_hot() const noexcept { return gpu_hot_; }
    uint32_t watched() const noexcept { return watched_; }

private:
    Bus b_{};
    uint32_t mask_[kNumBlocks]{};
    uint32_t watched_ = 0, over_ = 0, polls_ = 0, bad_ = 0;
    int crit_ = kCritDefault, hot_ = 0;
    bool warned_ = false, gpu_hot_ = false, complete_ = false;
};

/* EPSS state of one domain, decoded. */
struct Domain {
    bool enabled;
    uint32_t running_khz, perf_index, levels, max_khz, index_khz;
};
Domain read_domain(const Bus &b, uint32_t domain) noexcept;
void report_cpu(const Bus &b) noexcept;

} // namespace malum::q8b_thermal
