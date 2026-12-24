/* SC8280XP CPU clock governor; see q8b_cpufreq.hpp. */
#include "q8b_cpufreq.hpp"

namespace malum::q8b_cpufreq {

using q8b_thermal::kEpssDomainState, q8b_thermal::kEpssEnable, q8b_thermal::kEpssLut, q8b_thermal::kEpssPerfState;

bool Governor::start(const Bus &b) noexcept {
    for (uint32_t i = 0; i < kDomains; ++i) {
        Domain &d = d_[i];
        d.table.count = 0;
        if (!(b.rd(b.ctx, i, kEpssEnable) & 1u)) return false;
        uint32_t prev = 0;
        for (uint32_t n = 0; n < q8b_thermal::kLutMax; ++n) {
            const uint32_t row = b.rd(b.ctx, i, kEpssLut + 4u * n);
            if (row == 0u) break;
            const uint32_t hz = (row >> 30 ? (row & 0xffu) * q8b_thermal::kXoKhz : q8b_thermal::kAltKhz) * 1000u;
            if (n > 0 && hz == prev) break; /* a repeat ends the table */
            if (hz < prev) return false;
            prev = hz;
            if (hz < kFloorHz) continue;
            if (d.table.count == dvfs::kMaxLevels) return false;
            if (d.table.count == 0) d.first = n;
            d.table.hz[d.table.count++] = hz;
        }
        if (d.table.count < 2) return false;
        d.per_core = b.rd(b.ctx, i, kDcvsCtrl) & 1u;
        d.state = {d.table.count - 1u, 1u};
    }
    b_ = b;
    release();
    return true;
}

void Governor::request(uint32_t domain, uint32_t level) noexcept {
    Domain &d = d_[domain];
    d.state.idx = level;
    for (uint32_t c = 0; c < (d.per_core ? kCores : 1u); ++c)
        b_.wr(b_.ctx, domain, kEpssPerfState + 4u * c, d.first + level);
}

void Governor::release() noexcept {
    if (!b_.wr) return;
    for (uint32_t i = 0; i < kDomains; ++i) request(i, d_[i].table.count - 1u);
}

void Governor::sample(const uint32_t (&load)[kCpus]) noexcept {
    if (!b_.wr) return;
    uint32_t busiest[kDomains]{};
    for (uint32_t c = 0; c < kCpus; ++c) {
        uint32_t &m = busiest[domain_of_cpu(c)];
        if (load[c] > m) m = load[c];
    }
    for (uint32_t i = 0; i < kDomains; ++i) {
        dvfs::State &s = d_[i].state;
        if (s.rate_mult > 1u && busiest[i] <= dvfs::kDefaultUpPermille) {
            --s.rate_mult;
            continue;
        }
        const uint32_t was = s.idx;
        const uint32_t next =
            dvfs::evaluate(d_[i].table, dvfs::make_params(dvfs::kDefaultUpPermille, kHoldSamples), s, busiest[i], 0);
        if (busiest[i] > dvfs::kDefaultUpPermille) s.rate_mult = kHoldSamples;
        if (next == was) continue;
        ++changes_;
        request(i, next);
    }
}

uint32_t Governor::requested_mhz(uint32_t domain) const noexcept {
    return d_[domain].table.hz[d_[domain].state.idx] / 1000000u;
}

uint32_t Governor::running_mhz(uint32_t domain) const noexcept {
    return b_.rd ? (b_.rd(b_.ctx, domain, kEpssDomainState) & 0xffu) * q8b_thermal::kXoKhz / 1000u : 0u;
}

} // namespace malum::q8b_cpufreq
