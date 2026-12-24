/* Host scenarios for malum-kext/q8b_dp_audio against a plain register model that logs every access.
 * Register offsets and expected words are literals on purpose: they check the module's constants.
 * Usage: q8b_dp_audio <scenario>; prints "<scenario> PASS" or FAIL lines. */
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#include "q8b_dp_audio.hpp"
#include "q8b_regdump.hpp"

namespace dp = malum::q8b_dp_audio;
using dp::Result;

static_assert(malum::q8b_regdump::kDisplay[2].phys == dp::kDp2LinkPhys);
static_assert(malum::q8b_regdump::kDisplay[2].size == dp::kDp2LinkSize);

namespace {

int g_failures;
#define CHECK(c) ((c) ? void() : (void)(++g_failures, std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c)))

using Writes = std::vector<std::pair<uint32_t, uint32_t>>;

struct Model {
    uint32_t reg[dp::kDp2LinkSize / 4]{};
    uint32_t stuck = ~0u;  // this register ignores writes
    int reads = 0;
    Writes writes;
    uint32_t &at(uint32_t off) {
        CHECK(off % 4 == 0 && off < dp::kDp2LinkSize);
        return reg[off / 4 % (dp::kDp2LinkSize / 4)];
    }
};

uint32_t rd(void *ctx, uint32_t off) {
    auto &m = *static_cast<Model *>(ctx);
    ++m.reads;
    return m.at(off);
}
void wr(void *ctx, uint32_t off, uint32_t v) {
    auto &m = *static_cast<Model *>(ctx);
    m.writes.emplace_back(off, v);
    if (off != m.stuck) m.at(off) = v;
}
dp::Bus bus(Model &m) { return {&m, rd, wr}; }

/* Link enabled and ready; `lanes` in CONFIGURATION_CTRL bits 5:4 as lanes - 1. */
Model running(uint32_t lanes = 4) {
    Model m;
    m.at(0x000) = 1;
    m.at(0x008) = (lanes - 1) << 4;
    m.at(0x040) = 1;
    return m;
}

/* The parity nibbles make a Reed-Solomon codeword over GF(16), x^4 + x + 1: low header nibble, high header nibble,
 * low parity nibble, high parity nibble, highest power first, is zero at x = 1 and x = 2. Checked by exponents, not
 * with the module's formula. */
uint32_t at_two(const uint32_t (&nibble)[4]) {
    static const uint32_t power[15] = {1, 2, 4, 8, 3, 6, 12, 11, 5, 10, 7, 14, 15, 13, 9};
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 4; ++i)
        for (uint32_t e = 0; e < 15; ++e)
            if (power[e] == nibble[i]) sum ^= power[(e + 3 - i) % 15];
    return sum;
}

void parity() {
    /* worked by hand from the power table */
    static const uint8_t known[][2] = {{0x00, 0x00}, {0x01, 0x67}, {0x02, 0xce}, {0x05, 0xd8}, {0x06, 0x71},
                                       {0x0f, 0x4b}, {0x17, 0x35}, {0x1b, 0xd7}, {0x44, 0x33}, {0x84, 0x84}};
    for (const auto &k : known) CHECK(dp::header_parity(k[0]) == k[1]);
    for (uint32_t h = 0; h < 256; ++h) {
        const uint32_t p = dp::header_parity(static_cast<uint8_t>(h));
        const uint32_t n[4] = {h & 15, h >> 4, p & 15, p >> 4};
        CHECK((n[0] ^ n[1] ^ n[2] ^ n[3]) == 0);
        CHECK(at_two(n) == 0);
    }
}

