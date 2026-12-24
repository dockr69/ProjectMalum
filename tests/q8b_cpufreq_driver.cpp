/* Host scenarios for malum-kext/q8b_cpufreq: the frequency tables, the requests and the policy. */
#include "q8b_cpufreq.hpp"

#include <cstdio>
#include <cstring>

using namespace malum::q8b_cpufreq;
using namespace malum::q8b_thermal;

#define CHECK(c)                                                                                                  \
    do {                                                                                                          \
        if (!(c)) {                                                                                               \
            std::printf("line %d: %s\n", __LINE__, #c);                                                           \
            return false;                                                                                         \
        }                                                                                                         \
    } while (0)

namespace {

struct Fake {
    uint32_t reg[2][0x400]{};
    uint32_t writes = 0;
};
Fake g;

uint32_t rd(void *, uint32_t d, uint32_t off) { return g.reg[d][off / 4]; }
void wr(void *, uint32_t d, uint32_t off, uint32_t v) {
    ++g.writes;
    g.reg[d][off / 4] = v;
}
const malum::q8b_cpufreq::Bus kBus{nullptr, rd, wr};

/* rows: 300 MHz, then 19.2 MHz steps of L = 21, 31, 52, 60, 80, 100, top; a repeat of the last one ends it */
void board(uint32_t top0 = 127, uint32_t top1 = 156, bool per_core = true) {
    g = Fake{};
    for (uint32_t d = 0; d < 2; ++d) {
        const uint32_t top = d ? top1 : top0, l[] = {0, 21, 31, 52, 60, 80, 100, top, top};
        for (uint32_t i = 0; i < 9; ++i) g.reg[d][kEpssLut / 4 + i] = (i ? 1u << 30 : 0u) | (4u << 16) | l[i];
        g.reg[d][kEpssEnable / 4] = 1;
        g.reg[d][kDcvsCtrl / 4] = per_core;
        g.reg[d][kEpssDomainState / 4] = top;
    }
}
uint32_t req(uint32_t d, uint32_t core = 0) { return g.reg[d][kEpssPerfState / 4 + core]; }

void run(Governor &v, uint32_t n, uint32_t big, uint32_t little) {
    const uint32_t load[kCpus] = {little, 0, big, 0, 0, 0, 0, 0};
    for (uint32_t i = 0; i < n; ++i) v.sample(load);
}

bool starts_at_the_top_and_idles_at_the_floor() {
    board();
    Governor v;
    CHECK(v.start(kBus));
    for (uint32_t c = 0; c < 4; ++c) CHECK(req(0, c) == 7 && req(1, c) == 7);
    run(v, 20, 30, 30);
    for (uint32_t c = 0; c < 4; ++c) CHECK(req(0, c) == 4 && req(1, c) == 4); /* 1152 MHz: the first >= 1 GHz */
    CHECK(v.floor_mhz(0) == 1152 && v.requested_mhz(1) == 1152 && v.running_mhz(1) == 2995);
    const uint32_t w = g.writes;
    run(v, 100, 30, 30);
    CHECK(g.writes == w); /* nothing changes, nothing is written */
    return true;
}

bool load_goes_to_the_top_in_one_sample_and_only_its_domain() {
    board();
    Governor v;
    CHECK(v.start(kBus));
    run(v, 20, 0, 0);
    run(v, 1, 900, 0);
    CHECK(req(1) == 7 && req(0) == 4);
    run(v, 5, 0, 0);
    CHECK(req(1) == 7); /* held for a while */
    run(v, 20, 0, 0);
    CHECK(req(1) == 4);
    return true;
}

bool a_steady_load_settles() {
    board();
    Governor v;
    CHECK(v.start(kBus));
    run(v, 20, 0, 0);
    /* 450 permille at 1152 MHz wants 1296 MHz: nearest level is 1152 */
    run(v, 50, 450, 0);
    CHECK(req(1) == 4 && v.changes() == 2);
    return true;
}

bool one_request_for_the_domain_without_per_core_voting() {
    board(127, 156, false);
    Governor v;
    CHECK(v.start(kBus));
    run(v, 20, 0, 0);
    CHECK(req(0) == 4 && req(0, 1) == 0 && req(1, 3) == 0);
    return true;
}

bool unusable_tables_are_left_alone() {
    Governor v;
    board();
    g.reg[1][kEpssEnable / 4] = 0;
    CHECK(!v.start(kBus) && g.writes == 0);
    board();
    std::memset(&g.reg[0][kEpssLut / 4], 0, 40 * 4);
    CHECK(!v.start(kBus) && g.writes == 0);
    board();
    g.reg[1][kEpssLut / 4 + 6] = 1u << 30 | 10; /* goes down */
    CHECK(!v.start(kBus) && g.writes == 0);
    run(v, 5, 900, 900);
    v.release();
    CHECK(g.writes == 0);
    return true;
}

bool release_goes_back_to_the_top() {
    board();
    Governor v;
    CHECK(v.start(kBus));
    run(v, 20, 0, 0);
    v.release();
    CHECK(req(0, 3) == 7 && req(1, 3) == 7);
    return true;
}

bool cpus_and_domains() {
    const uint32_t want[] = {0, 1, 1, 1, 1, 0, 0, 0};
    for (uint32_t c = 0; c < 8; ++c) CHECK(domain_of_cpu(c) == want[c]);
    return true;
}

} // namespace

int main() {
    const bool ok = starts_at_the_top_and_idles_at_the_floor() &&
                    load_goes_to_the_top_in_one_sample_and_only_its_domain() && a_steady_load_settles() &&
                    one_request_for_the_domain_without_per_core_voting() && unusable_tables_are_left_alone() &&
                    release_goes_back_to_the_top() && cpus_and_domains();
    std::printf("q8b_cpufreq %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
