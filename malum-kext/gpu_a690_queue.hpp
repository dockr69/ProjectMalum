// SPDX-License-Identifier: MIT
#pragma once
/* P3, the A690 submission queue: client submissions (indirect buffers inside the client's own buffers, plus the
 * buffers the GPU will touch) go on the kernel ring with a TTBR0 switch when the client changes, a sequence
 * number and a fence; waits are bounded. KPI-free: the write-pointer kick, the clock and the delay come through
 * Env, so tests/gpu_a690_queue_driver.cpp drives it against a fake CP.
 *
 * Validation is all-or-nothing: every IB and buffer handle is checked before a word goes on the ring, and a
 * rejected submission leaves ring, sequence numbers and buffers untouched.
 *
 * Table switch: by the CP on the ring (CP_SMMU_TABLE_UPDATE) or, when Env::set_ttbr0 is given, by the CPU.
 * Linux lets the CP switch only after TrustZone opened the context bank's aperture to it
 * (qcom_scm_set_gpu_smmu_aperture(0) in adreno_hw_init); without that call the CPU switches, and only with the
 * GPU idle. The queue never waits for that inside a call (the service lock is held): with earlier work still
 * running it returns kAgain at once, and the caller waits on last() outside the lock and retries.
 *
 * Recovery policy: a wait that times out reports kTimeout and changes nothing; the caller (the service)
 * decides that the GPU hung, calls fail(), and every later submission is refused with kIo until the GPU is
 * reset and restart() is called. A client's table may still be the GPU's TTBR0 after its last submission:
 * retire_vm() switches the GPU to the empty table first, and the client's Vm is destroyed only once that
 * sequence number has passed. */

#include <stddef.h>
#include <stdint.h>

#include "gpu_a690_vm.hpp"
#include "gpu_ring.hpp"

namespace malum::a690queue {

enum : int { kOk = 0, kNoEnt = -2, kIo = -5, kTooBig = -7, kInval = -22, kAgain = -35, kTimeout = -60 };

inline constexpr uint32_t kMaxIbs = 16, kMaxBos = 128;

struct IbRef {
    uint32_t handle, dwords;
    uint64_t offset;
};
struct SubmitReq {
    const IbRef *ibs;
    uint32_t nib;        /* 1..kMaxIbs */
    const uint32_t *bos; /* the other buffers the IBs read or write; may repeat IB buffers */
    uint32_t nbo;        /* 0..kMaxBos */
};

struct Env {
    void *ctx;
    /* Makes the ring words visible to the CP (wmb) and writes CP_RB_WPTR. */
    void (*kick)(void *ctx, uint32_t wptr);
    uint64_t (*now_us)(void *ctx);
    void (*delay_us)(void *ctx, uint32_t us);
    /* nullptr: the CP switches tables on the ring. Else called with the GPU idle: writes the GPU bank's TTBR0
     * and flushes its TLB; kOk or an error (the switch did not happen). */
    int (*set_ttbr0)(void *ctx, uint64_t table);
};

class Queue {
public:
    /* `fence`: the word CACHE_FLUSH_TS writes (memptrs + 0), at `fence_iova`; `info_iova`: the switch record
     * (memptrs + kMemptrsSmmuInfo); `empty_table`: the table with nothing mapped. The ring was started (ME_INIT)
     * and the GPU's TTBR0 points at `empty_table`. */
    Queue(gpu_ring::Ring &ring, const volatile uint32_t *fence, uint64_t fence_iova, uint64_t info_iova,
          uint64_t empty_table, const Env &env) noexcept
        : ring_(ring), fence_(fence), fence_iova_(fence_iova), info_iova_(info_iova), empty_(empty_table),
          current_(empty_table), env_(env), last_(*fence) {}

    /* kInval for a malformed request or IB, kNoEnt for an unknown handle, kAgain when the ring has no room yet,
     * kIo after fail() or with a corrupt read pointer; on kOk `seqno` is the submission's fence. `vm_id` is
     * recorded with a table switch for fault decoding. */
    int submit(a690vm::Vm &vm, uint32_t vm_id, const SubmitReq &req, uint32_t &seqno) noexcept;
    /* Switches the GPU off `vm`'s table if it is the current one: kOk with `seqno` to wait for (or the last
     * one when no switch was needed), kAgain / kIo as submit(). */
    int retire_vm(const a690vm::Vm &vm, uint32_t &seqno) noexcept;
    /* Polls every `poll_us` until `seqno` passed: kOk, kTimeout after `timeout_us`, kInval for a sequence number
     * not issued yet. */
    int wait(uint32_t seqno, uint32_t timeout_us, uint32_t poll_us) const noexcept;

    uint32_t completed() const noexcept { return *fence_; }
    /* everything submitted is done and the ring is drained */
    bool idle() const noexcept { return gpu_ring::fence_passed(*fence_, last_) && ring_.idle(); }
    uint32_t last() const noexcept { return last_; }
    uint64_t now_us() const noexcept { return env_.now_us(env_.ctx); }
    uint32_t ring_space() const noexcept { return ring_.space(); }
    void fail() noexcept { dead_ = true; }
    /* After fail(): only once every submission completed (the GPU drained after all). */
    void revive() noexcept {
        if (gpu_ring::fence_passed(*fence_, last_)) dead_ = false;
    }
    bool dead() const noexcept { return dead_; }
    /* After the GPU reset: the CP restarted on the same ring (Ring::reset, read pointer 0) with the fence word
     * left at the value to continue from and TTBR0 at the empty table. Takes submissions again. */
    void restart() noexcept {
        last_ = *fence_;
        current_ = empty_;
        dead_ = false;
    }

private:
    int emit(const gpu_ring::Ib *ibs, uint32_t nib, uint64_t table, uint32_t vm_id, uint32_t &seqno) noexcept;
    /* CPU switch: kAgain unless every submission completed and the ring is drained, then switches. */
    int cpu_switch(uint64_t table) noexcept;

    gpu_ring::Ring &ring_;
    const volatile uint32_t *fence_;
    uint64_t fence_iova_, info_iova_, empty_, current_;
    Env env_;
    uint32_t last_;
    bool dead_ = false;
};

} // namespace malum::a690queue
