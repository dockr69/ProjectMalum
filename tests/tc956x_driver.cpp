// The TC956x Ethernet driver (malum-kext/tc956x_*) against a register model, one scenario per host unittest
// (tests/test_q8b_eth.py). BAR0 and BAR4 are sparse maps; every write and every delay goes into one ordered
// log, so scenarios can check the order Linux uses and the delay totals between two writes.
#include "tc956x_hw.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace ravyn::tc956x;

#define CHECK(expr)                                                                                          \
    do {                                                                                                     \
        if (!(expr)) {                                                                                       \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                          \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

struct Event {
    int bar; // 0, 4, or -1 for a delay
    uint32_t off, val;
};

std::map<uint32_t, uint32_t> g_bar0, g_bar4;
std::vector<Event> g_log;
alignas(4096) uint8_t g_dma[65536];

uint32_t bar0_rd(uint32_t off) noexcept {
    return g_bar0[off];
}
void bar0_wr(uint32_t off, uint32_t v) noexcept {
    g_log.push_back({0, off, v});
    g_bar0[off] = v;
}
uint32_t bar4_rd(uint32_t off) noexcept {
    return g_bar4[off];
}
void bar4_wr(uint32_t off, uint32_t v) noexcept {
    g_log.push_back({4, off, v});
    g_bar4[off] = v;
}
void sync(void *, uint32_t) noexcept {}
void delay_us(uint32_t us) noexcept {
    g_log.push_back({-1, 0, us});
}

Env env() {
    return Env{{bar0_rd, bar0_wr}, {bar4_rd, bar4_wr}, {g_dma, 0x8'0000'0000ull, sizeof g_dma}, sync, delay_us};
}

void reset_model() {
    g_bar0.clear();
    g_bar4.clear();
    g_log.clear();
    g_bar4[kNcid] = 0x00000051u; // a plausible revision byte; the model has no other identity
}

// index of the first write to (bar, off) at or after `from`, or -1
int find_write(int bar, uint32_t off, size_t from = 0) {
    for (size_t i = from; i < g_log.size(); ++i)
        if (g_log[i].bar == bar && g_log[i].off == off) return static_cast<int>(i);
    return -1;
}

int last_write(int bar, uint32_t off) {
    for (size_t i = g_log.size(); i-- > 0;)
        if (g_log[i].bar == bar && g_log[i].off == off) return static_cast<int>(i);
    return -1;
}

uint64_t delay_between(int from, int to) {
    uint64_t us = 0;
    for (int i = from + 1; i < to; ++i)
        if (g_log[i].bar == -1) us += g_log[i].val;
    return us;
}

uint64_t delay_after(int from) {
    return delay_between(from, static_cast<int>(g_log.size()));
}

bool common_bits() {
    reset_model();
    // all ones before: every bit the driver must clear is set, and MAC bits it does not own (MAC0 TX clock 7,
    // MAC0 reset 7) must survive
    g_bar4[kClkCtrl[0]] = 0xffffffffu;
    g_bar4[kRstCtrl[0]] = 0xffffffffu;
    CHECK(common_init(env()));
    const uint32_t clk = g_bar4[kClkCtrl[0]], rst = g_bar4[kRstCtrl[0]];
    for (uint32_t b : {kBitMcu, kBitIntc, kBitSram, kBitUart0, kBitPll, kBitSgmii, kBitRefclko})
        CHECK((clk & (1u << b)) == 0);
    CHECK(clk & (1u << kBitMsigen));
    CHECK(clk & (1u << 7));
    for (uint32_t b : {kBitMcu, kBitMcu1, kBitIntc, kBitUart0}) CHECK(rst & (1u << b));
    CHECK(rst & (1u << 7));
    CHECK((rst & (1u << kBitMsigen)) == 0);
    CHECK(common_ready());
    CHECK(common_revision() == 0x51u);
    return true;
}

bool common_order() {
    reset_model();
    CHECK(common_init(env()));
    const int tamap = find_write(0, kTamap + kTamapSrcLo);
    CHECK(tamap >= 0);
    // MSIGEN held in reset with its clock off before the TAMAP, released after it, clock first
    int msigen_off = -1;
    for (int i = 0; i < tamap; ++i)
        if (g_log[i].bar == 4 && g_log[i].off == kRstCtrl[0] && (g_log[i].val & (1u << kBitMsigen))) msigen_off = i;
    CHECK(msigen_off >= 0);
    int clk_on = -1, rst_off = -1;
    for (size_t i = tamap; i < g_log.size(); ++i) {
        if (clk_on < 0 && g_log[i].bar == 4 && g_log[i].off == kClkCtrl[0] && (g_log[i].val & (1u << kBitMsigen)))
            clk_on = static_cast<int>(i);
        if (rst_off < 0 && g_log[i].bar == 4 && g_log[i].off == kRstCtrl[0] &&
            !(g_log[i].val & (1u << kBitMsigen)))
            rst_off = static_cast<int>(i);
    }
    CHECK(clk_on > tamap && rst_off > clk_on);
    // PHY resets (GPIO 0 and 1, active low): driven low before switched to output, held >= 11 ms, then
    // released and left >= 70 ms before the PHY may be touched
    const int low = find_write(4, kGpioOut0);
    const int out = find_write(4, kGpioEn0);
    CHECK(low >= 0 && out > low);
    CHECK((g_log[low].val & 3u) == 0 && (g_log[out].val & 3u) == 0);
    const int high = last_write(4, kGpioOut0);
    CHECK(high > out && (g_log[high].val & 3u) == 3u);
    CHECK(delay_between(out, high) >= 11000);
    CHECK(delay_after(high) >= 70000);
    return true;
}

bool tamap_contents() {
    reset_model();
    CHECK(common_init(env()));
    CHECK(g_bar0[kTamap + kTamapSrcLo] == 0x47u); // ATR_IMPL | ATR_SIZE 35 (2^36 bytes)
    CHECK(g_bar0[kTamap + kTamapSrcHi] == 0x10u); // AXI 0x10_0000_0000
    CHECK(g_bar0[kTamap + kTamapTrslLo] == 0u && g_bar0[kTamap + kTamapTrslHi] == 0u);
    CHECK(g_bar0[kTamap + kTamapTrslParam] == 0u);
    for (uint32_t e = 1; e < 4; ++e)
        for (uint32_t r : {kTamapSrcLo, kTamapSrcHi, kTamapTrslLo, kTamapTrslHi, kTamapTrslParam})
            CHECK(find_write(0, kTamap + e * kTamapStride + r) >= 0 && g_bar0[kTamap + e * kTamapStride + r] == 0u);
    // entry 0 is enabled last: SRC_LO carries ATR_IMPL
    CHECK(find_write(0, kTamap + kTamapSrcLo) > find_write(0, kTamap + kTamapTrslParam));
    return true;
}

bool firmware_tamap_reported() {
    reset_model();
    g_bar0[kTamap + kTamapSrcLo] = 0x1234'0047u;
    g_bar0[kTamap + kTamapSrcHi] = 0x20u;
    g_bar0[kTamap + kTamapTrslLo] = 0x8000'0000u;
    CHECK(common_init(env()));
    const Tamap prior = common_prior_tamap();
    CHECK(prior.src_lo == 0x1234'0047u && prior.src_hi == 0x20u && prior.trsl_lo == 0x8000'0000u);
    CHECK(g_bar0[kTamap + kTamapSrcLo] == 0x47u);
    return true;
}

bool msigen_masked() {
    reset_model();
    g_bar4[kMsigen[0] + kMsiOutEn] = 0xffffffffu;
    g_bar4[kMsigen[1] + kMsiOutEn] = 0xffffffffu;
    CHECK(common_init(env()));
    CHECK(g_bar4[kMsigen[0] + kMsiOutEn] == 0u && g_bar4[kMsigen[1] + kMsiOutEn] == 0u);
    // masked after MSIGEN has its clock and leaves reset, or the write is lost
    int rst_off = -1;
    for (size_t i = 0; i < g_log.size(); ++i)
        if (g_log[i].bar == 4 && g_log[i].off == kRstCtrl[0] && !(g_log[i].val & (1u << kBitMsigen)) &&
            find_write(0, kTamap + kTamapSrcLo) < static_cast<int>(i))
            rst_off = static_cast<int>(i), i = g_log.size();
    CHECK(rst_off >= 0 && find_write(4, kMsigen[0] + kMsiOutEn) > rst_off);
    return true;
}

bool dead_function_is_refused() {
    reset_model();
    g_bar4[kNcid] = 0xffffffffu; // the read of a function that has gone (or a powered-off port) returns all ones
    CHECK(!common_init(env()));
    CHECK(!common_ready());
    CHECK(find_write(0, kTamap + kTamapSrcLo) < 0);
    CHECK(find_write(4, kGpioEn0) < 0);
    return true;
}

struct Scenario {
    const char *name;
    bool (*fn)();
};
const Scenario kScenarios[] = {
    {"common_bits", common_bits},       {"common_order", common_order},
    {"tamap_contents", tamap_contents}, {"firmware_tamap_reported", firmware_tamap_reported},
    {"msigen_masked", msigen_masked},   {"dead_function_is_refused", dead_function_is_refused},
};

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    for (const Scenario &s : kScenarios)
        if (!std::strcmp(argv[1], s.name)) {
            const bool ok = s.fn();
            std::printf("%s %s\n", s.name, ok ? "PASS" : "FAIL");
            return ok ? 0 : 1;
        }
    std::fprintf(stderr, "unknown scenario %s\n", argv[1]);
    return 2;
}
