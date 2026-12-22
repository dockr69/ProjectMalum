/* A690 hw_init as data; see gpu_a690_init.hpp for provenance (PDDRMmsm, MPL-2.0 OR BSD-2-Clause OR MIT). */

#include "gpu_a690_init.hpp"

namespace malum::a690 {

const uint32_t kProtect[35] = {
    0x13fc0000, 0x00040501, 0x0bd0050b, 0x8000050e, 0x80000510, 0x80000534, 0x82080800, 0x802008a0,
    0x809008ab, 0x02b808de, 0x81340900, 0x89c8098d, 0x80040e00, 0x80300e03, 0x830c3c00, 0x7ffc3cc4,
    0x873c8630, 0x80008e00, 0x801c8e08, 0x807c8e50, 0x89fc8e80, 0x876c9624, 0x80449e60, 0x861c9e78,
    0x873ca630, 0x8000ae02, 0x84bcae50, 0x8000b604, 0x8018b608, 0x8004be02, 0x857cbe20, 0x97fcd000,
    0xaffcf000, 0x7ffcfc00, 0x80011c00, /* PDDRMmsm sProtectExtra: slots 32, 33 and the last */
};

namespace {

/* 64-bit addressing everywhere (PDDRMmsm "spec 4.7"). */
constexpr uint16_t kAddrModeCntl[] = {0x0842, 0x0c01, 0x8601, 0x8e05, 0x9e01, 0xbe05,
                                      0xa601, 0x9601, 0x0e00, 0xae01, 0xb601, 0xf810};

struct Hwcg {
    uint16_t reg;
    uint32_t v;
};
constexpr Hwcg kHwcg[] = {
    {0x00b0, 0x02222222}, {0x00b4, 0x02222220}, {0x00b8, 0x00000080}, {0x00bc, 0x0000f3cf}, {0x00c0, 0x22222222},
    {0x00c4, 0x22222222}, {0x00c8, 0x22222222}, {0x00cc, 0x00022222}, {0x00d0, 0x11111111}, {0x00d4, 0x11111111},
    {0x00d8, 0x11111111}, {0x00dc, 0x00011111}, {0x00e0, 0x77777777}, {0x00e4, 0x77777777}, {0x00e8, 0x77777777},
    {0x00ec, 0x00077777}, {0x00f0, 0x22222222}, {0x00f4, 0x01002222}, {0x00f8, 0x00002220}, {0x0100, 0x00040f00},
    {0x0104, 0x25222022}, {0x0105, 0x00005555}, {0x0106, 0x00000011}, {0x0107, 0x00445044}, {0x0108, 0x04222222},
    {0x0111, 0x00002222}, {0x0114, 0x00222222}, {0x0117, 0x00000002}, {0x011b, 0x00002222}, {0x0109, 0x00004000},
    {0x0112, 0x00002222}, {0x0115, 0x00000200}, {0x011c, 0},          {0x010a, 0},          {0x0113, 0},
    {0x0116, 0x04104004}, {0x011d, 0},          {0x0120, 0x00000222}, {0x0121, 0x00000111}, {0x0122, 0},
    {0x010b, 0x22222222}, {0x0110, 0x00000004}, {0x010f, 0x00000002},
};

constexpr uint32_t kBicubic[5] = {0x00000000, 0x3fe05ff4, 0x3fa0ebee, 0x3f5193ed, 0x3f0243f0};

/* Register words (PDDRMmsm pd_msm_a6xx.c; A6XX names per the a6xx register database). */
enum : uint32_t {
    RBBM_GBIF_CLIENT_QOS_CNTL = 0x0011, RBBM_GBIF_HALT = 0x0016, RBBM_INTERFACE_HANG_INT_CNTL = 0x001f,
    RBBM_INT_0_MASK = 0x0038, RBBM_SP_HYST_CNT = 0x0042, RBBM_RAC_THRESHOLD_CNT = 0x0044, RBBM_CLOCK_CNTL = 0x00ae,
    RBBM_CLOCK_CNTL_GMU_GX = 0x0118, RBBM_CLOCK_DELAY_GMU_GX = 0x0119, RBBM_CLOCK_HYST_GMU_GX = 0x011a,
    RBBM_PERFCTR_CNTL = 0x0500, RBBM_PERFCTR_GPU_BUSY_MASKED = 0x050b, RBBM_ISDB_CNT = 0x0533,
    RBBM_NC_MODE_CNTL = 0x0534, CP_CHICKEN_DBG = 0x0841, CP_APRIV_CNTL = 0x0844, CP_AHB_CNTL = 0x098d,
    CP_ROQ_THRESHOLDS_1 = 0x08c1, CP_ROQ_THRESHOLDS_2 = 0x08c2, CP_MEM_POOL_SIZE = 0x08c3, CP_PERFCTR_CP_SEL = 0x08d0,
    CP_0x0b34 = 0x0b34, UCHE_MODE_CNTL = 0x0e01, UCHE_WRITE_RANGE_MAX = 0x0e05, UCHE_WRITE_THRU_BASE = 0x0e07,
    UCHE_TRAP_BASE = 0x0e09, UCHE_CACHE_WAYS = 0x0e17, UCHE_FILTER_CNTL = 0x0e18, UCHE_CLIENT_PF = 0x0e19,
    UCHE_CMDQ_CONFIG = 0x0e3c, GBIF_HALT = 0x3c45, RB_NC_MODE_CNTL = 0x8e08, PC_DBG_ECO_CNTL = 0x9e00,
    SP_NC_MODE_CNTL = 0xae02, TPL1_NC_MODE_CNTL = 0xb604, TPL1_BICUBIC_WEIGHTS_TABLE = 0xb608,
    RBBM_SECVID_TSB_TRUSTED_BASE = 0xf800, RBBM_SECVID_TSB_TRUSTED_SIZE = 0xf802, RBBM_SECVID_TSB_CNTL = 0xf803,
    GMU_GX_SPTPRAC_CLOCK_CONTROL = 0x1a880, GMU_CX_POWER_COUNTER_ENABLE = 0x1f840,
    GMU_CX_POWER_COUNTER_SELECT_0 = 0x1f841, GMU_AO_CGC_MODE_CNTL = 0x23b09, GMU_AO_CGC_DELAY_CNTL = 0x23b0a,
    GMU_AO_CGC_HYST_CNTL = 0x23b0b, GMU_AO_GPU_CX_BUSY_MASK = 0x23b0e,
};

class Seq {
public:
    Seq(RegWrite *out, size_t cap) noexcept : out_(out), cap_(cap) {}
    void gpu(uint32_t w, uint32_t v) noexcept { put(Win::Gpu, w, v); }
    void gpu64(uint32_t w, uint64_t v) noexcept {
        put(Win::Gpu, w, static_cast<uint32_t>(v));
        put(Win::Gpu, w + 1, static_cast<uint32_t>(v >> 32));
    }
    void gmu(uint32_t w, uint32_t v) noexcept { put(Win::Gmu, w, v); }
    size_t done() const noexcept { return n_ <= cap_ ? n_ : 0; }

private:
    void put(Win win, uint32_t w, uint32_t v) noexcept {
        if (n_ < cap_) out_[n_] = RegWrite{win, w, v};
        ++n_;
    }
    RegWrite *out_;
    size_t cap_, n_ = 0;
};

} // namespace

size_t hw_init_sequence(RegWrite *out, size_t cap) noexcept {
    Seq s(out, cap);
    s.gpu(GBIF_HALT, 0);
    s.gpu(RBBM_GBIF_HALT, 0);
    s.gpu(RBBM_SECVID_TSB_CNTL, 0);
    s.gpu64(RBBM_SECVID_TSB_TRUSTED_BASE, 0);
    s.gpu(RBBM_SECVID_TSB_TRUSTED_SIZE, 0);
    for (uint16_t r : kAddrModeCntl) s.gpu(r, 1);
    s.gmu(GMU_AO_CGC_MODE_CNTL, 0x00020200);
    s.gmu(GMU_AO_CGC_DELAY_CNTL, 0x00010111);
    s.gmu(GMU_AO_CGC_HYST_CNTL, 0x00005555);
    s.gmu(GMU_GX_SPTPRAC_CLOCK_CONTROL, 0);
    for (const Hwcg &h : kHwcg) s.gpu(h.reg, h.v);
    s.gpu(RBBM_CLOCK_CNTL, 0x8aa8aa82);
    s.gpu(RBBM_ISDB_CNT, 0x00000182);
    s.gpu(RBBM_RAC_THRESHOLD_CNT, 0);
    s.gpu(RBBM_SP_HYST_CNT, 0);
    s.gpu(RBBM_CLOCK_CNTL_GMU_GX, 0x00000222);
    s.gpu(RBBM_CLOCK_DELAY_GMU_GX, 0x00000111);
    s.gpu(RBBM_CLOCK_HYST_GMU_GX, 0x00000555);
    s.gmu(GMU_GX_SPTPRAC_CLOCK_CONTROL, 1);
    s.gpu(RBBM_CLOCK_CNTL, 0x8aa8aa82);
    s.gpu(RBBM_GBIF_CLIENT_QOS_CNTL, 3);
    s.gpu(RBBM_PERFCTR_GPU_BUSY_MASKED, 0xffffffff);
    /* Linux's values (a6xx_hw_init, non-a7xx: uche_trap_base 0x1fffffffff000, range max + 0xfc0; 6.8 wrote the
     * same constants): the top of the kernel half. PDDRMmsm's 0x0000fffffffff000 put the trap at the top of the
     * user half, below every kernel-half (bit 48) address. */
    s.gpu64(UCHE_WRITE_RANGE_MAX, 0x0001ffffffffffc0ull);
    s.gpu64(UCHE_TRAP_BASE, 0x0001fffffffff000ull);
    s.gpu64(UCHE_WRITE_THRU_BASE, 0x0001fffffffff000ull);
    s.gpu(UCHE_FILTER_CNTL, 0x00000804);
    s.gpu(UCHE_CACHE_WAYS, 0x00000004);
    s.gpu(CP_ROQ_THRESHOLDS_2, 0x02000140);
    s.gpu(CP_ROQ_THRESHOLDS_1, 0x8040362c);
    s.gpu(CP_0x0b34, 0x00000020); /* unnamed for A6XX (CP_LPAC_PROG_FIFO_SIZE on A7XX) */
    s.gpu(CP_MEM_POOL_SIZE, 0x00000080);
    s.gpu(PC_DBG_ECO_CNTL, 0x00800200);
    s.gpu(CP_AHB_CNTL, 0x00000001);
    s.gpu(RBBM_PERFCTR_CNTL, 0x00000001);
    s.gpu(CP_PERFCTR_CP_SEL, 0);
    s.gpu(RB_NC_MODE_CNTL, 0x00000816);
    s.gpu(TPL1_NC_MODE_CNTL, 0x00000006);
    s.gpu(SP_NC_MODE_CNTL, 0x00000026);
    s.gpu(UCHE_MODE_CNTL, 0x00600000);
    s.gpu(RBBM_NC_MODE_CNTL, 0x00000001);
    s.gpu(RBBM_INTERFACE_HANG_INT_CNTL, 0x404fffff);
    s.gpu(UCHE_CLIENT_PF, 0x00000081);
    for (uint32_t i = 0; i < 5; ++i) s.gpu(TPL1_BICUBIC_WEIGHTS_TABLE + i, kBicubic[i]);
    s.gmu(GMU_AO_GPU_CX_BUSY_MASK, 0xff000000);
    s.gmu(GMU_CX_POWER_COUNTER_SELECT_0, 0x00000020);
    s.gmu(GMU_CX_POWER_COUNTER_ENABLE, 1);
    s.gpu(kCpProtectCntl, 0x0000000b); /* protection on, fault on violation, last span to the end */
    for (size_t i = 0; i < sizeof(kProtect) / sizeof(kProtect[0]); ++i) s.gpu(protect_slot(i), kProtect[i]);
    s.gpu(CP_CHICKEN_DBG, 0x00028801);
    s.gpu(RBBM_GBIF_CLIENT_QOS_CNTL, 0);
    s.gpu(UCHE_CMDQ_CONFIG, 0x00000090);
    s.gpu(CP_APRIV_CNTL, 0x0000006e);
    s.gpu(RBBM_INT_0_MASK, 0); /* polled: no interrupt KPI yet */
    return s.done();
}

} // namespace malum::a690
