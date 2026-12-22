// Host checks for malum-kext/gpu_gpucc.{hpp,cpp} against a register model of GCC/GPUCC.
#include "gpu_gpucc.hpp"
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace malum::gpucc;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

std::map<std::pair<int, uint32_t>, uint32_t> g_regs;
std::vector<std::string> g_writes;
int g_settle;    /* reads until a started operation completes; < 0: never */
int g_countdown; /* of the operation in flight */
uint32_t g_delay;

uint32_t &reg(Block b, uint32_t off) { return g_regs[{int(b), off}]; }
struct BranchReg {
    Block b;
    uint32_t off;
};
constexpr BranchReg kBranchRegs[] = {{Block::Gcc, 0x71010}, {Block::Gcc, 0x71020}, {Block::Gcc, 0x7115c},
                                     {Block::Gpucc, 0x1078}, {Block::Gpucc, 0x1098}, {Block::Gpucc, 0x1178},
                                     {Block::Gpucc, 0x1204}, {Block::Gpucc, 0x5000}};

uint32_t rd(void *, Block b, uint32_t off) {
    uint32_t &v = reg(b, off);
    if (g_countdown > 0 && --g_countdown == 0) {
        /* complete whatever is in flight */
        for (auto &[k, val] : g_regs) {
            if (k.first == int(Block::Gpucc) && (k.second == 0x1120 || k.second == 0x117c)) val &= ~1u;
            if ((val & 1u) && (val & 0x80000000u) && k.second != 0x106c) val &= ~0x80000000u; /* CBCR on */
        }
        if ((reg(Block::Gpucc, 0x106c) & 1u) == 0) reg(Block::Gpucc, 0x1540) |= 0x80000000u;
        else reg(Block::Gpucc, 0x1540) &= ~0x80000000u; /* collapse requested: the domain goes off */
        for (auto [blk, off] : kBranchRegs) /* CBCR with EN clear: the branch stops */
            if (!(reg(blk, off) & 1u)) reg(blk, off) |= 0x80000000u;
    }
    return v;
}
void wr(void *, Block b, uint32_t off, uint32_t v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%c %05x=%x", b == Block::Gcc ? 'g' : 'c', off, v);
    g_writes.push_back(buf);
    reg(b, off) = v;
    if (g_settle >= 0) g_countdown = g_settle + 1;
    else g_countdown = 0;
}
void delay(void *, uint32_t us) { g_delay += us; }

Mmio mmio(int settle) {
    g_regs.clear();
    g_writes.clear();
    g_settle = settle;
    g_countdown = 0;
    g_delay = 0;
    return Mmio{nullptr, rd, wr, delay};
}

bool table() {
    CHECK(find(Block::Gcc, GCC_GPU_MEMNOC_GFX) && find(Block::Gcc, GCC_GPU_MEMNOC_GFX)->reg == 0x71010);
    CHECK(find(Block::Gpucc, GPUCC_CX_GMU)->root == GPUCC_GMU_CLK_SRC);
    CHECK(find(Block::Gpucc, GPUCC_HUB_CX_INT)->root == GPUCC_HUB_CLK_SRC);
    CHECK(find(Block::Gpucc, GPUCC_HUB_CLK_SRC)->rcg && find(Block::Gpucc, GPUCC_HUB_CLK_SRC)->reg == 0x117c);
    CHECK(!find(Block::Gcc, GPUCC_AHB) && !find(Block::Gpucc, 0x77));
    return true;
}

bool branch_enable() {
    const Mmio m = mmio(3);
    const Clock &ahb = *find(Block::Gpucc, GPUCC_AHB);
    reg(Block::Gpucc, 0x1078) = 0x80000000u; /* off */
    CHECK(enable(m, ahb) == kOk && g_writes.size() == 1 && g_writes[0] == "c 01078=80000001");
    CHECK((reg(Block::Gpucc, 0x1078) & 0x80000000u) == 0);
    g_writes.clear();
    CHECK(enable(m, ahb) == kOk && g_writes.empty()); /* already running: untouched */
    CHECK(enable(m, *find(Block::Gpucc, GPUCC_GMU_CLK_SRC)) == kOk && g_writes.empty());
    return true;
}

bool branch_timeout_bounded() {
    const Mmio m = mmio(-1);
    reg(Block::Gcc, 0x71010) = 0x80000000u;
    CHECK(enable(m, *find(Block::Gcc, GCC_GPU_MEMNOC_GFX)) == kTimeout && g_delay == 2000);
    return true;
}