void enable_sequence() {
    Model m = running();
    CHECK(dp::enable(bus(m), 2, 5400) == Result::kOk);
    const Writes want = {
        {0x228, 0x00100066},                       // SDP_CFG: the five audio packets
        {0x22c, 0x00000000},                       // SDP_CFG2
        {0x240, 0xce020000}, {0x244, 0x67010000},  // stream, two channels
        {0x230, 0x67010000}, {0x234, 0x33443517},  // timestamp
        {0x2a8, 0x84840000}, {0x2ac, 0x3344d71b},  // infoframe
        {0x278, 0xd8050000}, {0x27c, 0x00004b0f},  // copy management
        {0x290, 0x71060000}, {0x294, 0x00004b0f},  // ISRC
        {0x210, 0x80004120},                       // ACR_CTRL, 5.4 Gbit/s
        {0x044, 0x00000005},                       // MAINLINK_LEVELS, four lanes
        {0x200, 0x00000001},                       // AUDIO_CFG: last
    };
    CHECK(m.writes == want);
    /* once more over its own result, with other channels */
    m.writes.clear();
    CHECK(dp::enable(bus(m), 8, 5400) == Result::kOk);
    CHECK(m.at(0x244) == ((uint32_t{dp::header_parity(7)} << 24) | 0x070000));
    CHECK(m.at(0x228) == 0x00100066 && m.at(0x200) == 1);
}

void channels_rates_lanes() {
    for (uint32_t ch = 2; ch <= 8; ++ch) {
        Model m = running();
        CHECK(dp::enable(bus(m), ch, 2700) == Result::kOk);
        CHECK((m.at(0x244) >> 16 & 0xff) == ch - 1 && (m.at(0x244) & 0xffff) == 0);
    }
    static const uint32_t rates[][2] = {
        {1620, 0x80004100}, {2700, 0x80004110}, {5400, 0x80004120}, {8100, 0x80004130}};
    for (const auto &r : rates) {
        Model m = running();
        CHECK(dp::enable(bus(m), 2, r[0]) == Result::kOk && m.at(0x210) == r[1]);
    }
    static const uint32_t levels[][2] = {{1, 14}, {2, 8}, {4, 5}};
    for (const auto &l : levels) {
        Model m = running(l[0]);
        CHECK(dp::enable(bus(m), 2, 2700) == Result::kOk && m.at(0x044) == l[1]);
    }
}

void untouched_bits_survive() {
    Model m = running(2);
    for (uint32_t off = 0; off < dp::kDp2LinkSize; off += 4) m.at(off) = 0xffffffff;
    m.at(0x000) = 0xfffffffd;  // enabled, not in reset
    m.at(0x008) = 0xffffffdf;  // two lanes
    m.at(0x294) = 0xff44ffff;  // ISRC header byte 3 is kept, its parity recomputed
    Model before = m;
    CHECK(dp::enable(bus(m), 2, 1620) == Result::kOk);
    CHECK(m.at(0x228) == 0xffffffff && m.at(0x22c) == 0xfffffffc);
    CHECK(m.at(0x044) == 0xffffffe8 && m.at(0x200) == 0xffffffff);
    CHECK(m.at(0x294) == 0x33444b0f);
    static const uint32_t audio[] = {0x044, 0x200, 0x210, 0x228, 0x22c, 0x230, 0x234, 0x240,
                                     0x244, 0x278, 0x27c, 0x290, 0x294, 0x2a8, 0x2ac};
    for (uint32_t off = 0; off < dp::kDp2LinkSize; off += 4) {
        bool ours = false;
        for (uint32_t a : audio) ours |= a == off;
        if (!ours) CHECK(m.at(off) == before.at(off));
    }
    /* the other way round: nothing but the audio bits appears in a clear register */
    Model z = running(1);
    CHECK(dp::enable(bus(z), 2, 1620) == Result::kOk);
    CHECK(z.at(0x228) == 0x00100066 && z.at(0x22c) == 0 && z.at(0x044) == 14 && z.at(0x200) == 1);
}

