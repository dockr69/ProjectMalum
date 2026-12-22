/* A690 CP ringbuffer; provenance and differences in gpu_ring.hpp (PDDRMmsm, MPL-2.0 OR BSD-2-Clause OR MIT). */

#include "gpu_ring.hpp"

namespace malum::gpu_ring {

void Ring::reset() noexcept {
    for (uint32_t i = 0; i < kRingDwords; ++i) buf_[i] = 0;
    wptr_ = 0;
}

uint32_t Ring::space() const noexcept {
    const uint32_t r = *rptr_;
    if (r >= kRingDwords) return 0;
    return (r + kRingDwords - wptr_ - 1) % kRingDwords;
}

int Ring::reserve(uint32_t n) const noexcept {
    if (n >= kRingDwords) return kTooBig;
    if (!rptr_valid()) return kIo;
    return space() >= n ? kOk : kAgain;
}

int emit_me_init(Ring &r) noexcept {
    static constexpr uint32_t kMeInit[8] = {0x0000002f, 0x00000003, 0x20000000, 0, 0, 0, 0, 0};
    if (const int rc = r.reserve(kMeInitWords); rc != kOk) return rc;
    r.emit(pkt7(CP_ME_INIT, 8));
    for (uint32_t w : kMeInit) r.emit(w);
    return kOk;
}

int emit_submit(Ring &r, const Ib *ibs, uint32_t nib, uint32_t seqno, uint64_t fence_iova,
                const VmSwitch *sw) noexcept {
    if ((nib != 0 && !ibs) || nib >= kRingDwords / 4 || fence_iova == 0 || (fence_iova & 3u) != 0) return kInval;
    for (uint32_t i = 0; i < nib; ++i)
        if (ibs[i].iova == 0 || (ibs[i].iova & 3u) != 0 || ibs[i].dwords == 0 || ibs[i].dwords > 0xfffffu)
            return kInval;
    if (const int rc = r.reserve(submit_words(nib, sw != nullptr)); rc != kOk) return rc;
    if (sw) {
        r.emit(pkt7(CP_SET_PROTECTED_MODE, 1));
        r.emit(0);
        /* clear the perf counters so the next client cannot read the last one's (Linux a6xx_set_pagetable) */
        r.emit(pkt4(RBBM_PERFCTR_SRAM_INIT_CMD, 1));
        r.emit(1);
        r.emit(pkt7(CP_SMMU_TABLE_UPDATE, 4));
        r.emit(static_cast<uint32_t>(sw->ttbr));
        r.emit(static_cast<uint32_t>(sw->ttbr >> 32) & 0xffffu); /* ASID 0 in bits 31:16 */
        r.emit(0);                                              /* CONTEXTIDR */
        r.emit(0);                                              /* CONTEXTBANK */
        r.emit(pkt7(CP_MEM_WRITE, 5));
        r.emit(static_cast<uint32_t>(sw->info_iova));
        r.emit(static_cast<uint32_t>(sw->info_iova >> 32));
        r.emit(static_cast<uint32_t>(sw->ttbr));
        r.emit(static_cast<uint32_t>(sw->ttbr >> 32));
        r.emit(sw->vm_id);
        r.emit(pkt7(CP_EVENT_WRITE, 1));
        r.emit(EV_CACHE_INVALIDATE);
        r.emit(pkt7(CP_WAIT_REG_MEM, 6)); /* the clear ran alongside the switch: wait for it */
        r.emit(WAIT_WRITE_EQ);             /* POLL = register */
        r.emit(RBBM_PERFCTR_SRAM_INIT_STATUS);
        r.emit(0);
        r.emit(1); /* ref */
        r.emit(1); /* mask */
        r.emit(0); /* delay loop cycles */
        r.emit(pkt7(CP_SET_PROTECTED_MODE, 1));
        r.emit(1);
    }
    r.emit(pkt7(CP_EVENT_WRITE, 1));
    r.emit(EV_PC_CCU_INVALIDATE_DEPTH);
    r.emit(pkt7(CP_EVENT_WRITE, 1));
    r.emit(EV_PC_CCU_INVALIDATE_COLOR);
    for (uint32_t i = 0; i < nib; ++i) {
        r.emit(pkt7(CP_INDIRECT_BUFFER, 3));
        r.emit(static_cast<uint32_t>(ibs[i].iova));
        r.emit(static_cast<uint32_t>(ibs[i].iova >> 32));
        r.emit(ibs[i].dwords);
    }
    r.emit(pkt4(CP_SCRATCH_2, 1));
    r.emit(seqno);
    r.emit(pkt7(CP_EVENT_WRITE, 4));
    r.emit(EV_IRQ | EV_CACHE_FLUSH_TS);
    r.emit(static_cast<uint32_t>(fence_iova));
    r.emit(static_cast<uint32_t>(fence_iova >> 32));
    r.emit(seqno);
    return kOk;
}

} // namespace malum::gpu_ring
