#include "gpu_spike.hpp"

#include "gpu_gmu.hpp"
#include "gpu_gpucc.hpp"
#include "gpu_spike_state.hpp"

namespace malum::gpu_spike {

namespace {

constexpr size_t kMaxGmuBlocks = 64;
constexpr uint32_t kGxGdscr = 0x100c, kGxClampIo = 0x1508, kPwrOn = 1u << 31;

/* gpu_gpucc reaches the two clock controllers through its own Mmio; route it through the spike's windows. */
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

/* Step 1 (G11): what UEFI left; the same words the EL2 stub prints after ExitBootServices. Read-only. */
int step_g11(State &s) noexcept {
    const Env &e = s.e;
    const uint32_t cx = e.rd(e.ctx, Win::Gpucc, gpucc::kCxGdscr);
    const uint32_t cx_status = e.rd(e.ctx, Win::Gpucc, gpucc::kCxGdscStatus);
    const uint32_t gx = e.rd(e.ctx, Win::Gpucc, kGxGdscr);
    e.log((cx_status & kPwrOn) ? "[Q8B-GPU] step 1 G11 CX GDSCR=0x%08x status=0x%08x (on)\n"
                               : "[Q8B-GPU] step 1 G11 CX GDSCR=0x%08x status=0x%08x (off)\n",
          cx, cx_status);
    e.log((gx & kPwrOn) ? "[Q8B-GPU] step 1 G11 GX GDSCR=0x%08x (on)\n"
                        : "[Q8B-GPU] step 1 G11 GX GDSCR=0x%08x (off)\n",
          gx, 0);
    return kOk;
}

/* Step 2: spec sequence step 1 (Linux: pm_runtime on the cx domain, clk_set_rate, clk_bulk_prepare_enable). */
int step_power(State &s) noexcept {
    const Env &e = s.e;
    ClockCtx cc{&e};
    const gpucc::Mmio m{&cc, cc_rd, cc_wr, cc_delay};
    if (gpucc::cx_gdsc_on(m) != gpucc::kOk) {
        e.log("[Q8B-GPU] step 2 failed: CX GDSC no PWR_ON within 10 ms (status 0x%08x)\n",
              e.rd(e.ctx, Win::Gpucc, gpucc::kCxGdscStatus), 0);
        return kTimeout;
    }
    if (s.gx_collapsed) { /* a6xx_gmu_resume's gxpd get, after CX: clamp released, then the collapse vote */
        e.wr(e.ctx, Win::Gpucc, kGxClampIo, e.rd(e.ctx, Win::Gpucc, kGxClampIo) & ~1u);
        e.wr(e.ctx, Win::Gpucc, kGxGdscr, e.rd(e.ctx, Win::Gpucc, kGxGdscr) & ~1u);
        s.gx_collapsed = false;
    }
    /* Roots first (the GMU core 200 MHz as upstream; the hub at 200 MHz, the one rate gpu_gpucc programs) */
    constexpr uint32_t kRateBranches[] = {gpucc::GPUCC_CX_GMU, gpucc::GPUCC_HUB_CX_INT};
    for (uint32_t id : kRateBranches) {
        const gpucc::Clock *c = gpucc::find(gpucc::Block::Gpucc, id);
        const int rc = c ? gpucc::set_rate(m, *c, gpucc::kRate200M) : gpucc::kInval;
        if (rc != gpucc::kOk) {
            e.log("[Q8B-GPU] step 2 failed: gpucc clock 0x%x rate (err %d)\n", id, uint32_t(rc));
            return rc == gpucc::kTimeout ? kTimeout : kInval;
        }
    }
    struct Branch {
        gpucc::Block b;
        uint32_t id;
    };
    constexpr Branch kBranches[] = {
        {gpucc::Block::Gcc, gpucc::GCC_GPU_MEMNOC_GFX},   {gpucc::Block::Gcc, gpucc::GCC_GPU_SNOC_DVM_GFX},
        {gpucc::Block::Gcc, gpucc::GCC_DDRSS_GPU_AXI},    {gpucc::Block::Gpucc, gpucc::GPUCC_AHB},
        {gpucc::Block::Gpucc, gpucc::GPUCC_CX_GMU},       {gpucc::Block::Gpucc, gpucc::GPUCC_HUB_AON},
        {gpucc::Block::Gpucc, gpucc::GPUCC_HUB_CX_INT},   {gpucc::Block::Gpucc, gpucc::GPUCC_HLOS1_VOTE_SMMU},
    };
    for (const Branch &br : kBranches) {
        const gpucc::Clock *c = gpucc::find(br.b, br.id);
        const int rc = c ? gpucc::enable(m, *c) : gpucc::kInval;
        if (rc != gpucc::kOk) {
            e.log(br.b == gpucc::Block::Gcc ? "[Q8B-GPU] step 2 failed: gcc branch 0x%x stays off (err %d)\n"
                                            : "[Q8B-GPU] step 2 failed: gpucc branch 0x%x stays off (err %d)\n",
                  br.id, uint32_t(rc));
            return rc == gpucc::kTimeout ? kTimeout : kInval;
        }
    }
    return kOk;
}

using Step = int (*)(State &);
constexpr Step kSteps[] = {nullptr,  step_g11,   step_power,  step_smmu,     step_gmu,
                           step_sqe, step_cp,    step_trust,  step_submit,   step_readback,
                           step_compute, step_saxpy, step_draw};
State g_state; /* ~6 KiB of tables: static, not on the kernel stack; the handoff's ctx */

int handoff_recover(void *ctx, uint32_t fence) noexcept {
    State &s = *static_cast<State *>(ctx);
    const Env &e = s.e;
    s.smmu_down = true;
    force_off(s);
    reset_for_replay(s);
    e.log("[Q8B-GPU] recovery: steps 2-%u again on the same memory (%u allocations)\n", 9, s.replay);
    for (uint32_t step = 2; step <= 9; ++step) {
        const int rc = kSteps[step](s);
        if (rc != kOk) {
            if (step >= 4) smmu_report(s, step);
            e.log("[Q8B-GPU] recovery failed at step %u (err %d): the GPU stays stopped, reboot to use it\n", step,
                  uint32_t(rc));
            return rc;
        }
    }
    s.memptrs[0] = fence; /* the GPU is idle (step 9 read its fence back): the queue continues from here */
    e.barrier(e.ctx);
    s.smmu_down = false;
    e.log("[Q8B-GPU] recovery: GPU running again, fence %u\n", fence, 0);
    return kOk;
}

} // namespace

bool parse_fw_place(const uint8_t raw[32], FwPlace &out) noexcept {
    uint64_t v[4];
    for (int i = 0; i < 4; ++i) {
        v[i] = 0;
        for (int k = 7; k >= 0; --k) v[i] = v[i] << 8 | raw[i * 8 + k];
    }
    for (int i = 0; i < 4; i += 2)
        if (v[i + 1] == 0 || v[i + 1] > kMaxFirmware || v[i] + v[i + 1] < v[i]) return false;
    out = FwPlace{v[0], v[1], v[2], v[3]};
    return true;
}

int check_firmware(const Firmware &fw, void (*log)(const char *, uint32_t, uint32_t)) noexcept {
    if (!fw.sqe || fw.sqe_len < 8 || fw.sqe_len % 4 || fw.sqe_len > kMaxFirmware) {
        log("[Q8B-GPU] step 0 failed: SQE image of %u bytes (needs whole dwords, at least 8)\n",
            uint32_t(fw.sqe_len), 0);
        return kInval;
    }
    gmu::Block blocks[kMaxGmuBlocks];
    size_t n = 0;
    const int rc = fw.gmu && fw.gmu_len <= kMaxFirmware
                       ? gmu::parse_image(fw.gmu, fw.gmu_len, blocks, kMaxGmuBlocks, &n)
                       : gmu::kInval;
    size_t loadable = 0;
    for (size_t i = 0; rc == gmu::kOk && i < n; ++i)
        if (blocks[i].dest != gmu::Dest::Descriptor) ++loadable;
    if (rc != gmu::kOk || loadable == 0) {
        log("[Q8B-GPU] step 0 failed: GMU image of %u bytes does not parse (err %d)\n", uint32_t(fw.gmu_len),
            uint32_t(rc != gmu::kOk ? rc : gmu::kInval));
        return kInval;
    }
    return kOk;
}

Outcome run(const Env &e, const Firmware &fw, const Request &req, Handoff *out) noexcept {
    if (req.last_step == 0) return Outcome{0, kOk};
    if (req.last_step > kLastStep) {
        e.log("[Q8B-GPU] malum_gpu_spike=%u: steps are 1..%u, nothing run\n", req.last_step, kLastStep);
        return Outcome{0, kInval};
    }
    e.log("[Q8B-GPU] spike up to step %u (cooled=%u)\n", req.last_step, req.cooled ? 1u : 0u);
    if (check_firmware(fw, e.log) != kOk) return Outcome{0, kInval};
    uint32_t last = req.last_step;
    if (!req.cooled && last > 1) {
        e.log("[Q8B-GPU] step 0: no cooling confirmed (boot-arg malum_gpu_cooled=1), stopping after step %u\n",
              1, 0);
        last = 1;
    }
    e.log("[Q8B-GPU] step 0 ok: SQE %u bytes, GMU %u bytes\n", uint32_t(fw.sqe_len), uint32_t(fw.gmu_len));

    State &state = g_state;
    reset(state, e, fw);
    constexpr uint32_t kBuilt = sizeof(kSteps) / sizeof(kSteps[0]) - 1;
    uint32_t reached = 0;
    for (uint32_t s = 1; s <= last; ++s) {
        if (s > kBuilt) {
            e.log("[Q8B-GPU] step %u not built yet (built: 1..%u)\n", s, kBuilt);
            return Outcome{reached, kNotBuilt};
        }
        const int rc = kSteps[s](state);
        if (rc != kOk) {
            if (s >= 4) smmu_report(state, s);
            return Outcome{reached, rc};
        }
        e.log("[Q8B-GPU] step %u ok\n", s, 0);
        reached = s;
        /* only a run that stops at 9: steps 10-12 leave unprivileged compute/draw buffers in the kernel half,
         * which a client's IB could reach (only the SQE stays unprivileged-readable, read-only firmware) */
        if (s == 9 && req.last_step == 9 && out)
            *out = Handoff{&state.ring, state.memptrs, kMemptrsIova, kMemptrsIova + gpu_ring::kMemptrsSmmuInfo,
                           state.gpu_user.phys, &state, handoff_flush, handoff_set_ttbr0, handoff_kick,
                           handoff_recover, handoff_report, handoff_clock};
    }
    if (req.irq_probe && reached >= 9) {
        if (out)
            e.log("[Q8B-GPU] irq probe skipped: the GPU goes to the accelerator (its fences are the service's)\n", 0, 0);
        else
            (void)probe_irq_line(state);
    }
    return Outcome{reached, last < req.last_step ? kSkipped : kOk};
}

} // namespace malum::gpu_spike
