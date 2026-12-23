#pragma once
/* Q8B fan on header J6, free of kernel calls (host-tested in tests/q8b_fan_driver.cpp).
 * Evidence for every value below: docs/research/2026-12-23-q8b-fan.md.
 *
 * Wiring: PMC8280C (SPMI USID 2) PWM channel 3 (peripheral 0xEB00) on PMIC GPIO8, then N-MOSFET Q20 to J6.
 * Q20 inverts: the fan's duty is 100 % minus the PWM duty, so PWM value 0 is full speed. No tach.
 *
 * Access goes through the SPMI PMIC arbiter (version 5, sc8280xp.dtsi spmi@c440000, no clocks or power domain).
 * Nothing is written unless all of this is read first: the ADSP (whose firmware runs the fan itself) has not
 * booted, the arbiter is version 5, the channel's write owner is the application processor (EE 0), the channel
 * has a known subtype, and GPIO8 is an enabled, non-inverted output fed by the PWM. The only registers written
 * are those of peripheral 0xEB00; GPIO8 is read, never written.
 */
#include <stdint.h>

namespace malum::q8b_fan {

/* ---- policy ---- */

inline constexpr uint32_t kMinPct = 30, kFullPct = 100;
inline constexpr uint32_t kSpinUpPolls = 3;
inline constexpr int kHystDeci = 50;
struct Step {
    int from_deci; /* rise to this step at this temperature, leave it kHystDeci below */
    uint32_t pct;
};
inline constexpr Step kCurve[] = {{0, kMinPct}, {500, 45}, {600, 60}, {700, 80}, {800, kFullPct}};
inline constexpr uint32_t kSteps = sizeof(kCurve) / sizeof(kCurve[0]);

/* The speed in percent for one poll per second. */
class Policy {
  public:
    /* fixed_pct: 0 = curve, else that speed, clamped into [kMinPct, 100] */
    void start(int crit_deci, uint32_t fixed_pct) noexcept;
    uint32_t step(bool sensors_ok, int hottest_deci) noexcept;

  private:
    int crit_ = 0;
    uint32_t fixed_ = 0, level_ = 0, polls_ = 0;
};

/* ---- hardware ---- */

/* SC8280XP: sc8280xp.dtsi spmi@c440000 (core, chnls, obsrvr, cnfg), qcom,ee = 0 */
inline constexpr uint64_t kCorePhys = 0x0c440000, kCnfgPhys = 0x0c40a000, kObsPhys = 0x0e600000,
                          kChnlPhys = 0x0c600000;
inline constexpr uint32_t kCoreSize = 0x1100, kCnfgSize = 0x1000, kObsSize = 0x10000, kChnlStride = 0x10000,
                          kChnlSize = 0x20;
inline constexpr uint32_t kMaxApid = 512; /* map table core+0x900 up to kCoreSize */
inline constexpr uint32_t kSid = 2, kLpgBase = 0xeb00, kGpio8Base = 0x8f00;

enum class Win : uint32_t { Core, Cnfg, Obs, Chnl };

struct Bus {
    void *ctx;
    uint32_t (*rd)(void *ctx, Win w, uint32_t off);
    void (*wr)(void *ctx, Win w, uint32_t off, uint32_t val);
    bool (*open_channel)(void *ctx, uint32_t apid); /* maps Win::Chnl at kChnlPhys + apid * kChnlStride */
    void (*delay_us)(void *ctx, uint32_t us);
    void (*log)(const char *fmt, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
};

class Channel {
  public:
    /* Checks everything, then configures the PWM at full speed. False: one line logged, fan left alone. */
    bool take_over(const Bus &b, bool adsp_not_booted) noexcept;
    /* Writes the duty if it changed. False after a failed transaction: the channel is given up. */
    bool set_speed(uint32_t pct) noexcept;
    /* Full speed, then no further writes. */
    void release() noexcept;
    bool active() const noexcept { return active_; }

  private:
    bool find(uint32_t ppid, uint32_t &apid) const noexcept;
    bool wait(Win w, uint32_t status_off) const noexcept;
    bool read8(uint32_t apid, uint32_t addr, uint32_t &val) const noexcept;
    bool write(uint32_t reg, uint32_t val, uint32_t bytes) const noexcept;
    bool write_duty(uint32_t pct) const noexcept;
    Bus b_{};
    uint32_t max_ = 0, pct_ = 0;
    bool active_ = false;
};

/* PWM register value for a fan speed (inverted by Q20). */
uint32_t pwm_value(uint32_t pct, uint32_t max) noexcept;

} // namespace malum::q8b_fan
