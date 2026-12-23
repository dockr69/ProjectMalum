/* Q8B fan curve and PMIC PWM takeover; see q8b_fan.hpp and docs/research/2026-12-23-q8b-fan.md. */
#include "q8b_fan.hpp"

namespace malum::q8b_fan {

namespace {

/* PMIC arbiter version 5 (Linux drivers/spmi/spmi-pmic-arb.c, read for the facts) */
constexpr uint32_t kVersionReg = 0x0, kFeaturesReg = 0x4, kMapTable = 0x900, kOwnerTable = 0x700;
constexpr uint32_t kCmd = 0x0, kStatus = 0x8, kWdata0 = 0x10, kRdata0 = 0x18, kObsStride = 0x80;
constexpr uint32_t kDone = 1u << 0, kErrors = 0xeu; /* failure, denied, dropped */
constexpr uint32_t kOpWrite = 0, kOpRead = 1;       /* extended long */
constexpr uint32_t kWaitUs = 1000;
constexpr uint32_t kApEe = 0;

/* LPG / PWM peripheral (drivers/leds/rgb/leds-qcom-lpg.c) */
constexpr uint32_t kSubtype = 0x05, kSizeClk = 0x41, kPrediv = 0x42, kValue = 0x44, kEnableCtl = 0x46,
                   kSync = 0x47;
constexpr uint32_t kSubtypePwm = 0x0b, kSubtypeHiRes = 0x0c;
constexpr uint32_t kEnableOn = 0xa4; /* output on, tristate buffer, source = PWM value */
/* 19.2 MHz clock. PWM subtype: 6 bit, pre-divider 6, exponent 1: 63 * 12 ticks = 39.4 us, the period the ADSP
 * firmware reports. Hi-res subtype: 8 bit, pre-divider 3: 39.8 us. */
constexpr uint32_t kClk19M = 0x03, kPredivPwm = 0x61, kPredivHiRes = 0x20;
constexpr uint32_t kMaxPwm = 63, kMaxHiRes = 255;

/* PMIC GPIO (drivers/pinctrl/qcom/pinctrl-spmi-gpio.c) */
constexpr uint32_t kGpioMode = 0x40, kGpioSource = 0x44, kGpioEnable = 0x46;

uint32_t command(uint32_t op, uint32_t addr, uint32_t bytes) noexcept {
    return (op << 27) | ((addr & 0xffu) << 4) | (bytes - 1u);
}

} // namespace

uint32_t pwm_value(uint32_t pct, uint32_t max) noexcept {
    if (pct > kFullPct) pct = kFullPct;
    return ((kFullPct - pct) * max + 50u) / 100u;
}

void Policy::start(int crit_deci, uint32_t fixed_pct) noexcept {
    crit_ = crit_deci;
    fixed_ = fixed_pct == 0u        ? 0u
             : fixed_pct < kMinPct  ? kMinPct
             : fixed_pct > kFullPct ? kFullPct
                                    : fixed_pct;
    level_ = polls_ = 0;
}

uint32_t Policy::step(bool sensors_ok, int hottest_deci) noexcept {
    const bool spin_up = polls_ < kSpinUpPolls;
    if (spin_up) ++polls_;
    if (!sensors_ok) return kFullPct;
    while (level_ + 1u < kSteps && hottest_deci >= kCurve[level_ + 1u].from_deci)
        ++level_;
    while (level_ > 0u && hottest_deci < kCurve[level_].from_deci - kHystDeci)
        --level_;
    if (spin_up || hottest_deci >= crit_) return kFullPct;
    return fixed_ != 0u ? fixed_ : kCurve[level_].pct;
}

bool Channel::find(uint32_t ppid, uint32_t &apid) const noexcept {
    uint32_t count = b_.rd(b_.ctx, Win::Core, kFeaturesReg) & 0x7ffu;
    if (count > kMaxApid) count = 0;
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t v = b_.rd(b_.ctx, Win::Core, kMapTable + 4u * i);
        if (v == 0u || ((v >> 8) & 0xfffu) != ppid) continue;
        const bool ours = (b_.rd(b_.ctx, Win::Cnfg, kOwnerTable + 4u * i) & 7u) == kApEe;
        if (!found || ours) apid = i; /* one peripheral may have several entries: ours wins */
        found = true;
        if (ours) break;
    }
    return found;
}

bool Channel::wait(Win w, uint32_t status_off) const noexcept {
    for (uint32_t i = 0; i < kWaitUs; ++i) {
        const uint32_t s = b_.rd(b_.ctx, w, status_off);
        if (s & kDone) return (s & kErrors) == 0u;
        b_.delay_us(b_.ctx, 1);
    }
    return false;
}

/* Reads use the observer channel, which every execution environment may use on any peripheral. */
bool Channel::read8(uint32_t apid, uint32_t addr, uint32_t &val) const noexcept {
    const uint32_t base = kObsStride * apid; /* + 0x10000 * EE, which is 0 */
    b_.wr(b_.ctx, Win::Obs, base + kCmd, command(kOpRead, addr, 1));
    if (!wait(Win::Obs, base + kStatus)) return false;
    val = b_.rd(b_.ctx, Win::Obs, base + kRdata0) & 0xffu;
    return true;
}

