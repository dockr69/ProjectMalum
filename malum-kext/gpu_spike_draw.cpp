// SPDX-License-Identifier: MIT
/* Step 12: the first draw on the A690. vs_rect (vertex id -> corner (id * 32, id * 32) in window coordinates)
 * and fs_green (constant (0, 1, 0, 1)), compiled by air2ir3 from malum-air2v3d/tests/air, draw one RECTLIST
 * over a 32x32 linear RGBA8 UNORM target in sysmem through an IB from gpu_a690_draw. The IB cleans the color
 * CCU with a timestamp; after the ring's fence every pixel must read 0xff00ff00, exact in UNORM. */

#include "gpu_a690_draw.hpp"
#include "gpu_green_fs.inc"
#include "gpu_rect_vs.inc"
#include "gpu_spike_state.hpp"

namespace ravyn::gpu_spike {

namespace {

constexpr uint32_t kSeqno = 4, kFlushValue = 0x0d4a0690u;

void store_words(const Alloc &a, const uint32_t *w, size_t n) {
    for (size_t i = 0; i < n; ++i) reinterpret_cast<volatile uint32_t *>(a.cpu)[i] = w[i];
}

uint32_t load(const Alloc &a, uint32_t i) { return reinterpret_cast<volatile uint32_t *>(a.cpu)[i]; }

} // namespace

int step_draw(State &s) noexcept {
    const Env &e = s.e;
    const a690draw::Shader &vs = gpu_rect_vs::kShader, &fs = gpu_green_fs::kShader;
    constexpr uint32_t kPixels = kDrawSize * kDrawSize, kPitch = kDrawSize * 4;
    static_assert(kPixels * 4 == 0x1000, "the target is one page");
    const char *fail = "[Q8B-GPU] step 12 failed: no buffer for the draw (stage %u, err %d)\n";
    Alloc vcode{}, fcode{}, ib{}, rt{}, flush{};
    if (!map_new(s, 0x1000, draw_iova(kDrawVs), gpu_smmu::kPermReadOnly, vcode, fail) ||
        !map_new(s, 0x1000, draw_iova(kDrawFs), gpu_smmu::kPermReadOnly, fcode, fail) ||
        !map_new(s, 0x1000, draw_iova(kDrawIb), gpu_smmu::kPermReadOnly, ib, fail) ||
        !map_new(s, 0x1000, draw_iova(kDrawRt), gpu_smmu::kPermRw, rt, fail) ||
        !map_new(s, 0x1000, draw_iova(kDrawFlush), gpu_smmu::kPermRw, flush, fail))
        return kNoMem;
    store_words(vcode, vs.code, vs.code_dwords);
    store_words(fcode, fs.code, fs.code_dwords);
    for (uint32_t i = 0; i < kPixels; ++i) reinterpret_cast<volatile uint32_t *>(rt.cpu)[i] = kCpuInit;
    reinterpret_cast<volatile uint32_t *>(flush.cpu)[0] = 0;

    const a690draw::Draw d{draw_iova(kDrawVs), draw_iova(kDrawFs), {draw_iova(kDrawRt), kDrawSize, kDrawSize, kPitch},
                           draw_iova(kDrawFlush), kFlushValue};
    const size_t n = a690draw::emit_draw(s.ib, kIbScratch, vs, fs, d);
    if (n == 0) {
        e.log("[Q8B-GPU] step %u failed: draw IB rejected or too long\n", 12, 0);
        return kInval;
    }
    store_words(ib, s.ib, n);
    e.barrier(e.ctx);

    const gpu_ring::Ib run{draw_iova(kDrawIb), uint32_t(n)};
    if (gpu_ring::emit_submit(s.ring, &run, 1, kSeqno, kMemptrsIova, nullptr) != gpu_ring::kOk) {
        e.log("[Q8B-GPU] step %u failed: submission does not fit the ring\n", 12, 0);
        return kIo;
    }
    if (!cp_kick(s) || !wait_fence(s, kSeqno)) {
        e.log("[Q8B-GPU] step %u failed: draw not finished within 1 s (fence 0x%08x)\n", 12, s.memptrs[0]);
        cp_report(s, 12);
        return kTimeout;
    }
    uint32_t green = 0, untouched = 0, first_bad = kPixels;
    for (uint32_t i = 0; i < kPixels; ++i) {
        const uint32_t p = load(rt, i);
        if (p == kDrawPixel) ++green;
        else if (p == kCpuInit) ++untouched;
        if (p != kDrawPixel && first_bad == kPixels) first_bad = i;
    }
    if (load(flush, 0) != kFlushValue)
        e.log("[Q8B-GPU] step %u: CCU flush timestamp 0x%08x (not written)\n", 12, load(flush, 0));
    if (green != kPixels) {
        e.log("[Q8B-GPU] step %u failed: %u pixels green", 12, green);
        e.log(", %u untouched (of 1024)", untouched, 0);
        e.log("; first other pixel %u = 0x%08x\n", first_bad, load(rt, first_bad));
        return kIo;
    }
    e.log("[Q8B-GPU] step %u A690 drew a RECTLIST through VS and FS (%u-dword IB): 1024 pixels green\n", 12,
          uint32_t(n));
    return kOk;
}

} // namespace ravyn::gpu_spike
