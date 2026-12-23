/* Host scenarios for malum-kext/q8b_audio_check.*; run by tests/test_q8b_audio_check.py. */
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "q8b_audio_check.hpp"

using namespace malum::q8b_audio_check;

namespace {

int g_failures = 0;
#define CHECK(c) \
    do { \
        if (!(c)) std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c), ++g_failures; \
    } while (0)

struct Board {
    std::map<uint64_t, uint32_t> regs;
    std::vector<uint64_t> reads;
    std::vector<std::string> logged;
};
Board all_on() {
    Board b;
    for (const Power &p : kDpPower) b.regs[p.phys] = p.kind == Power::kDomain ? 0xf822f001u : 1u;
    return b;
}
Bus bus(Board &b) {
    return {&b,
            [](void *c, uint64_t phys) {
                Board &x = *static_cast<Board *>(c);
                x.reads.push_back(phys);
                return x.regs.at(phys);
            },
            [](void *c, const Power &p, uint32_t, bool) { static_cast<Board *>(c)->logged.push_back(p.name); }};
}

void power_all_on() {
    Board b = all_on();
    CHECK(first_off(bus(b)) == nullptr);
    CHECK(b.reads.size() == std::size(kDpPower) && b.logged.size() == b.reads.size());
    CHECK(b.reads[0] == 0x00127004);  // before the first dispcc register
    CHECK(b.reads[1] == 0x0af03000);  // before the clocks
}

/* Nothing behind a register that is off may be read: that read would stop the SoC. */
void power_stops_at_first_off() {
    for (size_t i = 0; i < std::size(kDpPower); ++i) {
        Board b = all_on();
        b.regs[kDpPower[i].phys] = kDpPower[i].kind == Power::kDomain ? 0u : 0x80000000u;
        CHECK(first_off(bus(b)) == &kDpPower[i]);
        CHECK(b.reads.size() == i + 1);
    }
}

void power_bits() {
    CHECK(is_on(Power::kGated, 0x80000003u));   // enabled, gated by the hardware while idle
    CHECK(!is_on(Power::kGated, 0x80000001u));  // enabled, but off
    CHECK(!is_on(Power::kClock, 0x80000003u));
    CHECK(is_on(Power::kClock, 0x00000220u));   // as the board's running PCIe clocks read
    for (auto k : {Power::kDomain, Power::kClock, Power::kGated}) CHECK(!is_on(k, 0xffffffffu));
}

constexpr uint32_t kUsf = 1u << 10, kExt = 1u << 3, kValid = 1u << 31, kExtValid = 1u << 10, kByp = 1u << 16;
struct Smmu {
    uint32_t r[1024]{};
    Smmu(uint32_t scr0, uint32_t groups) { r[0] = scr0, r[8] = groups; }
    uint32_t &smr(uint32_t i) { return r[0x200 + i]; }
    uint32_t &s2cr(uint32_t i) { return r[0x300 + i]; }
};

void stream_switch() {
    Smmu s(kUsf, 8);
    s.smr(2) = kValid | 0xc01;
    s.s2cr(2) = 5;  // translate, context bank 5
    const Smmu before = s;
    CHECK(route(s.r, kAudioSid) == Dma::Switched);
    CHECK(!std::memcmp(&s, &before, sizeof s));  // looking changes nothing
    int32_t at = -1;
    CHECK(open_stream(s.r, kAudioSid, &at) == Dma::Switched && at == 2);
    CHECK(s.s2cr(2) == (kByp | 5u) && route(s.r, kAudioSid) == Dma::Bypass);
    CHECK(open_stream(s.r, kAudioSid, &at) == Dma::Bypass && at == -1);
}

void stream_claims_a_group() {
    Smmu s(kUsf, 8);
    s.smr(0) = kValid | 0x820, s.s2cr(0) = kByp;
    s.smr(7) = kValid | 0x800;  // the top one is taken
    CHECK(route(s.r, kAudioSid) == Dma::Unmatched);
    int32_t at = -1;
    CHECK(open_stream(s.r, kAudioSid, &at) == Dma::Switched && at == 6);
    CHECK(s.smr(6) == (kValid | 0xc01) && s.s2cr(6) == kByp);
    CHECK(s.smr(0) == (kValid | 0x820) && s.smr(7) == (kValid | 0x800));
    CHECK(route(s.r, 0x820) == Dma::Bypass);

    Smmu e(kUsf | kExt, 4);
    CHECK(open_stream(e.r, kAudioSid, &at) == Dma::Switched && at == 3);
    CHECK(e.smr(3) == 0xc01 && e.s2cr(3) == (kByp | kExtValid));
}

void stream_refusals() {
    int32_t at = -1;
    Smmu full(kUsf, 2);
    full.smr(0) = kValid | 1, full.smr(1) = kValid | 2;
    CHECK(open_stream(full.r, kAudioSid, &at) == Dma::Unmatched);

    Smmu twice(kUsf, 2);
    twice.smr(0) = twice.smr(1) = kValid | 0xc01;
    CHECK(open_stream(twice.r, kAudioSid, &at) == Dma::Multiple);

    Smmu owned(kUsf, 4);  // a hypervisor turns every bypass into a fault
    CHECK(open_stream(owned.r, kAudioSid, &at, [](volatile uint32_t *reg, uint32_t v) {
              *reg = v == kByp ? 2u << 16 : v;
          }) == Dma::WriteIgnored);
    CHECK(!(owned.smr(3) & kValid));
}

void refresh() {
    CHECK(refresh_mhz(100, 130, 500'000'000) == 60'000);
    CHECK(refresh_mhz(0xfffffff8u, 7, 500'000'000) == 30'000);  // the counter wraps
    CHECK(refresh_mhz(5, 5, 500'000'000) == 0);
    CHECK(refresh_mhz(9, 5, 500'000'000) == 0);
    CHECK(refresh_mhz(0, 30, 0) == 0);
}

} // namespace

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(); } scenarios[] = {
        {"power_all_on", power_all_on},   {"power_stops_at_first_off", power_stops_at_first_off},
        {"power_bits", power_bits},       {"stream_switch", stream_switch},
        {"stream_claims_a_group", stream_claims_a_group}, {"stream_refusals", stream_refusals},
        {"refresh", refresh},
    };
    for (const auto &s : scenarios)
        if (argc == 2 && !std::strcmp(argv[1], s.name)) {
            s.run();
            if (g_failures == 0) std::printf("%s PASS\n", s.name);
            return g_failures != 0;
        }
    std::printf("FAIL unknown scenario\n");
    return 2;
}
