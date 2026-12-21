/* The recovery's stop: what Linux does to an A690 between a declared hang and the GMU's cold boot.
 *
 * Order and values from Linux master (Dec 2026), drivers/gpu/drm/msm/adreno: a6xx_recover (SQE halt with GX on,
 * then the CX power domain collapsed: dev_pm_genpd_synced_poweroff, 1 s for "cx gdsc didn't collapse"),
 * a6xx_gmu_stop -> a6xx_gmu_force_off (keepalive off, HFI stop, GMU interrupts masked, a6xx_gmu_rpmh_off, AHB
 * fence cleared and opened, CM3_SYSRESET, a6xx_bus_clear_pending_transactions(gx_off = true),
 * a6xx_gpu_sw_reset(true), a6xx_rpmh_stop), then clk_bulk_disable_unprepare. Register offsets from Mesa's
 * a6xx_gmu.xml / a6xx.xml (pin 8deb2050). The A690 has no GMU wrapper and no RGMU and is not "legacy" (no
 * SPTPRAC), and Linux's GEMNoC workaround is for a7xx/a621/7c3 only: those branches are not taken.
 *
 * Malum's choices: HFI stop is the re-run's hfi_table_init on zeroed memory; GPU-window accesses (SQE halt, bus
 * halt, core reset) only with GX on (a GPU register access with GX off can take the bus down). After research R1
 * (2026-12-21): the core reset line is released after its 100 us, and GX is collapsed and clamped before CX, as
 * Linux's gxpd put does. Not board-verified: a Q8B
 * user reported the GPU staying dead after a hang on Linux (docs/research/2026-12-19-gpu-hang-recovery-research.md
 * 5.1), so the caller must treat a failing re-run as final. */

#include "gpu_gmu_boot.hpp"
#include "gpu_gpucc.hpp"
#include "gpu_spike_state.hpp"

