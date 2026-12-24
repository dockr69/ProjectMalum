#include "gpu_a690_spike.hpp"

#include "gpu_a690_accel.hpp"
#include "gpu_spike.hpp"
#include "gpu_spike_state.hpp"
#include "kheap.hpp"
#include "malum_platform.hpp"
#include "q8b_ddr_vote.hpp"
#include "q8b_devtree.hpp"
#include "vma2_kpi.hpp"

namespace malum::gpu_a690_spike {

namespace {

using gpu_spike::Win;

/* Register windows from the board DT (docs/superpowers/plans/2026-12-17-q8b-display-gpu.md): gcc@100000,
 * gpucc@3d90000, gpu kgsl_3d0_reg_memory, gmu@3d6a000 with its rscc and gmu_pdc, the adreno SMMU. ml_io_map only
 * builds the mapping: no bus access before a step reads. */
struct Window {
    Win win;
    uint64_t phys;
    uint32_t size;
};
constexpr Window kWindows[] = {
    {Win::Gcc, 0x00100000, 0x1f0000},  {Win::Gpucc, 0x03d90000, 0x9000}, {Win::Gpu, 0x03d00000, 0x40000},
    {Win::Gmu, 0x03d6a000, 0x34000},   {Win::Rscc, 0x03de0000, 0x10000}, {Win::Pdc, 0x0b290000, 0x10000},
    {Win::Smmu, 0x03da0000, 0x20000},  {Win::Gicd, 0x17a00000, 0x10000}, /* GIC distributor: irq probe, read-only */
};
constexpr uint32_t kWins = 8;

struct Ctx {
    MmioRegion region[kWins];
    uint32_t size[kWins];
};
Ctx g_ctx;

uint32_t rd(void *ctx, Win w, uint32_t off) {
    Ctx &c = *static_cast<Ctx *>(ctx);
    const uint32_t i = uint32_t(w);
    if (i >= kWins || !c.region[i].valid() || off > c.size[i] - 4 || (off & 3)) {
        klog("[Q8B-GPU] read outside the mapped windows (window %u offset 0x%x)\n", i, off);
        return 0xffffffffu;
    }
    return c.region[i].rd32(off);
}

void wr(void *ctx, Win w, uint32_t off, uint32_t v) {
    Ctx &c = *static_cast<Ctx *>(ctx);
    const uint32_t i = uint32_t(w);
    if (i >= kWins || !c.region[i].valid() || off > c.size[i] - 4 || (off & 3)) {
        klog("[Q8B-GPU] write outside the mapped windows dropped (window %u offset 0x%x)\n", i, off);
        return;
    }
    c.region[i].wr32(off, v);
}

void delay(void *, uint32_t us) { kpi_IODelay(us); }

/* Never released: the spike leaves its memory to the GPU it started (no teardown yet, plan step 9). */
platform::UncachedDmaRegion *g_dma = nullptr; /* kMaxAllocs regions on the heap: kheap.hpp */
uint32_t g_ndma;

bool dma_alloc(void *, uint32_t size, uint64_t *phys, uint8_t **cpu) {
    if (g_ndma >= gpu_spike::kMaxAllocs) return false;
    platform::UncachedDmaRegion &r = g_dma[g_ndma];
    if (!r.alloc(size)) return false;
    ++g_ndma;
    *phys = r.phys;
    *cpu = r.as<uint8_t>();
    return true;
}

void barrier(void *) { platform::dsb_sy(); }

void log(const char *fmt, uint32_t a, uint32_t b) { klog(fmt, a, b); }

/* The DDR vote's two windows, mapped only when boot argument malum_gpu_ddr asks (q8b_ddr_vote.hpp). */
MmioRegion g_cmd_db, g_rsc;

void ddr_vote_if_requested() noexcept {
    int level = 0;
    if (!kpi_PE_parse_boot_argn("malum_gpu_ddr", &level, sizeof(level)) || level < 1 || level > 2) return;
    if (!g_cmd_db.map(q8b_ddr::kDbPhys, q8b_ddr::kDbSize) || !g_rsc.map(q8b_ddr::kRscPhys, q8b_ddr::kRscSize)) {
        klog("[Q8B-DDR] mapping failed: nothing done\n");
        return;
    }
    const q8b_ddr::Env env{nullptr,
                           [](void *, uint32_t off) { return g_cmd_db.rd32(off); },
                           [](void *, uint32_t off) { return g_rsc.rd32(off); },
                           [](void *, uint32_t off, uint32_t v) { g_rsc.wr32(off, v); },
                           delay, log};
    const int rc = q8b_ddr::run(env, level);
    klog("[Q8B-DDR] level %d ended with %d\n", level, rc);
}

} // namespace

bool run_if_requested() noexcept {
    int steps = 0, cooled = 0, accel = 0, irq_probe = 0;
    if (!kpi_PE_parse_boot_argn("malum_gpu_spike", &steps, sizeof(steps)) || steps <= 0) return false;
    (void)kpi_PE_parse_boot_argn("malum_gpu_cooled", &cooled, sizeof(cooled));
    (void)kpi_PE_parse_boot_argn("malum_gpu_accel", &accel, sizeof(accel));
    (void)kpi_PE_parse_boot_argn("malum_gpu_irqprobe", &irq_probe, sizeof(irq_probe));

    uint8_t raw[32];
    gpu_spike::FwPlace place{};
    if (!q8b_devtree::read_property("/chosen/malum-gpu-fw", "reg", raw, sizeof(raw)) ||
        !gpu_spike::parse_fw_place(raw, place)) {
        klog("[Q8B-GPU] no usable /chosen/malum-gpu-fw (bundle built without --gpu-fw?): nothing run\n");
        return true;
    }
    /* The bundle put both images below topOfKernelData, in XNU's static mapping of physical memory. */
    const gpu_spike::Firmware fw{reinterpret_cast<const uint8_t *>(kpi_ml_static_ptovirt(place.sqe_pa)),
                                 size_t(place.sqe_size),
                                 reinterpret_cast<const uint8_t *>(kpi_ml_static_ptovirt(place.gmu_pa)),
                                 size_t(place.gmu_size)};
    if (!fw.sqe || !fw.gmu) {
        klog("[Q8B-GPU] firmware pages not in the static mapping (SQE 0x%llx, GMU 0x%llx): nothing run\n",
             static_cast<unsigned long long>(place.sqe_pa), static_cast<unsigned long long>(place.gmu_pa));
        return true;
    }
    if (!g_dma && !(g_dma = kheap::array<platform::UncachedDmaRegion>(gpu_spike::kMaxAllocs))) {
        klog("[Q8B-GPU] no heap for the DMA table: nothing run\n");
        return true;
    }
    for (const Window &w : kWindows) {
        const uint32_t i = uint32_t(w.win);
        if (!g_ctx.region[i].map(w.phys, w.size)) {
            klog("[Q8B-GPU] mapping window %u at 0x%llx failed: nothing run\n", i,
                 static_cast<unsigned long long>(w.phys));
            return true;
        }
        g_ctx.size[i] = w.size;
    }
    const gpu_spike::Env env{&g_ctx, rd, wr, delay, log, dma_alloc, barrier};
    gpu_spike::Handoff h{};
    const gpu_spike::Outcome o =
        gpu_spike::run(env, fw, gpu_spike::Request{uint32_t(steps), cooled == 1, irq_probe == 1},
                       accel == 1 ? &h : nullptr);
    klog("[Q8B-GPU] spike ended after step %u (err %d)\n", o.reached, o.err);
    if (accel == 1 && !h.ring) klog("[Q8B-GPU] malum_gpu_accel=1 needs malum_gpu_spike=9 reaching step 9\n");
    if (h.ring) (void)gpu_a690_accel::start(h);
    ddr_vote_if_requested();
    return true;
}

} // namespace malum::gpu_a690_spike
