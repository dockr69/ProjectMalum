/* A690 GMU boot data; provenance in gpu_gmu_boot.hpp (PDDRMmsm, MPL-2.0 OR BSD-2-Clause OR MIT). */

#include "gpu_gmu_boot.hpp"

namespace malum::gmu {

namespace {

constexpr Write gmu(uint32_t word, uint32_t v) { return Write{Win::Gmu, (word - 0x1a800) * 4, v}; }
constexpr Write gpu(uint32_t word, uint32_t v) { return Write{Win::Gpu, word * 4, v}; }
constexpr Write rscc(uint32_t off, uint32_t v) { return Write{Win::Rscc, off, v}; }

template <size_t N> struct Words {
    uint32_t v[N];
};
/* PDDRMmsm writes these with C designated initializers; the same words, the gaps zero. */
constexpr Words<58> make_perf() {
    Words<58> t{};
    constexpr uint32_t head[29] = {9,          3,          0x00000000, 0xffffffff, 0,          0x00400201,
                                   0xffffffff, 270000,     0x00800202, 0xffffffff, 410000,     0x00c00303,
                                   0xffffffff, 500000,     0x00e00404, 0xffffffff, 547000,     0x01000505,
                                   0xffffffff, 606000,     0x01400606, 0xffffffff, 640000,     0x01800707,
                                   0xffffffff, 655000,     0x01a00808, 0xffffffff, 690000};
    for (size_t i = 0; i < 29; ++i) t.v[i] = head[i];
    constexpr uint32_t gmu_levels[6] = {0x00000000, 0, 0x00400202, 200000, 0x00800203, 500000};
    for (size_t i = 0; i < 6; ++i) t.v[50 + i] = gmu_levels[i];
    return t;
}
constexpr Words<159> make_bw() {
    Words<159> t{};
    constexpr uint32_t head[5] = {1, 1, 3, 1, 1};
    for (size_t i = 0; i < 5; ++i) t.v[i] = head[i];
    t.v[5] = 0x0005003c;
    t.v[11] = 0x40000000;
    t.v[17] = 0x60000001;
    t.v[23] = 0x00050004;
    t.v[24] = 0x00050000;
    t.v[25] = 0x000500ac;
    t.v[31] = t.v[32] = t.v[33] = 0x40000000;
    return t;
}
constexpr Words<58> kPerf = make_perf();
constexpr Words<159> kBw = make_bw();
constexpr uint32_t kCoreFwStart[1] = {0}; /* handle 0 */
constexpr uint32_t kVoteWords[3] = {1, 8, 0};
constexpr uint32_t kVoteIdleWords[3] = {1, 1, 0};

} // namespace

const Write kRscc[kRsccWrites] = {
    rscc(0x010, 0x01000000), rscc(0x02c, 1), rscc(0x038, 0), rscc(0x034, 0), rscc(0x040, 0), rscc(0x03c, 0),
    rscc(0x048, 0x80000000), rscc(0x044, 0), rscc(0x400, 0), rscc(0x020, 0x4520), rscc(0x024, 0x4510),
    rscc(0x028, 0x4514), rscc(0x600, 0xeaaae5a0), rscc(0x604, 0xe1a1ebab), rscc(0x608, 0xa2e0a581),
    rscc(0x60c, 0xecac82e2), rscc(0x610, 0x0020edad),
    Write{Win::Pdc, 0x4520, 0}, Write{Win::Pdc, 0x4500, 0x80000001},
};

const Write kBoot[kBootWrites] = {
    gmu(0x23b04, 0xffffffff), /* AO_HOST_INTERRUPT_CLR */
    gmu(0x23b06, 0xffffffd6), /* AO_HOST_INTERRUPT_MASK */
    gmu(0x1f8f1, 1),          /* CX_FALNEXT_INTF */
    gmu(0x1f8f0, 1),          /* CX_FAL_INTF */
    gmu(0x1f9cc, 1),          /* GENERAL_7 */
    gmu(0x1f81c, 0),          /* CM3_FW_INIT_RESULT */
    gmu(0x1f801, 2),          /* CM3_BOOT_CONFIG */
    gmu(0x1f985, 0x60008000), /* HFI_QTBL_ADDR */
    gmu(0x1f984, 1),          /* HFI_QTBL_INFO */
    gmu(0x23b11, 0x802800a0), /* AHB_FENCE_RANGE_0 */
    gmu(0x1f82d, 0x00004052), /* CM3_CFG */
    gmu(0x1f982, 0x06090000), /* HFI_SFR_ADDR (chip id) */
    gmu(0x1f900, 0x60004003), /* PWR_COL_CP_MSG */
    gpu(0x3c03, 0x00071620),  gpu(0x3c04, 0x00071620), gpu(0x3c05, 0x00071620), gpu(0x3c06, 0x00071620), /* GBIF_QSB */
    gmu(0x1f40f, 1),          /* SYS_BUS_CONFIG */
    gmu(0x1f400, 1),          /* ICACHE_CONFIG */
    gmu(0x1f401, 1),          /* DCACHE_CONFIG */
    gmu(0x1f8c0, 0x09c40400), /* PWR_COL_INTER_FRAME_CTRL */
    gmu(0x1f8e8, 0x00000f11), /* RPMH_CTRL */
    gmu(0x1f800, 1),          /* CM3_SYSRESET */
    gmu(0x1f901, 0),          /* PWR_COL_CP_RESP */
    gmu(0x1f800, 0),          /* CM3_SYSRESET released */
};

const Msg kInit[kInitMsgs] = {
    {4, kPerf.v, 58}, {3, kBw.v, 159}, {14, kCoreFwStart, 1}, {10, nullptr, 0},
};
const Write kAfterInit[2] = {gmu(0x1f991, 0xffffffff) /* GMU2HOST_INTR_CLR */,
                             gmu(0x1f993, 0xff7fffff) /* GMU2HOST_INTR_MASK: CM3 fault only */};
const Msg kVote = {30, kVoteWords, 3};
const Msg kVoteIdle = {30, kVoteIdleWords, 3};
const Write kScache[2] = {gpu(0x3c01, 0x00003100), gpu(0x3c02, 0x00c6318c)};

} // namespace malum::gmu
