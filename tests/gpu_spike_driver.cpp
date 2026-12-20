// Host scenarios for malum-kext/gpu_spike.cpp: the gated A690 spike against a fake register file.
#include "gpu_spike.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace ravyn::gpu_spike;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

struct Fake {
    std::map<std::pair<int, uint32_t>, uint32_t> regs;
    std::vector<std::string> logs;
    uint32_t reads = 0, writes = 0, gpu_accesses = 0, delay = 0;
    bool cx_powers = true; /* the CX GDSC reports PWR_ON once COLLAPSE is clear */
} g;

uint32_t &reg(Win w, uint32_t off) { return g.regs[{int(w), off}]; }

uint32_t rd(void *, Win w, uint32_t off) {
    ++g.reads;
    if (w != Win::Gcc && w != Win::Gpucc) ++g.gpu_accesses;
    return reg(w, off);
}

void wr(void *, Win w, uint32_t off, uint32_t v) {
    ++g.writes;
    if (w != Win::Gcc && w != Win::Gpucc) ++g.gpu_accesses;
    uint32_t &r = reg(w, off);
    r = v;
    if (w == Win::Gpucc && (off == 0x1120 || off == 0x117c)) r &= ~1u;     /* RCG update done at once */
    if ((v & 1u) && off != 0x106c && off != 0x1120 && off != 0x117c) r &= ~0x80000000u; /* branch running */
    if (w == Win::Gpucc && off == 0x106c && !(v & 1u) && g.cx_powers) reg(Win::Gpucc, 0x1540) |= 0x80000000u;
}

void delay(void *, uint32_t us) { g.delay += us; }

void log(const char *fmt, uint32_t a, uint32_t b) {
    char buf[200];
    std::snprintf(buf, sizeof buf, fmt, a, b);
    g.logs.emplace_back(buf);
}

Env env() {
    g = Fake{};
    /* after UEFI: CX collapsed, every branch off, roots at the crystal */
    reg(Win::Gpucc, 0x106c) = 0x1;
    reg(Win::Gpucc, 0x100c) = 0x1;
    for (uint32_t off : {0x1078u, 0x1098u, 0x1178u, 0x1204u, 0x5000u}) reg(Win::Gpucc, off) = 0x80000000u;
    for (uint32_t off : {0x71010u, 0x71020u, 0x7115cu}) reg(Win::Gcc, off) = 0x80000000u;
    return Env{nullptr, rd, wr, delay, log};
}

std::vector<uint8_t> g_sqe(8, 0x11), g_gmu;

Firmware fw() {
    g_gmu.assign(16, 0);
    g_gmu[4] = 4; /* block {va 0 (ITCM), size 4} */
    g_gmu.insert(g_gmu.end(), {0xaa, 0xbb, 0xcc, 0xdd});
    return Firmware{g_sqe.data(), g_sqe.size(), g_gmu.data(), g_gmu.size()};
}

bool logged(const char *needle) {
    for (const auto &l : g.logs)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

bool no_request_touches_nothing() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{0, true});
    CHECK(o.reached == 0 && o.err == kOk);
    CHECK(g.reads == 0 && g.writes == 0 && g.logs.empty()); /* QEMU: no [Q8B-GPU] line without the boot-arg */
    return true;
}

bool step_out_of_range() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{kLastStep + 1, true});
    CHECK(o.err == kInval && g.reads == 0 && g.writes == 0);
    CHECK(logged("[Q8B-GPU]"));
    return true;
}

bool bad_firmware_stops_before_hardware() {
    const Env e = env();
    Firmware f = fw();
    f.sqe_len = 6; /* not whole dwords */
    Outcome o = run(e, f, Request{2, true});
    CHECK(o.reached == 0 && o.err == kInval && g.reads == 0 && g.writes == 0);
    CHECK(logged("step 0") && logged("SQE"));
    f = fw();
    g_gmu[4] = 0x40; /* block runs past the image */
    o = run(e, f, Request{2, true});
    CHECK(o.err == kInval && g.reads == 0 && logged("GMU"));
    f = fw();
    f.gmu = nullptr;
    f.gmu_len = 0;
    o = run(e, f, Request{1, true});
    CHECK(o.err == kInval && g.reads == 0); /* no /chosen/malum-gpu-fw: nothing runs */
    return true;
}

