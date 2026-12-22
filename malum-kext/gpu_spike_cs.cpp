// SPDX-License-Identifier: MIT
/* Steps 10 and 11: real ir3 compute shaders on the A690, compiled by air2ir3 from malum-air2v3d/tests/air.
 *   10 cs_iota:  out[i] = i * 3 + 7 (integer ALU, one UAV store)
 *   11 cs_saxpy: y[i] = alpha * x[i] + y[i] with alpha from a constant buffer (float FMA, two UAVs, a pushed
 *      UBO range) over x[i] = i, y[i] = 1, alpha = 2.5: every result is exact in binary32.
 * Each runs 64 invocations through an IB from gpu_a690_cs; the kernel ring runs it with its own fence. The
 * kernel never touches the FPU: float values are built and checked as bit patterns. */

#include "gpu_a690_cs.hpp"
#include "gpu_iota_cs.inc"
#include "gpu_saxpy_cs.inc"
#include "gpu_spike_state.hpp"

namespace malum::gpu_spike {

namespace {

constexpr uint32_t kInvocations = 64; /* 4 groups of 16 */

void store_words(const Alloc &a, const uint32_t *w, size_t n) {
    for (size_t i = 0; i < n; ++i) reinterpret_cast<volatile uint32_t *>(a.cpu)[i] = w[i];
}

/* binary32 bits of n / 2 for 0 < n < 2^24, integers only */
constexpr uint32_t f32_half(uint32_t n) {
    uint32_t e = 31;
    while (!(n >> e)) --e;
    return (126 + e) << 23 | ((n << (23 - e)) & 0x7fffffu);
}
static_assert(f32_half(2) == 0x3f800000u && f32_half(5) == 0x40200000u && f32_half(317) == 0x431e8000u);

struct Kernel {
    const a690cs::Program *prog;
    uint32_t seqno;
    uint32_t (*init)(uint32_t uav, uint32_t i);   /* the CPU's value before the dispatch */
    uint32_t (*expect)(uint32_t uav, uint32_t i); /* after it; ~0u: not checked */
    uint32_t ubo0[4];                             /* constant buffer block 0 (16 bytes), when the kernel has one */
    const char *what;
};

constexpr Kernel kIota{&gpu_iota::kProgram, 2, [](uint32_t, uint32_t) { return kCpuInit; },
                       [](uint32_t, uint32_t i) { return i * 3 + 7; }, {}, "integer ALU, one UAV"};
constexpr Kernel kSaxpy{&gpu_saxpy::kProgram, 3,
                        [](uint32_t uav, uint32_t i) { return uav == 0 ? (i ? f32_half(2 * i) : 0u) : 0x3f800000u; },
                        [](uint32_t uav, uint32_t i) { return uav == 0 ? ~0u : f32_half(5 * i + 2); },
                        {0x40200000u /* 2.5 */, 0, 0, 0}, "float FMA, two UAVs, a constant buffer"};

int run_kernel(State &s, uint32_t step, const Kernel &k) {
    const Env &e = s.e;
    const a690cs::Program &prog = *k.prog;
    const char *fail = step == 10 ? "[Q8B-GPU] step 10 failed: no buffer for the dispatch (stage %u, err %d)\n"
                                  : "[Q8B-GPU] step 11 failed: no buffer for the dispatch (stage %u, err %d)\n";
    Alloc code{}, desc{}, ib{}, ubo{}, uav[a690cs::kMaxUavs]{};
    if (!map_new(s, 0x1000, cs_iova(step, kCsCode), gpu_smmu::kPermReadOnly, code, fail) ||
        !map_new(s, 0x1000, cs_iova(step, kCsDesc), gpu_smmu::kPermReadOnly, desc, fail) ||
        !map_new(s, 0x1000, cs_iova(step, kCsIb), gpu_smmu::kPermReadOnly, ib, fail))
        return kNoMem;
    if (prog.num_ubo_ranges && !map_new(s, 0x1000, cs_iova(step, kCsUbo), gpu_smmu::kPermReadOnly, ubo, fail))
        return kNoMem;
    for (uint32_t u = 0; u < prog.num_uavs; ++u)
        if (!map_new(s, 0x1000, cs_iova(step, kCsUav0 + u), gpu_smmu::kPermRw, uav[u], fail)) return kNoMem;

    store_words(code, prog.code, prog.code_dwords);
    if (prog.num_ubo_ranges) store_words(ubo, k.ubo0, 4);
    for (uint32_t u = 0; u < prog.num_uavs; ++u) {
        uint32_t d[a690cs::kDescDwords];
        if (a690cs::uav_descriptor(d, cs_iova(step, kCsUav0 + u), kInvocations * 4) != a690cs::kOk) return kInval;
        store_words(desc, d, a690cs::kDescDwords); /* slot u at 64 * u */
        desc.cpu += 64;
        for (uint32_t i = 0; i < kInvocations; ++i)
            reinterpret_cast<volatile uint32_t *>(uav[u].cpu)[i] = k.init(u, i);
    }

    a690cs::Dispatch dispatch{cs_iova(step, kCsCode), cs_iova(step, kCsDesc), {kInvocations / prog.local_size[0], 1, 1},
                              {}};
    dispatch.ubo_iova[0] = cs_iova(step, kCsUbo);
    const size_t n = a690cs::emit_dispatch(s.ib, kIbScratch, prog, dispatch);
    if (n == 0) {
        e.log("[Q8B-GPU] step %u failed: dispatch IB rejected or too long\n", step, 0);
        return kInval;
    }
    store_words(ib, s.ib, n);
    e.barrier(e.ctx);

    const gpu_ring::Ib run{cs_iova(step, kCsIb), uint32_t(n)};
    if (gpu_ring::emit_submit(s.ring, &run, 1, k.seqno, kMemptrsIova, nullptr) != gpu_ring::kOk) {
        e.log("[Q8B-GPU] step %u failed: submission does not fit the ring\n", step, 0);
        return kIo;
    }
    if (!cp_kick(s) || !wait_fence(s, k.seqno)) {
        e.log("[Q8B-GPU] step %u failed: dispatch not finished within 1 s (fence 0x%08x)\n", step, s.memptrs[0]);
        cp_report(s, step);
        return kTimeout;
    }
    for (uint32_t u = 0; u < prog.num_uavs; ++u)
        for (uint32_t i = 0; i < kInvocations; ++i) {
            const uint32_t want = k.expect(u, i), got = reinterpret_cast<volatile uint32_t *>(uav[u].cpu)[i];
            if (want != ~0u && got != want) {
                e.log("[Q8B-GPU] step %u failed: UAV %u", step, u);
                e.log(" [%u] = 0x%08x after the fence", i, got);
                e.log(", expected 0x%08x\n", want, 0);
                return kIo;
            }
        }
    e.log("[Q8B-GPU] step %u A690 ran an ir3 compute shader (%u-dword IB): ", step, uint32_t(n));
    e.log(k.what, 0, 0);
    e.log(", %u results match\n", kInvocations, 0);
    return kOk;
}

} // namespace

int step_compute(State &s) noexcept { return run_kernel(s, 10, kIota); }
int step_saxpy(State &s) noexcept { return run_kernel(s, 11, kSaxpy); }

} // namespace malum::gpu_spike