void refusals_write_nothing() {
    static const uint32_t bad[][2] = {{0, 5400}, {1, 5400}, {9, 5400}, {~0u, 5400}, {2, 0}, {2, 5401}, {2, 540000}};
    for (const auto &a : bad) {
        Model m = running();
        CHECK(dp::enable(bus(m), a[0], a[1]) == Result::kBadArgument);
        CHECK(m.reads == 0 && m.writes.empty());
    }
    struct Case { uint32_t off, value; Result want; };
    static const Case cases[] = {
        {0x000, 0, Result::kLinkDown},          // main link off
        {0x000, 3, Result::kLinkDown},          // in reset
        {0x000, 0xffffffff, Result::kLinkDown}, // the block does not answer
        {0x040, 0, Result::kLinkDown},          // not ready
        {0x040, 0xfffffffe, Result::kLinkDown}, // training patterns only
        {0x008, 0x20, Result::kBadLanes},       // three lanes
    };
    for (const Case &c : cases) {
        Model m = running();
        m.at(c.off) = c.value;
        CHECK(dp::enable(bus(m), 2, 5400) == c.want);
        CHECK(m.writes.empty());
    }
}

void disable() {
    Model m = running();
    m.at(0x000) = m.at(0x040) = 0;  // the link may be gone already
    m.at(0x200) = 0xa5a5a5a5;
    CHECK(dp::disable(bus(m)) == Result::kOk);
    CHECK((m.writes == Writes{{0x200, 0xa5a5a5a4}}));
}

void enable_bit_not_held() {
    Model m = running();
    m.stuck = 0x200;
    CHECK(dp::enable(bus(m), 2, 5400) == Result::kNotHeld);
    m.at(0x200) = 1;
    CHECK(dp::disable(bus(m)) == Result::kNotHeld);
}

/* Pixel clock / link clock as MVID / NVID, totals as vertical << 16 | horizontal. */
void rate_from_video() {
    struct Case { uint32_t pixel_khz, h, v, mbps, mhz; };
    static const Case cases[] = {
        {594000, 4400, 2250, 5400, 60000}, {594000, 4400, 2250, 8100, 58000},  // 4K at 60 Hz
        {148500, 2200, 1125, 2700, 60000}, {148500, 2200, 1125, 1620, 62000},  // 1080p at 60 Hz
        {148352, 2200, 1125, 2700, 60000},                              // 59.94 Hz
        {533250, 4000, 2222, 5400, 60000},                              // 4K at 60 Hz, reduced blanking
        {297000, 4400, 2250, 2700, 30000}, {297000, 4400, 2250, 5400, 28000},  // 4K at 30 Hz
    };
    for (const Case &c : cases) {
        Model m = running();
        m.at(0x010) = static_cast<uint32_t>(uint64_t{c.pixel_khz} * 0x8000 / (c.mbps * 100));
        m.at(0x018) = 0x8000;
        m.at(0x01c) = c.v << 16 | c.h;
        CHECK(dp::rate_at(bus(m), c.mhz) == c.mbps);
        CHECK(dp::rate_at(bus(m), 0) == 0);
        CHECK(m.writes.empty());
    }
    /* nothing to go by, or no rate that gives 60 Hz */
    static const uint32_t none[][3] = {{0, 0, 0}, {0x1000, 0, 2250u << 16 | 4400}, {0x1000, 0x8000, 0},
                                       {~0u, ~0u, ~0u}, {0x100, 0x8000, 2250u << 16 | 4400},
                                       {0x8000 * 2475 / 5400 * 2 / 3, 0x8000, 2250u << 16 | 4400}};
    for (const auto &n : none) {
        Model m = running();
        m.at(0x010) = n[0], m.at(0x018) = n[1], m.at(0x01c) = n[2];
        CHECK(dp::rate_at(bus(m), 60000) == 0);
    }
}

} // namespace

int main(int argc, char **argv) {
    static const struct { const char *name; void (*run)(); } scenarios[] = {
        {"parity", parity},
        {"enable_sequence", enable_sequence},
        {"channels_rates_lanes", channels_rates_lanes},
        {"untouched_bits_survive", untouched_bits_survive},
        {"refusals_write_nothing", refusals_write_nothing},
        {"disable", disable},
        {"rate_from_video", rate_from_video},
        {"enable_bit_not_held", enable_bit_not_held},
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