bool g11_reports_three_words() {
    const Env e = env();
    reg(Win::Gpucc, 0x1540) = 0x80000000u;
    const Outcome o = run(e, fw(), Request{1, true});
    CHECK(o.reached == 1 && o.err == kOk);
    CHECK(g.writes == 0 && g.reads == 3 && g.gpu_accesses == 0); /* read-only, gpucc only */
    CHECK(logged("CX GDSCR=0x00000001 status=0x80000000 (on)"));
    CHECK(logged("GX GDSCR=0x00000001 (off)"));
    return true;
}

bool uncooled_stops_after_step1() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{9, false});
    CHECK(o.reached == 1 && o.err == kSkipped);
    CHECK(g.writes == 0);
    CHECK(logged("malum_gpu_cooled=1"));
    return true;
}

bool step2_powers_cx_and_clocks() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{2, true});
    CHECK(o.reached == 2 && o.err == kOk);
    CHECK(g.gpu_accesses == 0); /* nothing beyond the clock controllers yet */
    CHECK((reg(Win::Gpucc, 0x106c) & 1u) == 0 && (reg(Win::Gpucc, 0x1540) & 0x80000000u));
    CHECK(reg(Win::Gpucc, 0x1124) == 0x602 && reg(Win::Gpucc, 0x1180) == 0x505); /* GMU and hub roots 200 MHz */
    for (uint32_t off : {0x1078u, 0x1098u, 0x1178u, 0x1204u, 0x5000u})
        CHECK((reg(Win::Gpucc, off) & 0x80000001u) == 1u);
    for (uint32_t off : {0x71010u, 0x71020u, 0x7115cu}) CHECK((reg(Win::Gcc, off) & 0x80000001u) == 1u);
    CHECK(logged("step 2 ok"));
    return true;
}

bool step2_timeout_is_named() {
    const Env e = env();
    g.cx_powers = false;
    const Outcome o = run(e, fw(), Request{2, true});
    CHECK(o.reached == 1 && o.err == kTimeout);
    CHECK(logged("CX GDSC") && g.delay > 0 && g.delay <= 10000);
    CHECK(reg(Win::Gpucc, 0x1098) == 0x80000000u); /* no clock touched after the failure */
    return true;
}

bool later_steps_are_explicit() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{3, true});
    CHECK(o.reached == 2 && o.err == kNotBuilt);
    CHECK(logged("step 3 not built"));
    return true;
}

bool fw_place_parses() {
    uint8_t raw[32] = {};
    auto put = [&](int i, uint64_t v) {
        for (int k = 0; k < 8; ++k) raw[i * 8 + k] = uint8_t(v >> (8 * k));
    };
    put(0, 0x880f04000ull);
    put(1, 0x2000);
    put(2, 0x880f08000ull);
    put(3, 0x8000);
    FwPlace p{};
    CHECK(parse_fw_place(raw, p) && p.sqe_pa == 0x880f04000ull && p.sqe_size == 0x2000 &&
          p.gmu_pa == 0x880f08000ull && p.gmu_size == 0x8000);
    put(1, 0);
    CHECK(!parse_fw_place(raw, p)); /* empty SQE */
    put(1, 0x2000);
    put(2, ~0ull - 0x10);
    CHECK(!parse_fw_place(raw, p)); /* wraps */
    put(2, 0x880f08000ull);
    put(3, kMaxFirmware + 1);
    CHECK(!parse_fw_place(raw, p)); /* implausibly large */
    return true;
}

struct Scenario {
    const char *name;
    bool (*fn)();
};
const Scenario kScenarios[] = {
    {"no_request_touches_nothing", no_request_touches_nothing},
    {"step_out_of_range", step_out_of_range},
    {"bad_firmware_stops_before_hardware", bad_firmware_stops_before_hardware},
    {"g11_reports_three_words", g11_reports_three_words},
    {"uncooled_stops_after_step1", uncooled_stops_after_step1},
    {"step2_powers_cx_and_clocks", step2_powers_cx_and_clocks},
    {"step2_timeout_is_named", step2_timeout_is_named},
    {"later_steps_are_explicit", later_steps_are_explicit},
    {"fw_place_parses", fw_place_parses},
};

} // namespace

int main() {
    int fails = 0;
    for (const Scenario &s : kScenarios) {
        const bool ok = s.fn();
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", s.name);
        if (!ok) {
            ++fails;
            for (const auto &l : g.logs) std::printf("  log: %s", l.c_str());
        }
    }
    return fails ? 1 : 0;
}
