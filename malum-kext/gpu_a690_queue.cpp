// SPDX-License-Identifier: MIT
#include "gpu_a690_queue.hpp"

namespace ravyn::a690queue {

namespace {

int ring_err(int rc) noexcept {
    switch (rc) {
    case gpu_ring::kAgain: return kAgain;
    case gpu_ring::kTooBig: return kTooBig;
    case gpu_ring::kIo: return kIo;
    default: return kInval;
    }
}

} // namespace

int Queue::cpu_switch(uint64_t table) noexcept {
    /* never waits here: the caller holds the service lock, and one client's long work must not stall the
     * others' calls; a caller that gets kAgain waits for its own fence outside the lock and retries */
    if (!(gpu_ring::fence_passed(*fence_, last_) && ring_.idle())) return kAgain;
    if (env_.set_ttbr0(env_.ctx, table) != 0) return kIo;
    current_ = table;
    return kOk;
}

int Queue::emit(const gpu_ring::Ib *ibs, uint32_t nib, uint64_t table, uint32_t vm_id, uint32_t &seqno) noexcept {
    if (dead_ || !ring_.rptr_valid()) return kIo;
    if (table != current_ && env_.set_ttbr0) {
        if (const int rc = cpu_switch(table); rc != kOk) return rc;
    }
    const uint32_t next = last_ + 1;
    const gpu_ring::VmSwitch sw{table, info_iova_, vm_id};
    const int rc = gpu_ring::emit_submit(ring_, ibs, nib, next, fence_iova_, table != current_ ? &sw : nullptr);
    if (rc != gpu_ring::kOk) return ring_err(rc);
    current_ = table;
    last_ = next;
    seqno = next;
    env_.kick(env_.ctx, ring_.wptr());
    return kOk;
}

int Queue::submit(a690vm::Vm &vm, uint32_t vm_id, const SubmitReq &req, uint32_t &seqno) noexcept {
    if (req.nib == 0 || req.nib > kMaxIbs || !req.ibs || req.nbo > kMaxBos || (req.nbo != 0 && !req.bos) ||
        vm.table() == 0)
        return kInval;
    gpu_ring::Ib ibs[kMaxIbs];
    for (uint32_t i = 0; i < req.nib; ++i) {
        const int rc = vm.resolve_ib(req.ibs[i].handle, req.ibs[i].offset, req.ibs[i].dwords, ibs[i]);
        if (rc == a690vm::kNoEnt) return kNoEnt;
        if (rc != a690vm::kOk) return kInval;
    }
    a690vm::BoInfo info{};
    for (uint32_t i = 0; i < req.nbo; ++i)
        if (vm.bo_info(req.bos[i], info) != a690vm::kOk) return kNoEnt;

    const int rc = emit(ibs, req.nib, vm.table(), vm_id, seqno);
    if (rc != kOk) return rc;
    vm.submitted(seqno);
    for (uint32_t i = 0; i < req.nib; ++i) (void)vm.bo_use(req.ibs[i].handle, seqno);
    for (uint32_t i = 0; i < req.nbo; ++i) (void)vm.bo_use(req.bos[i], seqno);
    return kOk;
}

int Queue::retire_vm(const a690vm::Vm &vm, uint32_t &seqno) noexcept {
    if (vm.table() == 0 || vm.table() != current_) {
        seqno = last_;
        return kOk;
    }
    if (env_.set_ttbr0) {
        if (dead_) return kIo;
        if (const int rc = cpu_switch(empty_); rc != kOk) return rc;
        seqno = last_; /* passed: the switch waited for it */
        return kOk;
    }
    return emit(nullptr, 0, empty_, 0, seqno);
}

int Queue::wait(uint32_t seqno, uint32_t timeout_us, uint32_t poll_us) const noexcept {
    if (!gpu_ring::fence_passed(last_, seqno)) return kInval;
    const uint64_t start = env_.now_us(env_.ctx);
    while (!gpu_ring::fence_passed(*fence_, seqno)) {
        if (env_.now_us(env_.ctx) - start >= timeout_us) return kTimeout;
        env_.delay_us(env_.ctx, poll_us ? poll_us : 1);
    }
    return kOk;
}

} // namespace ravyn::a690queue