/* A write to the fan's PWM peripheral; Win::Chnl is mapped to its arbiter channel. */
bool Channel::write(uint32_t reg, uint32_t val, uint32_t bytes) const noexcept {
    b_.wr(b_.ctx, Win::Chnl, kWdata0, val);
    b_.wr(b_.ctx, Win::Chnl, kCmd, command(kOpWrite, kLpgBase + reg, bytes));
    return wait(Win::Chnl, kStatus);
}

bool Channel::write_duty(uint32_t pct) const noexcept {
    return write(kValue, pwm_value(pct, max_), 2) && write(kSync, 1, 1);
}

bool Channel::take_over(const Bus &b, bool adsp_not_booted) noexcept {
    b_ = b;
    active_ = false;
    if (!adsp_not_booted) {
        b.log("[Q8B-FAN] ADSP not verified as off (its firmware runs the fan): left alone\n", 0, 0, 0, 0);
        return false;
    }
    const uint32_t version = b.rd(b.ctx, Win::Core, kVersionReg);
    if (version < 0x50000000u || version >= 0x70000000u) {
        b.log("[Q8B-FAN] SPMI arbiter version 0x%x, not 5: left alone\n", version, 0, 0, 0);
        return false;
    }
    uint32_t apid = 0, gpio = 0;
    if (!find((kSid << 8) | (kLpgBase >> 8), apid) || !find((kSid << 8) | (kGpio8Base >> 8), gpio)) {
        b.log("[Q8B-FAN] no arbiter entry for PMIC 2 PWM 0xeb00 or GPIO8: left alone\n", 0, 0, 0, 0);
        return false;
    }
    const uint32_t owner = b.rd(b.ctx, Win::Cnfg, kOwnerTable + 4u * apid) & 7u;
    if (owner != kApEe) {
        b.log("[Q8B-FAN] PWM channel (apid %u) is owned by EE %u, not the AP: left alone\n", apid, owner, 0,
              0);
        return false;
    }
    uint32_t sub = 0, gsub = 0, mode = 0, source = 0, enable = 0;
    if (!read8(apid, kLpgBase + kSubtype, sub) || !read8(gpio, kGpio8Base + kSubtype, gsub) ||
        !read8(gpio, kGpio8Base + kGpioMode, mode) || !read8(gpio, kGpio8Base + kGpioSource, source) ||
        !read8(gpio, kGpio8Base + kGpioEnable, enable)) {
        b.log("[Q8B-FAN] SPMI read failed: left alone\n", 0, 0, 0, 0);
        return false;
    }
    /* LV/MV GPIO; digital output (or in/out); source func1 = PWM, not inverted; enabled */
    const bool gpio_ok = gsub >= 0x10u && gsub <= 0x13u && ((mode & 3u) == 1u || (mode & 3u) == 2u) &&
                         (source & 0x8fu) == 0x02u && (enable & 0x80u) != 0u;
    if ((sub != kSubtypePwm && sub != kSubtypeHiRes) || !gpio_ok) {
        b.log(
            "[Q8B-FAN] unexpected PWM subtype 0x%x or GPIO8 mode 0x%x source 0x%x enable 0x%x: left alone\n",
            sub, mode, source, enable);
        return false;
    }
    if (!b.open_channel(b.ctx, apid)) {
        b.log("[Q8B-FAN] mapping the SPMI channel failed: left alone\n", 0, 0, 0, 0);
        return false;
    }
    uint32_t size = 0, prediv = 0, value = 0, ctl = 0;
    if (read8(apid, kLpgBase + kSizeClk, size) && read8(apid, kLpgBase + kPrediv, prediv) &&
        read8(apid, kLpgBase + kValue, value) && read8(apid, kLpgBase + kEnableCtl, ctl))
        b.log("[Q8B-FAN] found: size/clk 0x%x, pre-divider 0x%x, value 0x%x, enable 0x%x\n", size, prediv,
              value, ctl);
    max_ = sub == kSubtypeHiRes ? kMaxHiRes : kMaxPwm;
    pct_ = kFullPct;
    /* value 0 first and again after enabling (the LPG needs the second write): full speed from the first moment */
    active_ = write(kValue, 0, 2) && write(kSizeClk, kClk19M, 1) &&
              write(kPrediv, sub == kSubtypeHiRes ? kPredivHiRes : kPredivPwm, 1) &&
              write(kEnableCtl, kEnableOn, 1) && write_duty(kFullPct);
    if (!active_) {
        b.log("[Q8B-FAN] SPMI write failed: PWM channel given up\n", 0, 0, 0, 0);
        return false;
    }
    b.log("[Q8B-FAN] PMIC 2 PWM channel 3 (apid %u, subtype 0x%x, max %u) taken over, full speed\n", apid,
          sub, max_, 0);
    return true;
}

bool Channel::set_speed(uint32_t pct) noexcept {
    if (!active_) return false;
    if (pct > kFullPct) pct = kFullPct;
    if (pct == pct_) return true;
    if (!write_duty(pct)) {
        active_ = false;
        b_.log("[Q8B-FAN] SPMI write failed: PWM channel given up at %u%%\n", pct_, 0, 0, 0);
        return false;
    }
    pct_ = pct;
    return true;
}

void Channel::release() noexcept {
    if (!active_) return;
    (void)set_speed(kFullPct);
    active_ = false;
}

} // namespace malum::q8b_fan
