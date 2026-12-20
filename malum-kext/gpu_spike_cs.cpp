// SPDX-License-Identifier: MIT
/* Step 10: a real ir3 compute shader on the A690. cs_iota (malum-air2v3d/tests/air/cs_iota.ll, compiled by
 * air2ir3) writes out[i] = i * 3 + 7 for 64 invocations into a buffer the CPU filled with 0xdeadbeef; the
 * dispatch IB comes from gpu_a690_cs, the kernel ring runs it with fence 2. */

#include "gpu_a690_cs.hpp"
#include "gpu_iota_cs.inc"
#include "gpu_spike_state.hpp"

namespace ravyn::gpu_spike {

namespace {

constexpr uint32_t kInvocations = 64; /* 4 groups of 16 */
constexpr uint32_t kSeqno = 2;

void store_words(const Alloc &a, const uint32_t *w, size_t n) {
    for (size_t i = 0; i < n; ++i) reinterpret_cast<volatile uint32_t *>(a.cpu)[i] = w[i];
}

} // namespace

int step_compute(State &s) noexcept {
    const Env &e = s.e;
    const a690cs::Program &prog = gpu_iota::kProgram;
    Alloc code{}, desc{}, ib{}, out{};
    if (!map_new(s, 0x1000, kCsCodeIova, gpu_smmu::kPermReadOnly, code,
                 "[Q8B-GPU] step 10 failed: shader buffer (stage %u, err %d)\n") ||
        !map_new(s, 0x1000, kCsDescIova, gpu_smmu::kPermReadOnly, desc,
                 "[Q8B-GPU] step 10 failed: descriptor buffer (stage %u, err %d)\n") ||
        !map_new(s, 0x1000, kCsIbIova, gpu_smmu::kPermReadOnly, ib,
                 "[Q8B-GPU] step 10 failed: IB buffer (stage %u, err %d)\n") ||
        !map_new(s, 0x1000, kCsOutIova, gpu_smmu::kPermRw, out,
                 "[Q8B-GPU] step 10 failed: output buffer (stage %u, err %d)\n"))
        return kNoMem;

    store_words(code, prog.code, prog.code_dwords);
    uint32_t d[a690cs::kDescDwords];
    if (a690cs::uav_descriptor(d, kCsOutIova, kInvocations * 4) != a690cs::kOk) return kInval;
    store_words(desc, d, a690cs::kDescDwords);
    volatile uint32_t *o = reinterpret_cast<volatile uint32_t *>(out.cpu);
    for (uint32_t i = 0; i < kInvocations; ++i) o[i] = kCpuInit;

    static uint32_t words[256]; /* the IB is built here, then copied with word stores (device memory) */
    const a690cs::Dispatch dispatch{kCsCodeIova, kCsDescIova, {kInvocations / prog.local_size[0], 1, 1}};
    const size_t n = a690cs::emit_dispatch(words, 256, prog, dispatch);
    if (n == 0) {
        e.log("[Q8B-GPU] step 10 failed: dispatch IB rejected or too long%s\n", 0, 0);
        return kInval;
    }
    store_words(ib, words, n);
    e.barrier(e.ctx);

    const gpu_ring::Ib run{kCsIbIova, uint32_t(n)};
    if (gpu_ring::emit_submit(s.ring, &run, 1, kSeqno, kMemptrsIova, nullptr) != gpu_ring::kOk) {
        e.log("[Q8B-GPU] step 10 failed: submission does not fit the ring%s\n", 0, 0);
        return kIo;
    }
    if (!cp_kick(s) || !wait_fence(s, kSeqno)) {
        e.log("[Q8B-GPU] step 10 failed: dispatch not finished within 1 s (fence 0x%08x, out[0] 0x%08x)\n",
              s.memptrs[0], o[0]);
        cp_report(s, 10);
        return kTimeout;
    }
    for (uint32_t i = 0; i < kInvocations; ++i)
        if (o[i] != i * 3 + 7) {
            e.log("[Q8B-GPU] step 10 failed: out[%u] = 0x%08x after the fence\n", i, o[i]);
            return kIo;
        }
    e.log("[Q8B-GPU] step 10 A690 ran an ir3 compute shader: %u results of i*3+7, %u-dword IB\n", kInvocations,
          uint32_t(n));
    return kOk;
}

} // namespace ravyn::gpu_spike
