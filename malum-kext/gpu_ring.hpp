#pragma once
/* A690 CP ringbuffer: PM4 packet headers, the 32 KB ring, and the command streams for CP start (ME_INIT), a
 * submission with its fence, and a page-table switch. KPI-free (host tests: tests/test_q8b_gpu.py).
 *
 * Ported from PureDarwin PDDRMmsm pd_msm_a6xx.c (odd_parity, pkt7, pkt4, ring_space, ring_reserve, ring_emit,
 * a6xx_cp_start's ME_INIT, switch_vm, a6xx_submit), commit 6c726b7b339d3bf6b71544f23198d8774e521647,
 * src/Kernel/Extensions/PDDRMmsm/. Copyright (c) 2026 The PureDarwin Project,
 * SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause OR MIT (used under MIT).
 * Deliberate differences: the GPU-written read pointer is range-checked, indirect buffers are validated (address,
 * alignment, 20-bit size) before anything is emitted, and fence comparison is wrap-safe. Not board-verified. */

#include <stddef.h>
#include <stdint.h>

namespace malum::gpu_ring {

enum : int { kOk = 0, kIo = -5, kAgain = -35, kInval = -22, kTooBig = -7 };

inline constexpr uint32_t kRingBytes = 32 * 1024, kRingDwords = kRingBytes / 4;
inline constexpr uint32_t kRbCntl32k = 0x0000020c; /* CP_RB_CNTL for this ring size */
/* memptrs page: completed fence at 0, read pointer at kMemptrsRptr, the switch record at kMemptrsSmmuInfo */
inline constexpr uint32_t kMemptrsRptr = 0x100, kMemptrsSmmuInfo = 0x810;

enum : uint32_t {
    CP_MEM_WRITE = 0x3d, CP_INDIRECT_BUFFER = 0x3f, CP_EVENT_WRITE = 0x46, CP_ME_INIT = 0x48,
    CP_SMMU_TABLE_UPDATE = 0x53, CP_SET_PROTECTED_MODE = 0x5f, CP_SCRATCH_2 = 0x0885, CP_WAIT_REG_MEM = 0x3c,
    RBBM_PERFCTR_SRAM_INIT_CMD = 0x050e, RBBM_PERFCTR_SRAM_INIT_STATUS = 0x050f, WAIT_WRITE_EQ = 3,
    EV_CACHE_FLUSH_TS = 0x04, EV_PC_CCU_INVALIDATE_DEPTH = 0x18, EV_PC_CCU_INVALIDATE_COLOR = 0x19,
    EV_CACHE_INVALIDATE = 0x31, EV_IRQ = 1u << 31,
};

/* The bit that makes `v`'s population count odd. */
inline constexpr uint32_t odd_parity(uint32_t v) noexcept {
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    return (0x9669u >> (v & 0xfu)) & 1u;
}
inline constexpr uint32_t pkt7(uint32_t opcode, uint32_t count) noexcept {
    return 0x70000000u | count | odd_parity(count) << 15 | (opcode & 0x7fu) << 16 | odd_parity(opcode) << 23;
}
inline constexpr uint32_t pkt4(uint32_t reg, uint32_t count) noexcept {
    return 0x40000000u | count | odd_parity(count) << 7 | (reg & 0x3ffffu) << 8 | odd_parity(reg) << 27;
}

/* Wrap-safe: has the GPU's completed sequence number reached `seqno`? */
inline constexpr bool fence_passed(uint32_t completed, uint32_t seqno) noexcept {
    return static_cast<int32_t>(completed - seqno) >= 0;
}

class Ring {
public:
    /* `buf`: kRingDwords words the CP reads; `rptr`: the word the CP writes its read pointer to. */
    Ring(uint32_t *buf, const volatile uint32_t *rptr) noexcept : buf_(buf), rptr_(rptr) {}
    /* Clears the ring for a CP (re)start: contents, write pointer (the caller resets *rptr's memory). */
    void reset() noexcept;
    /* Free words, one kept empty; 0 when the read pointer is out of range. */
    uint32_t space() const noexcept;
    bool rptr_valid() const noexcept { return *rptr_ < kRingDwords; }
    /* kOk when `n` words fit now, kAgain when not yet, kTooBig never, kIo for a corrupt read pointer. */
    int reserve(uint32_t n) const noexcept;
    void emit(uint32_t w) noexcept {
        buf_[wptr_] = w;
        wptr_ = (wptr_ + 1) % kRingDwords;
    }
    uint32_t wptr() const noexcept { return wptr_; }
    bool idle() const noexcept { return *rptr_ == wptr_; }

private:
    uint32_t *buf_;
    const volatile uint32_t *rptr_;
    uint32_t wptr_ = 0;
};

/* CP_ME_INIT with PDDRMmsm's 8 parameters; the caller kicks the write pointer. */
inline constexpr uint32_t kMeInitWords = 9;
int emit_me_init(Ring &r) noexcept;

struct Ib {
    uint64_t iova;
    uint32_t dwords;
};
/* A TTBR0 switch before the submission (a file's table, or the empty one). */
struct VmSwitch {
    uint64_t ttbr;      /* table phys with ASID 0 */
    uint64_t info_iova; /* memptrs + kMemptrsSmmuInfo */
    uint32_t vm_id;     /* recorded for fault decoding; 0 for the empty table */
};
inline constexpr uint32_t kSwitchWords = 26;
inline constexpr uint32_t submit_words(uint32_t nib, bool sw) noexcept { return nib * 4 + 11 + (sw ? kSwitchWords : 0); }

/* CCU invalidates, the IBs, CP_SCRATCH_2 = seqno, then a CACHE_FLUSH_TS event that writes seqno to `fence_iova`
 * and raises the interrupt. All-or-nothing: kInval for a bad IB (address 0 or not 4-byte aligned, size 0 or
 * above 20 bits), kAgain without room, kTooBig never fitting; nothing emitted on error. */
int emit_submit(Ring &r, const Ib *ibs, uint32_t nib, uint32_t seqno, uint64_t fence_iova,
                const VmSwitch *sw) noexcept;

} // namespace malum::gpu_ring
