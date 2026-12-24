/* Steps 6-9: hw_init and CP start, the zap-less trust fallback, a sentinel submission, its read-back.
 * Order as upstream a6xx_hw_init: SQE base, ring, CP_SQE_CNTL, a6xx_cp_init (ME_INIT), then the zap shader or,
 * without one (-ENODEV), RBBM_SECVID_TRUST_CNTL = 0. */

#include "gpu_a690_init.hpp"
#include "gpu_gmu_boot.hpp"
#include "gpu_spike_state.hpp"

namespace malum::gpu_spike {

namespace {

/* a6xx.xml (Mesa 8deb2050a62), A6XX-A7XX words */
constexpr uint32_t CP_RB_BASE = 0x0800, CP_RB_CNTL = 0x0802, CP_RB_RPTR_ADDR = 0x0804, CP_RB_RPTR = 0x0806,
                   CP_RB_WPTR = 0x0807, CP_SQE_CNTL = 0x0808, CP_HW_FAULT = 0x0821, CP_INTERRUPT_STATUS = 0x0823,
                   CP_SQE_INSTR_BASE = 0x0830, RBBM_INT_0_STATUS = 0x0201, RBBM_STATUS = 0x0210,
                   RBBM_STATUS3 = 0x0213, CP_PROTECT_STATUS = 0x0824, CP_STATUS_1 = 0x0825, CP_IB1_BASE = 0x0928,
                   CP_IB1_REM_SIZE = 0x092a, CP_IB2_BASE = 0x092b, CP_IB2_REM_SIZE = 0x092d;

void wr64(const Env &e, uint32_t word, uint64_t v) {
    e.wr(e.ctx, Win::Gpu, word * 4, uint32_t(v));
    e.wr(e.ctx, Win::Gpu, (word + 1) * 4, uint32_t(v >> 32));
}
uint32_t rd(const Env &e, uint32_t word) { return e.rd(e.ctx, Win::Gpu, word * 4); }

} // namespace

/* What the CP says about itself when a wait runs out (GX is on: these reads are safe). */
void cp_report(const State &s, uint32_t step) noexcept {
    const Env &e = s.e;
    e.log("[Q8B-GPU] step %u CP_RB_RPTR=0x%08x\n", step, rd(e, CP_RB_RPTR));
    e.log("[Q8B-GPU] step %u RBBM_STATUS=0x%08x\n", step, rd(e, RBBM_STATUS));
    e.log("[Q8B-GPU] step %u CP_HW_FAULT=0x%08x\n", step, rd(e, CP_HW_FAULT));
    e.log("[Q8B-GPU] step %u CP_INTERRUPT_STATUS=0x%08x\n", step, rd(e, CP_INTERRUPT_STATUS));
    e.log("[Q8B-GPU] step %u RBBM_INT_0_STATUS=0x%08x\n", step, rd(e, RBBM_INT_0_STATUS));
}

void handoff_report(void *ctx) noexcept {
    const State &s = *static_cast<State *>(ctx);
    const Env &e = s.e;
    constexpr uint32_t kGxGdscr = 0x100c, kPwrOn = 1u << 31;
    e.log("[Q8B-GPU] hang: fence %u done, ring wptr %u\n", s.memptrs[0], s.ring.wptr());
    e.log("[Q8B-GPU] hang: ring rptr %u (memory)\n", s.memptrs[gpu_ring::kMemptrsRptr / 4], 0);
    if (s.smmu_down) return;
    const uint32_t gx = e.rd(e.ctx, Win::Gpucc, kGxGdscr);
    if (!(gx & kPwrOn)) {
        e.log("[Q8B-GPU] hang: GX is off (GDSCR=0x%08x), no GPU registers read\n", gx, 0);
    } else {
        struct Reg {
            uint32_t word;
            const char *text;
        };
        static constexpr Reg kRegs[] = {
            {CP_RB_RPTR, "[Q8B-GPU] hang: CP_RB_RPTR=0x%08x\n"},
            {CP_RB_WPTR, "[Q8B-GPU] hang: CP_RB_WPTR=0x%08x\n"},
            {RBBM_STATUS, "[Q8B-GPU] hang: RBBM_STATUS=0x%08x\n"},
            {RBBM_STATUS3, "[Q8B-GPU] hang: RBBM_STATUS3=0x%08x\n"},
            {RBBM_INT_0_STATUS, "[Q8B-GPU] hang: RBBM_INT_0_STATUS=0x%08x\n"},
            {CP_INTERRUPT_STATUS, "[Q8B-GPU] hang: CP_INTERRUPT_STATUS=0x%08x\n"},
            {CP_HW_FAULT, "[Q8B-GPU] hang: CP_HW_FAULT=0x%08x\n"},
            {CP_PROTECT_STATUS, "[Q8B-GPU] hang: CP_PROTECT_STATUS=0x%08x\n"},
            {CP_STATUS_1, "[Q8B-GPU] hang: CP_STATUS_1=0x%08x\n"},
            {CP_IB1_BASE + 1, "[Q8B-GPU] hang: CP_IB1_BASE=0x%08x"},
            {CP_IB1_BASE, "_%08x"},
            {CP_IB1_REM_SIZE, " rem 0x%x\n"},
            {CP_IB2_BASE + 1, "[Q8B-GPU] hang: CP_IB2_BASE=0x%08x"},
            {CP_IB2_BASE, "_%08x"},
            {CP_IB2_REM_SIZE, " rem 0x%x\n"},
        };
        for (const Reg &r : kRegs) e.log(r.text, rd(e, r.word), 0);
    }
    smmu_report(s, 0);
}

/* The write pointer to the CP, then a bounded wait until its read pointer (memptrs) catches up. */
bool cp_kick(State &s) noexcept {
    const Env &e = s.e;
    e.barrier(e.ctx);
    e.wr(e.ctx, Win::Gpu, CP_RB_WPTR * 4, s.ring.wptr());
    const gmu::Budget b = gmu::kGpuIdleBudget;
    for (uint32_t t = 0;; t += b.poll_us) {
        if (s.ring.idle()) return true;
        if (t >= b.total_us) return false;
        e.delay_us(e.ctx, b.poll_us);
    }
}

void handoff_kick(void *ctx, uint32_t wptr) noexcept {
    const Env &e = static_cast<State *>(ctx)->e;
    e.barrier(e.ctx);
    e.wr(e.ctx, Win::Gpu, CP_RB_WPTR * 4, wptr);
}

bool map_new(State &s, uint32_t size, uint64_t iova, uint32_t perm, Alloc &a, const char *what) noexcept {
    if (!alloc(s, size, a)) {
        s.e.log(what, 0, uint32_t(kNoMem));
        return false;
    }
    const int rc = gpu_smmu::map(s.smmu, s.gpu_kernel, kBankGpu, true, iova, a.phys, a.size, perm);
    if (rc != gpu_smmu::kOk) {
        s.e.log(what, 1, uint32_t(rc));
        return false;
    }
    return true;
}

int step_cp(State &s) noexcept {
    const Env &e = s.e;
    a690::RegWrite w[a690::kHwInitWrites];
    const size_t n = a690::hw_init_sequence(w, a690::kHwInitWrites);
    if (n != a690::kHwInitWrites) return kInval;
    for (size_t i = 0; i < n; ++i)
        e.wr(e.ctx, w[i].win == a690::Win::Gmu ? Win::Gmu : Win::Gpu, a690::byte_offset(w[i]), w[i].value);

    Alloc ring{}, memptrs{};
    if (!map_new(s, gpu_ring::kRingBytes, kRingIova, gpu_smmu::kPermPriv | gpu_smmu::kPermReadOnly, ring,
                    "[Q8B-GPU] step 6 failed: ring buffer (stage %u, err %d)\n") ||
        !map_new(s, 0x1000, kMemptrsIova, gpu_smmu::kPermPriv, memptrs,
                    "[Q8B-GPU] step 6 failed: memptrs page (stage %u, err %d)\n"))
        return kNoMem;
    s.memptrs = reinterpret_cast<volatile uint32_t *>(memptrs.cpu);
    s.ring = gpu_ring::Ring(reinterpret_cast<uint32_t *>(ring.cpu), s.memptrs + gpu_ring::kMemptrsRptr / 4);
    s.ring.reset();
    e.barrier(e.ctx);

    wr64(e, CP_SQE_INSTR_BASE, s.sqe_iova);
    wr64(e, CP_RB_BASE, kRingIova);
    e.wr(e.ctx, Win::Gpu, CP_RB_CNTL * 4, gpu_ring::kRbCntl32k);
    wr64(e, CP_RB_RPTR_ADDR, kMemptrsIova + gpu_ring::kMemptrsRptr);
    e.wr(e.ctx, Win::Gpu, CP_SQE_CNTL * 4, 1);

    if (gpu_ring::emit_me_init(s.ring) != gpu_ring::kOk) return kInval;
    if (!cp_kick(s)) {
        e.log("[Q8B-GPU] step 6 failed: CP did not consume ME_INIT within 1 s (wptr %u, rptr %u)\n", s.ring.wptr(),
              s.memptrs[gpu_ring::kMemptrsRptr / 4]);
        cp_report(s, 6);
        return kTimeout;
    }
    e.log("[Q8B-GPU] step 6 CP running: ME_INIT consumed (rptr %u), RBBM_STATUS=0x%08x\n", s.ring.wptr(),
          rd(e, RBBM_STATUS));
    return kOk;
}

int step_trust(State &s) noexcept {
    /* No zap shader on the EL2 path (slbounce's overlay deletes the node; upstream then falls back the same way) */
    s.e.wr(s.e.ctx, Win::Gpu, a690::kRbbmSecvidTrustCntl * 4, 0);
    s.e.log("[Q8B-GPU] step 7 RBBM_SECVID_TRUST_CNTL=0: no zap shader, this bypasses the secure-firmware gate\n",
            0, 0);
    return kOk;
}

int step_submit(State &s) noexcept {
    const Env &e = s.e;
    Alloc bo{};
    if (!map_new(s, 0x1000, kSentinelIova, gpu_smmu::kPermPriv, bo,
                    "[Q8B-GPU] step 8 failed: sentinel buffer (stage %u, err %d)\n"))
        return kNoMem;
    s.sentinel = reinterpret_cast<volatile uint32_t *>(bo.cpu);
    s.sentinel[0] = kCpuInit;
    s.memptrs[0] = 0; /* fence */
    if (s.ring.reserve(4) != gpu_ring::kOk) return kIo;
    s.ring.emit(gpu_ring::pkt7(gpu_ring::CP_MEM_WRITE, 3));
    s.ring.emit(uint32_t(kSentinelIova));
    s.ring.emit(uint32_t(kSentinelIova >> 32));
    s.ring.emit(kSentinel);
    const int rc = gpu_ring::emit_submit(s.ring, nullptr, 0, 1, kMemptrsIova, nullptr);
    if (rc != gpu_ring::kOk) {
        e.log("[Q8B-GPU] step 8 failed: submission does not fit the ring (err %d)\n", uint32_t(rc), 0);
        return kIo;
    }
    if (!cp_kick(s)) {
        e.log("[Q8B-GPU] step 8 failed: CP did not consume the submission within 1 s (wptr %u, rptr %u)\n",
              s.ring.wptr(), s.memptrs[gpu_ring::kMemptrsRptr / 4]);
        cp_report(s, 8);
        return kTimeout;
    }
    e.log("[Q8B-GPU] step 8 submission consumed (wptr %u)\n", s.ring.wptr(), 0);
    return kOk;
}

bool wait_fence(State &s, uint32_t seqno) noexcept {
    const gmu::Budget b = gmu::kGpuIdleBudget;
    for (uint32_t t = 0; !gpu_ring::fence_passed(s.memptrs[0], seqno); t += b.poll_us) {
        if (t >= b.total_us) return false;
        s.e.delay_us(s.e.ctx, b.poll_us);
    }
    return true;
}

int step_readback(State &s) noexcept {
    const Env &e = s.e;
    if (!wait_fence(s, 1)) {
        e.log("[Q8B-GPU] step 9 failed: fence 1 not written within 1 s (memptrs 0x%08x, sentinel 0x%08x)\n",
              s.memptrs[0], s.sentinel[0]);
        cp_report(s, 9);
        return kTimeout;
    }
    const uint32_t v = s.sentinel[0];
    if (v != kSentinel) {
        e.log("[Q8B-GPU] step 9 failed: fence passed but the buffer holds 0x%08x, not 0x%08x\n", v, kSentinel);
        return kIo;
    }
    e.log("[Q8B-GPU] step 9 GPU wrote 0x%08x over the CPU's 0x%08x: A690 executed PM4\n", v, kCpuInit);
    return kOk;
}

} // namespace malum::gpu_spike
