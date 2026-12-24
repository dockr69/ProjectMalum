// Host checks for malum-kext/gpu_gmu_boot.{hpp,cpp}: the GMU boot data, pinned against the PDDRMmsm source.
#include "gpu_gmu.hpp"
#include "gpu_gmu_boot.hpp"
#include <cstdio>

using namespace malum::gmu;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

static uint32_t g_h = 2166136261u;
static void mix(uint32_t x) {
    for (int b = 0; b < 4; ++b) g_h = (g_h ^ ((x >> (8 * b)) & 0xffu)) * 16777619u;
}
static void mix(const Write &w) {
    mix(static_cast<uint32_t>(w.win));
    mix(w.off);
    mix(w.value);
}
static void mix(const Msg &m) {
    mix(m.id);
    mix(m.n);
    for (uint32_t i = 0; i < m.n; ++i) mix(m.payload[i]);
}
static constexpr uint32_t gmu_off(uint32_t word) { return (word - 0x1a800) * 4; }

int main() {
    /* Order the CM3 needs: result cleared before the boot config, reset pulsed last. */
    CHECK(kBoot[5].off == kFwInitResultOff && kBoot[5].value == 0);
    CHECK(kBoot[6].off == gmu_off(0x1f801) && kBoot[6].value == 2);
    CHECK(kBoot[22].off == gmu_off(0x1f800) && kBoot[22].value == 1);
    CHECK(kBoot[24].off == gmu_off(0x1f800) && kBoot[24].value == 0);
    /* The HFI table the boot points the GMU at is the one gpu_gmu builds. */
    CHECK(kBoot[7].off == gmu_off(0x1f985) && kBoot[7].value == kHfiTable);
    /* SFR address = A690 chip id; GBIF QSB as upstream's a640_gbif (audit 1.1). */
    CHECK(kBoot[11].value == 0x06090000u);
    for (int i = 13; i < 17; ++i) CHECK(kBoot[i].win == Win::Gpu && kBoot[i].value == 0x00071620u);
    /* Every GMU write lands in the GMU window below the AO block's end. */
    for (const Write &w : kBoot)
        if (w.win == Win::Gmu) CHECK(w.off < gmu_off(0x24000));
    /* RSCC sequencer words (audit 1.5) and the PDC enable last. */
    CHECK(kRscc[12].off == 0x600 && kRscc[12].value == 0xeaaae5a0u && kRscc[16].value == 0x0020edadu);
    CHECK(kRscc[18].win == Win::Pdc && kRscc[18].off == 0x4500 && kRscc[18].value == 0x80000001u);
    /* Messages: perf table (9 GX levels, 3 GMU levels), bandwidth, core start, feature control, then the vote. */
    CHECK(kInit[0].id == 4 && kInit[0].payload[0] == 9 && kInit[0].payload[1] == 3 && kInit[0].n == 58);
    CHECK(kInit[0].payload[2 + 8 * 3 + 2] == 690000 && kInit[0].payload[55] == 500000);
    CHECK(kInit[1].id == 3 && kInit[1].n == 159 && kInit[1].payload[25] == 0x000500acu);
    CHECK(kInit[3].id == 10 && kInit[3].n == 0);
    CHECK(kVote.id == 30 && kVote.n == 3 && kVote.payload[1] == 8);
    CHECK(kVoteIdle.id == 30 && kVoteIdle.n == 3 && kVoteIdle.payload[0] == 1 && kVoteIdle.payload[1] == 1);
    for (const Msg &m : kInit) CHECK(m.n + 1 <= 0xff); /* fits an HFI header's size field */
    CHECK(kOobGpuRequest == 0x40000000u && kOobGpuGranted == 0x80000000u);

    for (const Write &w : kRscc) mix(w);
    for (const Write &w : kBoot) mix(w);
    for (const Write &w : kAfterInit) mix(w);
    for (const Write &w : kScache) mix(w);
    for (const Msg &m : kInit) mix(m);
    mix(kVote);
    std::printf("fnv 0x%08x\n", g_h);
    CHECK(g_h == 0x003b0e25u); /* recomputed from PDDRMmsm pd_msm_a6xx_gmu.c @ 6c726b7 */
    std::puts("gpu_gmu_boot PASS");
    return 0;
}
