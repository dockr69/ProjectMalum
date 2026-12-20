#include "gpu_a690_spike.hpp"

#include "gpu_spike.hpp"
#include "q8b_devtree.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::gpu_a690_spike {

namespace {

using gpu_spike::Win;

/* Register windows, from the SC8280XP DT (gcc clock-controller@100000, gpucc clock-controller@3d90000). Only
 * the windows the built steps use are mapped; the others come with their steps, checked against the board's
 * firmware DTB first (G11). ml_io_map only builds the mapping: no bus access before a step reads. */
struct Window {
    Win win;
    uint64_t phys;
    uint32_t size;
};
constexpr Window kWindows[] = {
    {Win::Gcc, 0x00100000, 0x1f0000},
    {Win::Gpucc, 0x03d90000, 0x9000},
};
constexpr uint32_t kWins = 7;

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

void log(const char *fmt, uint32_t a, uint32_t b) { klog(fmt, a, b); }

} // namespace

bool run_if_requested() noexcept {
    int steps = 0, cooled = 0;
    if (!kpi_PE_parse_boot_argn("malum_gpu_spike", &steps, sizeof(steps)) || steps <= 0) return false;
    (void)kpi_PE_parse_boot_argn("malum_gpu_cooled", &cooled, sizeof(cooled));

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
    for (const Window &w : kWindows) {
        const uint32_t i = uint32_t(w.win);
        if (!g_ctx.region[i].map(w.phys, w.size)) {
            klog("[Q8B-GPU] mapping window %u at 0x%llx failed: nothing run\n", i,
                 static_cast<unsigned long long>(w.phys));
            return true;
        }
        g_ctx.size[i] = w.size;
    }
    const gpu_spike::Env env{&g_ctx, rd, wr, delay, log};
    const gpu_spike::Outcome o =
        gpu_spike::run(env, fw, gpu_spike::Request{uint32_t(steps), cooled == 1});
    klog("[Q8B-GPU] spike ended after step %u (err %d)\n", o.reached, o.err);
    return true;
}

} // namespace ravyn::gpu_a690_spike
