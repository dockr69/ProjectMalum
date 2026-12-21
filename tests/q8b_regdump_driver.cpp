/* Host scenarios for malum-kext/q8b_regdump: only non-zero rows, every word read once, windows bounded. */
#include "q8b_regdump.hpp"

#include <cstdio>
#include <map>
#include <string>

using namespace ravyn::q8b_regdump;

#define CHECK(c)                                                                                                  \
    do {                                                                                                          \
        if (!(c)) {                                                                                               \
            std::printf("line %d: %s\n", __LINE__, #c);                                                           \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (0)

namespace {
std::map<std::pair<uint32_t, uint32_t>, uint32_t> g_regs, g_reads;
std::string g_out;
uint32_t g_max_off[16]{};

uint32_t rd(void *, uint32_t win, uint32_t off) {
    ++g_reads[{win, off}];
    if (off + 4 > g_max_off[win]) g_max_off[win] = off + 4;
    auto it = g_regs.find({win, off});
    return it == g_regs.end() ? 0u : it->second;
}
void row(const char *name, uint32_t off, const uint32_t w[4]) {
    char buf[128];
    std::snprintf(buf, sizeof buf, "%s +0x%03x: %08x %08x %08x %08x\n", name, off, w[0], w[1], w[2], w[3]);
    g_out += buf;
}
} // namespace

int main() {
    const Bus b{nullptr, rd, row};
    g_regs[{0, 0x4}] = 0x1;         /* dp2.ahb HPD_INT_STATUS */
    g_regs[{2, 0x1c}] = 0x04650898; /* dp2.link TOTAL_HOR_VER */
    g_regs[{5, 0x0}] = 0x1;         /* intf6 timing engine on */
    g_regs[{5, 0x27c}] = 0xabcd;    /* the last word of the last window */
    CHECK(dump(b, kDisplay, kNumDisplay) == 4);
    CHECK(g_out.find("dp2.ahb +0x000: 00000000 00000001 00000000 00000000\n") != std::string::npos);
    CHECK(g_out.find("dp2.link +0x010: 00000000 00000000 00000000 04650898\n") != std::string::npos);
    CHECK(g_out.find("mdp.intf6 +0x270: 00000000 00000000 00000000 0000abcd\n") != std::string::npos);
    uint32_t words = 0;
    for (uint32_t i = 0; i < kNumDisplay; ++i) {
        CHECK(g_max_off[i] == kDisplay[i].size); /* the whole window, nothing beyond */
        words += kDisplay[i].size / 4;
    }
    CHECK(g_reads.size() == words);
    for (const auto &r : g_reads) CHECK(r.second == 1); /* each register read once */
    std::printf("q8b_regdump PASS\n");
    return 0;
}