namespace ravyn::gpu_spike {

namespace {

constexpr uint32_t gmu_off(uint32_t word) { return (word - 0x1a800) * 4; }

/* GPU window (dword offsets) */
constexpr uint32_t CP_SQE_CNTL = 0x0808, RBBM_GBIF_HALT = 0x0016, RBBM_GBIF_HALT_ACK = 0x0017,
                   RBBM_SW_RESET_CMD = 0x0043, GBIF_HALT = 0x3c45, GBIF_HALT_ACK = 0x3c46;
constexpr uint32_t kSqeHalt = 3, kGbifClientHalt = 1u << 0, kGbifArbHalt = 1u << 1;
/* GMU window */
constexpr uint32_t kKeepalive = gmu_off(0x1f8c3), kAoHostIntrMask = gmu_off(0x23b06),
                   kGmu2HostIntrMask = gmu_off(0x1f993), kAhbFenceStatusClr = gmu_off(0x23b14),
                   kAoAhbFenceCtrl = gmu_off(0x23b10), kCm3Sysreset = gmu_off(0x1f800),
                   kRsccControlReq = gmu_off(0x23b07);
/* RSCC window (dword offsets) */
constexpr uint32_t kTcsStatus[] = {0x0346, 0x03ee, 0x0496, 0x053e}, kRscStatus0Drv0 = 0x0004;
constexpr uint32_t kGxGdscr = 0x100c, kGxClampIo = 0x1508, kPwrOn = 1u << 31, kSwCollapse = 1u << 0;
constexpr uint32_t kGdscOffUs = 500; /* gdsc.c TIMEOUT_US */
constexpr uint32_t kCxCollapseUs = 1000000; /* Linux: 1 s for the CX domain to collapse */

/* gpu_gpucc reaches the clock controllers through its own Mmio (as in gpu_spike.cpp's step 2) */
struct ClockCtx {
    const Env *e;
};
uint32_t cc_rd(void *ctx, gpucc::Block b, uint32_t off) {
    const Env &e = *static_cast<ClockCtx *>(ctx)->e;
    return e.rd(e.ctx, b == gpucc::Block::Gcc ? Win::Gcc : Win::Gpucc, off);
}
void cc_wr(void *ctx, gpucc::Block b, uint32_t off, uint32_t v) {
    const Env &e = *static_cast<ClockCtx *>(ctx)->e;
    e.wr(e.ctx, b == gpucc::Block::Gcc ? Win::Gcc : Win::Gpucc, off, v);
}
void cc_delay(void *ctx, uint32_t us) {
    const Env &e = *static_cast<ClockCtx *>(ctx)->e;
    e.delay_us(e.ctx, us);
}

void halt_poll(const Env &e, uint32_t reg, uint32_t ack, uint32_t mask, const char *what) {
    e.wr(e.ctx, Win::Gpu, reg * 4, mask);
    const gmu::Budget b = gmu::kGpuIdleBudget; /* Linux spin_until: ADRENO_IDLE_TIMEOUT, 1 s */
    if (!poll(e, Win::Gpu, ack * 4, mask, mask, b.poll_us, b.total_us))
        e.log(what, e.rd(e.ctx, Win::Gpu, ack * 4), 0);
}

} // namespace

void force_off(State &s) noexcept {
    const Env &e = s.e;
    const bool gx = (e.rd(e.ctx, Win::Gpucc, kGxGdscr) & kPwrOn) != 0;
    e.log("[Q8B-GPU] recovery: stopping the GPU (GX on: %u)\n", gx ? 1u : 0u, 0);
    if (gx) e.wr(e.ctx, Win::Gpu, CP_SQE_CNTL * 4, kSqeHalt);

    /* a6xx_gmu_force_off */
    e.wr(e.ctx, Win::Gmu, kKeepalive, 0);
    e.wr(e.ctx, Win::Gmu, kAoHostIntrMask, ~0u);
    e.wr(e.ctx, Win::Gmu, kGmu2HostIntrMask, ~0u);
    for (uint32_t i = 0; i < 4; ++i) /* no RPMh vote outstanding (the last one with 1 ms, as upstream) */
        if (!poll(e, Win::Rscc, kTcsStatus[i] * 4, 1u, 1u, 100, i == 3 ? 1000 : 10000))
            e.log("[Q8B-GPU] recovery: RSCC TCS%u still busy (0x%08x)\n", i, e.rd(e.ctx, Win::Rscc, kTcsStatus[i] * 4));
    e.wr(e.ctx, Win::Gmu, kAhbFenceStatusClr, 0x7);
    e.wr(e.ctx, Win::Gmu, kAoAhbFenceCtrl, 0);
    e.barrier(e.ctx);
    e.wr(e.ctx, Win::Gmu, kCm3Sysreset, 1);
    if (gx) {
        /* a6xx_bus_clear_pending_transactions(gx_off = true) */
        halt_poll(e, RBBM_GBIF_HALT, RBBM_GBIF_HALT_ACK, 1u, "[Q8B-GPU] recovery: GX GBIF halt not acked (0x%08x)\n");
        halt_poll(e, GBIF_HALT, GBIF_HALT_ACK, kGbifClientHalt, "[Q8B-GPU] recovery: GBIF client halt not acked (0x%08x)\n");
        halt_poll(e, GBIF_HALT, GBIF_HALT_ACK, kGbifArbHalt, "[Q8B-GPU] recovery: GBIF AXI halt not acked (0x%08x)\n");
        e.wr(e.ctx, Win::Gpu, GBIF_HALT * 4, 0);
        /* a6xx_gpu_sw_reset(true): write, read back, the line held for 100 us */
        e.wr(e.ctx, Win::Gpu, RBBM_SW_RESET_CMD * 4, 1);
        (void)e.rd(e.ctx, Win::Gpu, RBBM_SW_RESET_CMD * 4);
        e.delay_us(e.ctx, 101);
        e.wr(e.ctx, Win::Gpu, RBBM_SW_RESET_CMD * 4, 0); /* released (R1.4): the line is not left asserted */
    }
    /* a6xx_rpmh_stop */
    e.wr(e.ctx, Win::Gmu, kRsccControlReq, 1);
    if (!poll(e, Win::Rscc, kRscStatus0Drv0 * 4, 1u << 16, 1u << 16, 100, 10000))
        e.log("[Q8B-GPU] recovery: the GPU RSC did not power off (0x%08x)\n",
              e.rd(e.ctx, Win::Rscc, kRscStatus0Drv0 * 4), 0);
    e.wr(e.ctx, Win::Gmu, kRsccControlReq, 0);

    /* GX before CX (R1.2; gdsc.c: "GX be powered down before the CX"; a6xx_gmu_stop's gxpd put): gx_gdsc is
     * CLAMP_IO, so gdsc_disable collapses it, waits for PWR_ON to drop (500 us), then clamps its outputs. A GX that
     * does not drop is not clamped; the CX collapse below takes it down. step_power undoes this on the re-run. */
    const uint32_t gxr = e.rd(e.ctx, Win::Gpucc, kGxGdscr);
    if (gxr & kPwrOn) {
        e.wr(e.ctx, Win::Gpucc, kGxGdscr, gxr | kSwCollapse);
        s.gx_collapsed = true;
        if (poll(e, Win::Gpucc, kGxGdscr, kPwrOn, 0, 10, kGdscOffUs))
            e.wr(e.ctx, Win::Gpucc, kGxClampIo, e.rd(e.ctx, Win::Gpucc, kGxClampIo) | 1u);
        else
            e.log("[Q8B-GPU] recovery: GX GDSC did not collapse (0x%08x), going on\n",
                  e.rd(e.ctx, Win::Gpucc, kGxGdscr), 0);
    }

    /* the GMU's and the SMMU's clocks off, in the reverse order step 2 enabled them, then the CX collapse */
    ClockCtx cc{&e};
    const gpucc::Mmio m{&cc, cc_rd, cc_wr, cc_delay};
    struct Branch {
        gpucc::Block b;
        uint32_t id;
    };
    constexpr Branch kBranches[] = {
        {gpucc::Block::Gpucc, gpucc::GPUCC_HLOS1_VOTE_SMMU}, {gpucc::Block::Gpucc, gpucc::GPUCC_HUB_CX_INT},
        {gpucc::Block::Gpucc, gpucc::GPUCC_HUB_AON},         {gpucc::Block::Gpucc, gpucc::GPUCC_CX_GMU},
        {gpucc::Block::Gpucc, gpucc::GPUCC_AHB},             {gpucc::Block::Gcc, gpucc::GCC_DDRSS_GPU_AXI},
        {gpucc::Block::Gcc, gpucc::GCC_GPU_SNOC_DVM_GFX},    {gpucc::Block::Gcc, gpucc::GCC_GPU_MEMNOC_GFX},
    };
    for (const Branch &br : kBranches)
        if (const gpucc::Clock *c = gpucc::find(br.b, br.id); !c || gpucc::disable(m, *c) != gpucc::kOk)
            e.log("[Q8B-GPU] recovery: clock 0x%x does not stop (block %u)\n", br.id, uint32_t(br.b));
    if (gpucc::cx_gdsc_off(m, kCxCollapseUs) != gpucc::kOk)
        e.log("[Q8B-GPU] recovery: CX GDSC did not collapse within 1 s (status 0x%08x), going on\n",
              e.rd(e.ctx, Win::Gpucc, gpucc::kCxGdscStatus), 0);
}

} // namespace ravyn::gpu_spike
