/* SC8280XP thermal guard and EPSS report; see q8b_thermal.hpp for the registers and their sources. */
#include "q8b_thermal.hpp"

namespace malum::q8b_thermal {

namespace {

constexpr uint32_t kValidBit = 1u << 21;
constexpr uint32_t kReadTries = 3; /* tsens.c MAX_READ_RETRY */

/* Whole and tenth degrees for the logs (the log takes unsigned words: the sign goes into the format). */
uint32_t whole(int deci) noexcept { return uint32_t(deci < 0 ? -deci : deci) / 10u; }
uint32_t tenth(int deci) noexcept { return uint32_t(deci < 0 ? -deci : deci) % 10u; }

uint32_t lut_khz(uint32_t row) noexcept {
    return (row >> 30) != 0u ? (row & 0xffu) * kXoKhz : kAltKhz;
}

} // namespace

int decode(uint32_t status) noexcept {
    const uint32_t v = status & 0xfffu;
    return (v & 0x800u) != 0u ? int(v) - 0x1000 : int(v);
}

uint32_t enabled_mask(uint32_t srot_ctrl, uint32_t sensors) noexcept {
    if ((srot_ctrl & 1u) == 0u || ((srot_ctrl >> 21) & 1u) == 0u) return 0;
    const uint32_t all = sensors >= 16u ? 0xffffu : (1u << sensors) - 1u;
    return (srot_ctrl >> 3) & all;
}

bool read_sensor(const Bus &b, uint32_t block, uint32_t sensor, int &deci) noexcept {
    uint32_t v[kReadTries]{};
    for (uint32_t i = 0; i < kReadTries; ++i) {
        const uint32_t s = b.rd(b.ctx, Win::Tm, block, kTmStatus + 4u * sensor);
        v[i] = s & 0xfffu;
        if ((s & kValidBit) != 0u) {
            deci = decode(v[i]);
            return true;
        }
    }
    if (v[0] == v[1]) {
        deci = decode(v[1]);
        return true;
    }
    if (v[1] == v[2]) {
        deci = decode(v[2]);
        return true;
    }
    return false;
}

int crit_from_bootarg(int degrees) noexcept {
    if (degrees <= 0) return kCritDefault;
    const int deci = degrees * 10;
    return deci < kCritMin ? kCritMin : deci > kCritMax ? kCritMax : deci;
}

uint32_t Guard::start(const Bus &b, int crit_deci) noexcept {
    b_ = b;
    crit_ = crit_deci;
    watched_ = over_ = polls_ = bad_ = 0;
    hot_ = 0;
    warned_ = gpu_hot_ = complete_ = false;
    for (uint32_t i = 0; i < kNumBlocks; ++i) {
        const uint32_t ctrl = b.rd(b.ctx, Win::Srot, i, kSrotCtrl);
        mask_[i] = enabled_mask(ctrl, kBlocks[i].sensors);
        uint32_t n = 0;
        for (uint32_t m = mask_[i]; m != 0u; m &= m - 1u) ++n;
        watched_ += n;
        b.log("[Q8B-THERMAL] tsens%u: ctrl 0x%x, %u of %u sensors in degrees\n", i, ctrl, n, kBlocks[i].sensors);
    }
    if (watched_ == 0u)
        b.log("[Q8B-THERMAL] no sensor readable: NO thermal protection from this driver (firmware only)\n", 0, 0, 0,
              0);
    else
        b.log("[Q8B-THERMAL] watching %u sensors, critical limit %u.%u C (power off after %u polls)\n", watched_,
              whole(crit_), tenth(crit_), kCritPolls);
    return watched_;
}

Action Guard::poll() noexcept {
    complete_ = false;
    if (watched_ == 0u) return Action::None;
    uint32_t good = 0;
    int hot = kPlausibleMin - 1, gpu = kPlausibleMin - 1;
    uint32_t hot_block = 0, hot_sensor = 0, gpu_block = 0, gpu_sensor = 0;
    for (uint32_t i = 0; i < kNumBlocks; ++i)
        for (uint32_t s = 0; s < kBlocks[i].sensors; ++s) {
            if (((mask_[i] >> s) & 1u) == 0u) continue;
            int t = 0;
            if (!read_sensor(b_, i, s, t)) continue;
            if (t < kPlausibleMin || t > kPlausibleMax) {
                if (bad_++ == 0u)
                    b_.log(t < 0 ? "[Q8B-THERMAL] tsens%u sensor %u reads implausible -%u.%u C: ignored\n"
                                 : "[Q8B-THERMAL] tsens%u sensor %u reads implausible %u.%u C: ignored\n",
                           i, s, whole(t), tenth(t));
                continue;
            }
            ++good;
            if (t > hot) hot = t, hot_block = i, hot_sensor = s;
            if ((i == 2 || i == 3) && s >= 1 && s <= 4 && t > gpu) gpu = t, gpu_block = i, gpu_sensor = s;
        }
    complete_ = good == watched_;
    for (uint32_t i = 0; i < kNumBlocks; ++i)
        complete_ = complete_ && mask_[i] != 0u;
    if (gpu >= kPlausibleMin) {
        if (!gpu_hot_ && gpu >= kGpuHot) {
            gpu_hot_ = true;
            b_.log("[Q8B-THERMAL] GPU at %u.%u C (tsens%u sensor %u): submissions throttled\n", whole(gpu),
                   tenth(gpu), gpu_block, gpu_sensor);
        } else if (gpu_hot_ && gpu < kGpuCool) {
            gpu_hot_ = false;
            b_.log("[Q8B-THERMAL] GPU at %u.%u C: throttle off\n", whole(gpu), tenth(gpu), 0, 0);
        }
    }
    if (hot < kPlausibleMin) return Action::None; /* nothing read this time */
    hot_ = hot;
    if (++polls_ % kReportEvery == 0u)
        b_.log("[Q8B-THERMAL] hottest %u.%u C (tsens%u sensor %u)\n", whole(hot), tenth(hot), hot_block, hot_sensor);
    if (!warned_ && hot >= kWarn) {
        warned_ = true;
        b_.log("[Q8B-THERMAL] hot: tsens%u sensor %u at %u.%u C\n", hot_block, hot_sensor, whole(hot), tenth(hot));
    } else if (warned_ && hot < kWarn - kWarnHyst) {
        warned_ = false;
    }
    if (hot < crit_) {
        over_ = 0;
        return Action::None;
    }
    if (++over_ < kCritPolls) return Action::None;
    b_.log("[Q8B-THERMAL] tsens%u sensor %u at %u.%u C: at the critical limit, powering off\n", hot_block,
           hot_sensor, whole(hot), tenth(hot));
    return Action::PowerOff;
}

Domain read_domain(const Bus &b, uint32_t domain) noexcept {
    Domain d{};
    d.enabled = (b.rd(b.ctx, Win::Epss, domain, kEpssEnable) & 1u) != 0u;
    d.running_khz = (b.rd(b.ctx, Win::Epss, domain, kEpssDomainState) & 0xffu) * kXoKhz;
    d.perf_index = b.rd(b.ctx, Win::Epss, domain, kEpssPerfState);
    uint32_t prev = 0;
    for (uint32_t i = 0; i < kLutMax; ++i) {
        const uint32_t row = b.rd(b.ctx, Win::Epss, domain, kEpssLut + 4u * i);
        if (row == 0u) break; /* an empty row: no table here */
        const uint32_t khz = lut_khz(row);
        if (i > 0 && khz == prev) break; /* qcom-cpufreq-hw: a repeat ends the table */
        if (i == d.perf_index) d.index_khz = khz;
        if (khz > d.max_khz) d.max_khz = khz;
        prev = khz;
        ++d.levels;
    }
    return d;
}

void report_cpu(const Bus &b) noexcept {
    for (uint32_t i = 0; i < 2; ++i) {
        const Domain d = read_domain(b, i);
        b.log(i == 0 ? "[Q8B-CPU] domain %u (A78C): enabled %u, running %u MHz, perf index %u"
                     : "[Q8B-CPU] domain %u (X1C): enabled %u, running %u MHz, perf index %u",
              i, d.enabled ? 1u : 0u, d.running_khz / 1000u, d.perf_index);
        b.log(" (%u MHz), %u levels up to %u MHz\n", d.index_khz / 1000u, d.levels, d.max_khz / 1000u, 0);
    }
}

} // namespace malum::q8b_thermal