bool rates() {
    const Mmio m = mmio(2);
    const Clock &gmu = *find(Block::Gpucc, GPUCC_CX_GMU), &hub = *find(Block::Gpucc, GPUCC_HUB_CX_INT);
    CHECK(get_rate(m, gmu) == kRateXo); /* CFG 0 at handoff */
    reg(Block::Gcc, 0x52000) = 0x1;
    CHECK(set_rate(m, gmu, kRate200M) == kOk);
    CHECK(g_writes.size() == 5 && g_writes[0] == "g 52000=10001" && g_writes[1] == "c 01120=2" &&
          g_writes[2] == "c 01124=602" && g_writes[3] == "c 01120=13" && g_writes[4] == "c 01120=0");
    CHECK(get_rate(m, gmu) == kRate200M);
    g_writes.clear();
    CHECK(set_rate(m, hub, kRate200M) == kOk && g_writes[0] == "g 52000=18001" && g_writes[2] == "c 01180=505");
    CHECK(get_rate(m, hub) == kRate200M);
    reg(Block::Gpucc, 0x1124) = kHubCfg200M; /* the hub's value on the GMU root: not 200 MHz there */
    CHECK(get_rate(m, gmu) == 0);
    CHECK(set_rate(m, gmu, 300000000) == kInval && set_rate(m, *find(Block::Gpucc, GPUCC_AHB), kRate200M) == kInval);
    CHECK(get_rate(m, *find(Block::Gpucc, GPUCC_AHB)) == 0);
    return true;
}

bool rate_timeout() {
    const Mmio m = mmio(-1);
    CHECK(set_rate(m, *find(Block::Gpucc, GPUCC_CX_GMU), kRate200M) == kTimeout && g_delay == 2000);
    CHECK(g_writes.back() == "c 01120=13"); /* no clearing write after a stuck update */
    return true;
}

bool gdsc() {
    Mmio m = mmio(4);
    reg(Block::Gpucc, kCxGdscr) = 0x00000001u; /* collapsed */
    CHECK(cx_gdsc_on(m) == kOk && g_writes.size() == 1 && g_writes[0] == "c 0106c=0");
    m = mmio(4);
    reg(Block::Gpucc, kCxGdscr) = 0x80000000u; /* on */
    CHECK(cx_gdsc_on(m) == kOk && g_writes.empty());
    m = mmio(-1);
    reg(Block::Gpucc, kCxGdscr) = 0x80000001u; /* PWR_ON but still collapse-requested: switch it */
    CHECK(cx_gdsc_on(m) == kTimeout && g_writes.size() == 1 && g_delay == 10000);
    return true;
}

bool branch_disable() {
    const Clock &gmu = *find(Block::Gpucc, GPUCC_CX_GMU);
    Mmio m = mmio(3);
    reg(Block::Gpucc, 0x1098) = 0x1u; /* running */
    CHECK(disable(m, gmu) == kOk && g_writes.size() == 1 && g_writes[0] == "c 01098=0");
    CHECK(reg(Block::Gpucc, 0x1098) & 0x80000000u);
    m = mmio(3);
    reg(Block::Gpucc, 0x1098) = 0x80000000u; /* already off: nothing written */
    CHECK(disable(m, gmu) == kOk && g_writes.empty());
    CHECK(disable(m, *find(Block::Gpucc, GPUCC_GMU_CLK_SRC)) == kOk && g_writes.empty()); /* roots: nothing */
    m = mmio(-1);
    reg(Block::Gcc, 0x71010) = 0x1u; /* never stops: bounded */
    CHECK(disable(m, *find(Block::Gcc, GCC_GPU_MEMNOC_GFX)) == kTimeout && g_delay == 2000);
    return true;
}

bool gdsc_off() {
    Mmio m = mmio(4);
    reg(Block::Gpucc, kCxGdscr) = 0x80000000u; /* on */
    reg(Block::Gpucc, kCxGdscStatus) = 0x80000000u;
    CHECK(cx_gdsc_off(m, 1000000) == kOk && g_writes.size() == 1 && g_writes[0] == "c 0106c=80000001");
    CHECK(!(reg(Block::Gpucc, kCxGdscStatus) & 0x80000000u));
    m = mmio(4);
    reg(Block::Gpucc, kCxGdscr) = 0x1u; /* collapse requested and the status off: nothing to do */
    CHECK(cx_gdsc_off(m, 1000000) == kOk && g_writes.empty());
    m = mmio(-1);
    reg(Block::Gpucc, kCxGdscr) = 0x80000000u; /* something else keeps it on (a vote): bounded */
    reg(Block::Gpucc, kCxGdscStatus) = 0x80000000u;
    CHECK(cx_gdsc_off(m, 50000) == kTimeout && g_writes.size() == 1 && g_delay == 50000);
    return true;
}

struct Case {
    const char *name;
    bool (*fn)();
};
const Case kCases[] = {
    {"table", table}, {"branch_enable", branch_enable}, {"branch_timeout_bounded", branch_timeout_bounded},
    {"rates", rates}, {"rate_timeout", rate_timeout},   {"gdsc", gdsc},
    {"branch_disable", branch_disable}, {"gdsc_off", gdsc_off},
};

} // namespace

int main() {
    int failed = 0;
    for (const Case &c : kCases) {
        const bool ok = c.fn();
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", c.name);
        failed += !ok;
    }
    return failed;
}
