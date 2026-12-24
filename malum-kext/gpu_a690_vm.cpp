// SPDX-License-Identifier: MIT
#include "gpu_a690_vm.hpp"

namespace malum::a690vm {

namespace {

constexpr uint64_t kPage = gpu_smmu::kPage;
constexpr uint32_t kIbMaxDwords = (1u << 20) - 1;

/* handle = generation << 16 | slot + 1; a generation is never 0 */
constexpr uint32_t make_handle(uint32_t slot, uint16_t gen) noexcept { return uint32_t(gen) << 16 | (slot + 1); }

constexpr bool valid(uint64_t size, uint32_t flags) noexcept {
    return size != 0 && size <= kMaxBoBytes && (flags & ~kBoFlagsKnown) == 0 &&
           (flags & (kBoCpuCached | kBoCpuWc)) != (kBoCpuCached | kBoCpuWc);
}
constexpr uint64_t whole_pages(uint64_t size) noexcept { return (size + kPage - 1) & ~(kPage - 1); }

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
    closing_ = norder_ = 0;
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
    closing_ = norder_ = 0;
    gpu_smmu::free_tree(smmu_, root_);
}

const Vm::Slot *Vm::find(uint32_t handle) const noexcept {
    const uint32_t idx = (handle & 0xffffu) - 1, gen = handle >> 16;
    if ((handle & 0xffffu) == 0 || idx >= kMaxBos || gen == 0) return nullptr;
    const Slot &s = slots_[idx];
    return s.live && !s.closing && s.gen == gen ? &s : nullptr;
}

/* A free slot and, first fit, an address range for `size` bytes and a guard page. */
int Vm::reserve(uint64_t size, uint32_t &idx, uint32_t &pos, uint64_t &at) const noexcept {
    if (norder_ == kMaxBos) return kNoSpc;
    const uint64_t span = size + kPage;
    at = kVaBase;
    for (pos = 0; pos < norder_; ++pos) {
        const Slot &s = slots_[order_[pos]];
        if (s.iova - at >= span) break;
        at = s.iova + s.size + kPage;
    }
    if (span > kVaBase + kVaSize - at) return kNoSpc;
    for (idx = 0; slots_[idx].live || slots_[idx].quarantined;) ++idx;
    return kOk;
}

/* `s` takes slot `idx`, whose range comes `pos`-th by address. */
void Vm::occupy(uint32_t idx, uint32_t pos, const Slot &s) noexcept {
    for (uint32_t i = norder_; i > pos; --i) order_[i] = order_[i - 1];
    order_[pos] = static_cast<uint16_t>(idx);
    ++norder_;
    slots_[idx] = s;
}

int Vm::bo_new(uint64_t size, uint32_t flags, uint32_t &handle, uint64_t &iova) noexcept {
    if (!valid(size, flags)) return kInval;
    size = whole_pages(size);
    uint32_t idx = 0, pos = 0;
    uint64_t at = 0;
    if (const int rc = reserve(size, idx, pos, at); rc != kOk) return rc;
    const uint64_t cookie = mem_.alloc(mem_.ctx, size, (flags & kBoCpuCached) != 0);
    if (cookie == 0) return kNoMem;
    return install(idx, pos, at, cookie, size, flags, handle, iova);
}

int Vm::bo_adopt(uint64_t cookie, uint64_t size, uint32_t flags, uint32_t &handle, uint64_t &iova) noexcept {
    if (cookie == 0) return kInval;
    uint32_t idx = 0, pos = 0;
    uint64_t at = 0;
    int rc = valid(size, flags) ? kOk : kInval;
    if (rc == kOk) {
        size = whole_pages(size);
        for (uint32_t i = 0; i < norder_; ++i) {
            const Slot &s = slots_[order_[i]];
            if (!s.live || s.closing || s.cookie != cookie) continue;
            mem_.free(mem_.ctx, cookie); /* the buffer has its own reference */
            if (s.size != size || s.flags != flags) return kInval;
            handle = make_handle(order_[i], s.gen);
            iova = s.iova;
            return kOk;
        }
        for (uint64_t off = 0; off < size && rc == kOk; off += kPage) {
            const uint64_t phys = mem_.phys(mem_.ctx, cookie, off);
            if (phys == 0 || (phys & (kPage - 1)) != 0) rc = kInval;
        }
    }
    if (rc == kOk) rc = reserve(size, idx, pos, at);
    if (rc != kOk) {
        mem_.free(mem_.ctx, cookie);
        return rc;
    }
    return install(idx, pos, at, cookie, size, flags, handle, iova);
}

/* Maps the backing at `at` and fills the slot; without success the backing is freed or quarantined. */
int Vm::install(uint32_t idx, uint32_t pos, uint64_t at, uint64_t cookie, uint64_t size, uint32_t flags,
                uint32_t &handle, uint64_t &iova) noexcept {
    const uint32_t perm = ((flags & kBoGpuReadOnly) ? gpu_smmu::kPermReadOnly : gpu_smmu::kPermRw) |
                          ((flags & kBoGpuCoherent) ? gpu_smmu::kPermCoherent : 0u);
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

    const uint16_t old = slots_[idx].gen;
    const uint16_t gen = static_cast<uint16_t>(old + 1 == 0x10000 ? 1 : old + 1);
    if (rc == gpu_smmu::kOk) {
        occupy(idx, pos, Slot{at, size, cookie, flags, 0, gen, true, false, false, false});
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
    occupy(idx, pos, Slot{at, size, cookie, flags, 0, gen, false, false, true, false});
    return kTimeout;
}

bool Vm::busy(const Slot &s, uint32_t completed) const noexcept {
    return (s.used && !gpu_ring::fence_passed(completed, s.last_use)) ||
           (submitted_ && !gpu_ring::fence_passed(completed, last_submit_));
}

/* Unmaps and frees `s`; a flush timeout quarantines it instead. */
int Vm::release(Slot &s) noexcept {
    closing_ -= s.closing;
    if (gpu_smmu::unmap(smmu_, root_, bank_, s.iova, s.size) != gpu_smmu::kOk) {
        s.live = s.closing = false;
        s.quarantined = true;
        return kTimeout;
    }
    mem_.free(mem_.ctx, s.cookie);
    uint32_t pos = 0;
    while (order_[pos] != &s - slots_) ++pos;
    for (--norder_; pos < norder_; ++pos) order_[pos] = order_[pos + 1];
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
    if (busy(s, completed)) {
        s.closing = true;
        ++closing_;
    } else
        (void)release(s); /* freed, or quarantined after a flush timeout: the handle is gone either way */
    return kOk;
}

uint32_t Vm::reap(uint32_t completed) noexcept {
    if (closing_ == 0) return 0;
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
