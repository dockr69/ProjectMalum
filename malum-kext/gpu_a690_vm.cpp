// SPDX-License-Identifier: MIT
#include "gpu_a690_vm.hpp"

namespace malum::a690vm {

namespace {

constexpr uint64_t kPage = gpu_smmu::kPage;
constexpr uint32_t kIbMaxDwords = (1u << 20) - 1;

/* handle = generation << 16 | slot + 1; a generation is never 0 */
constexpr uint32_t make_handle(uint32_t slot, uint16_t gen) noexcept { return uint32_t(gen) << 16 | (slot + 1); }

int map_err(int rc) noexcept {
    if (rc == gpu_smmu::kNoMem) return kNoMem;
    if (rc == gpu_smmu::kTimeout) return kTimeout;
    return kInval;
}

} // namespace

int Vm::init(const gpu_smmu::Env &smmu, const MemEnv &mem, int bank) noexcept {
    smmu_ = smmu;
    mem_ = mem;
    bank_ = bank;
    root_ = {};
    last_submit_ = 0;
    submitted_ = false;
    for (Slot &s : slots_) s = Slot{};
    return gpu_smmu::root_new(smmu_, root_) == gpu_smmu::kOk ? kOk : kNoMem;
}

void Vm::destroy() noexcept {
    for (Slot &s : slots_) {
        if (s.live || s.quarantined) mem_.free(mem_.ctx, s.cookie);
        const uint16_t gen = s.gen;
        s = Slot{};
        s.gen = gen;
    }
    gpu_smmu::free_tree(smmu_, root_);
}

const Vm::Slot *Vm::find(uint32_t handle) const noexcept {
    const uint32_t idx = (handle & 0xffffu) - 1, gen = handle >> 16;
    if ((handle & 0xffffu) == 0 || idx >= kMaxBos || gen == 0) return nullptr;
    const Slot &s = slots_[idx];
    return s.live && !s.closing && s.gen == gen ? &s : nullptr;
}

bool Vm::range_free(uint64_t iova, uint64_t span) const noexcept {
    for (const Slot &s : slots_) {
        if (!s.live && !s.quarantined) continue;
        const uint64_t lo = s.iova, hi = s.iova + s.size + kPage;
        if (iova < hi && lo < iova + span) return false;
    }
    return true;
}

/* First fit: candidates are the base and the end of every reserved span (buffer + guard). */
uint64_t Vm::place(uint64_t span) const noexcept {
    const uint64_t end = kVaBase + kVaSize;
    uint64_t best = 0;
    auto consider = [&](uint64_t at) {
        if (at < kVaBase || at > end || span > end - at || (best != 0 && at >= best)) return;
        if (range_free(at, span)) best = at;
    };
    consider(kVaBase);
    for (const Slot &s : slots_)
        if (s.live || s.quarantined) consider(s.iova + s.size + kPage);
    return best;
}

int Vm::bo_new(uint64_t size, uint32_t flags, uint32_t &handle, uint64_t &iova) noexcept {
    if (size == 0 || size > kMaxBoBytes || (flags & ~kBoFlagsKnown) != 0 ||
        (flags & (kBoCpuCached | kBoCpuWc)) == (kBoCpuCached | kBoCpuWc))
        return kInval;
    size = (size + kPage - 1) & ~(kPage - 1);
    uint32_t idx = kMaxBos;
    for (uint32_t i = 0; i < kMaxBos; ++i)
        if (!slots_[i].live && !slots_[i].quarantined) {
            idx = i;
            break;
        }
    if (idx == kMaxBos) return kNoSpc;
    const uint64_t at = place(size + kPage);
    if (at == 0) return kNoSpc;
    const uint64_t cookie = mem_.alloc(mem_.ctx, size, (flags & kBoCpuCached) != 0);
    if (cookie == 0) return kNoMem;

    const uint32_t perm = (flags & kBoGpuReadOnly) ? gpu_smmu::kPermReadOnly : gpu_smmu::kPermRw;
    int rc = gpu_smmu::kOk;
    uint64_t mapped = 0;
    while (mapped < size) {
        const uint64_t phys = mem_.phys(mem_.ctx, cookie, mapped);
        uint64_t run = kPage;
        while (mapped + run < size && mem_.phys(mem_.ctx, cookie, mapped + run) == phys + run) run += kPage;
        rc = gpu_smmu::map(smmu_, root_, bank_, false, at + mapped, phys, run, perm);
        if (rc != gpu_smmu::kOk) break;
        mapped += run;
    }

    Slot &s = slots_[idx];
    const uint16_t gen = static_cast<uint16_t>(s.gen + 1 == 0x10000 ? 1 : s.gen + 1);
    if (rc == gpu_smmu::kOk) {
        s = Slot{at, size, cookie, flags, 0, gen, true, false, false, false};
        handle = make_handle(idx, gen);
        iova = at;
        return kOk;
    }
    /* the failed run undid itself; the runs before it go now */
    if (rc != gpu_smmu::kTimeout &&
        (mapped == 0 || gpu_smmu::unmap(smmu_, root_, bank_, at, mapped) == gpu_smmu::kOk)) {
        mem_.free(mem_.ctx, cookie);
        return map_err(rc);
    }
    s = Slot{at, size, cookie, flags, 0, gen, false, false, true, false};
    return kTimeout;
}

bool Vm::busy(const Slot &s, uint32_t completed) const noexcept {
    return (s.used && !gpu_ring::fence_passed(completed, s.last_use)) ||
           (submitted_ && !gpu_ring::fence_passed(completed, last_submit_));
}

/* Unmaps and frees `s`; a flush timeout quarantines it instead. */
int Vm::release(Slot &s) noexcept {
    if (gpu_smmu::unmap(smmu_, root_, bank_, s.iova, s.size) != gpu_smmu::kOk) {
        s.live = s.closing = false;
        s.quarantined = true;
        return kTimeout;
    }
    mem_.free(mem_.ctx, s.cookie);
    const uint16_t gen = s.gen;
    s = Slot{};
    s.gen = gen;
    return kOk;
}

int Vm::bo_free(uint32_t handle, uint32_t completed) noexcept {
    if (!find(handle)) return kNoEnt;
    Slot &s = slots_[(handle & 0xffffu) - 1];
    if (busy(s, completed)) return kBusy;
    return release(s);
}

int Vm::bo_close(uint32_t handle, uint32_t completed) noexcept {
    if (!find(handle)) return kNoEnt;
    Slot &s = slots_[(handle & 0xffffu) - 1];
    if (busy(s, completed))
        s.closing = true;
    else
        (void)release(s); /* freed, or quarantined after a flush timeout: the handle is gone either way */
    return kOk;
}

uint32_t Vm::reap(uint32_t completed) noexcept {
    uint32_t n = 0;
    for (Slot &s : slots_)
        if (s.live && s.closing && !busy(s, completed) && release(s) == kOk) ++n;
    return n;
}

int Vm::bo_info(uint32_t handle, BoInfo &out) const noexcept {
    const Slot *s = find(handle);
    if (!s) return kNoEnt;
    out = BoInfo{s->iova, s->size, s->cookie, s->flags};
    return kOk;
}

int Vm::bo_use(uint32_t handle, uint32_t seqno) noexcept {
    if (!find(handle)) return kNoEnt;
    Slot &s = slots_[(handle & 0xffffu) - 1];
    s.last_use = seqno;
    s.used = true;
    return kOk;
}

int Vm::resolve_ib(uint32_t handle, uint64_t offset, uint32_t dwords, gpu_ring::Ib &out) const noexcept {
    const Slot *s = find(handle);
    if (!s) return kNoEnt;
    if ((offset & 3) != 0 || dwords == 0 || dwords > kIbMaxDwords || offset > s->size ||
        uint64_t(dwords) * 4 > s->size - offset)
        return kInval;
    out = gpu_ring::Ib{s->iova + offset, dwords};
    return kOk;
}

uint32_t Vm::live() const noexcept {
    uint32_t n = 0;
    for (const Slot &s : slots_) n += s.live;
    return n;
}

uint32_t Vm::quarantined() const noexcept {
    uint32_t n = 0;
    for (const Slot &s : slots_) n += s.quarantined;
    return n;
}

} // namespace malum::a690vm
