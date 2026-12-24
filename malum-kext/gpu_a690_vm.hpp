// SPDX-License-Identifier: MIT
#pragma once
/* P3, one client's A690 address space: its own TTBR0 table (the lower half of the GPU VA space; the kernel's
 * ring, memptrs and firmware live in the TTBR1 half, privileged, out of a client's reach) and the buffer objects
 * mapped into it. KPI-free: backing memory comes through MemEnv, tables, TLB flush and barriers through
 * gpu_smmu::Env, so tests/gpu_a690_vm_driver.cpp drives it against fakes.
 *
 * - Handles carry a generation: a freed slot's old handle is rejected, handle 0 is never valid.
 * - Every buffer is followed by an unmapped guard page, so a GPU overrun faults instead of reaching the next
 *   buffer.
 * - A buffer is not freed (kBusy) while any submission from this address space may still run: the queue
 *   reports every submission (submitted()), so a client that leaves a buffer out of its submission's buffer
 *   list cannot get it freed under the GPU.
 * - When the TLB flush of an unmap times out, the walker may still translate the old pages: the buffer is
 *   quarantined, its backing and address range stay reserved until destroy(), which the caller runs only with
 *   the GPU stopped. */

#include <stddef.h>
#include <stdint.h>

#include "gpu_ring.hpp"
#include "gpu_smmu.hpp"

namespace malum::a690vm {

enum : int { kOk = 0, kNoEnt = -2, kNoMem = -12, kBusy = -16, kInval = -22, kNoSpc = -28, kTimeout = -60 };

/* The client half: [kVaBase, kVaBase + kVaSize). Above 0 so a null GPU pointer faults. */
inline constexpr uint64_t kVaBase = 0x0000000100000000ull, kVaSize = 0x0000000100000000ull;
inline constexpr uint64_t kMaxBoBytes = 256ull << 20;
/* A Metal client keeps thousands of buffers (the Pi 5 driver allows 8192 for all clients together). */
inline constexpr uint32_t kMaxBos = 4096;

/* Buffer flags. kBoGpuReadOnly: the GPU may not write it (shaders, indirect buffers, constants). kBoCpuCached /
 * kBoCpuWc: how the CPU mapping is made (at most one; neither: uncached), kept for the service's mapper. */
enum : uint32_t {
    kBoGpuReadOnly = 1u << 0,
    kBoCpuCached = 1u << 1,
    kBoCpuWc = 1u << 2,
    kBoGpuCoherent = 1u << 3, /* the GPU goes through the CPU's caches (gpu_smmu::kPermCoherent) */
    kBoFlagsKnown = kBoGpuReadOnly | kBoCpuCached | kBoCpuWc | kBoGpuCoherent,
};

struct MemEnv {
    void *ctx;
    /* Zeroed backing of `bytes` (a page multiple); a nonzero cookie, or 0 when out of memory. `cached`: every CPU
     * mapping of it is write-back, and the client cleans what the GPU reads; otherwise write-combined. */
    uint64_t (*alloc)(void *ctx, uint64_t bytes, bool cached);
    void (*free)(void *ctx, uint64_t cookie);
    /* Physical address of the page at `offset` (page-aligned, inside the backing). */
    uint64_t (*phys)(void *ctx, uint64_t cookie, uint64_t offset);
    /* Optional: the memory of an IOSurface that `client` (the service's handle) may use, wired; a cookie for phys
     * and free and its size in bytes, or 0. Each success is one reference (one free); the same memory has the same
     * cookie as long as a reference is held. */
    uint64_t (*open_surface)(void *ctx, uint32_t client, uint32_t surface, uint64_t *size) = nullptr;
    bool coherent_surfaces = false; /* surfaces are mapped kBoGpuCoherent */
};

struct BoInfo {
    uint64_t iova, size, cookie;
    uint32_t flags;
};

class Vm {
public:
    /* A fresh, empty address space on context bank `bank`. kNoMem without a root table. */
    int init(const gpu_smmu::Env &smmu, const MemEnv &mem, int bank) noexcept;
    /* Frees every buffer (quarantined ones too) and the tables: only with the GPU stopped or switched to
     * another table and the TLB flushed. */
    void destroy() noexcept;

    /* `size` rounds up to pages; the backing is mapped in physically contiguous runs (one flush each). kInval
     * for 0, above kMaxBoBytes or unknown flags, kNoSpc without a slot or address range, kNoMem without backing
     * or tables (nothing kept), kTimeout when a flush failed (the backing is quarantined). */
    int bo_new(uint64_t size, uint32_t flags, uint32_t &handle, uint64_t &iova) noexcept;
    /* Like bo_new with an existing backing of `size` bytes, which now belongs to the address space: it is freed with
     * the buffer, and at once when this fails. A cookie that an open buffer already has (same memory, one more
     * reference) gives that buffer again and returns the reference: one close ends it. kInval also for
     * a cookie of 0 or memory that is not on whole pages. */
    int bo_adopt(uint64_t cookie, uint64_t size, uint32_t flags, uint32_t &handle, uint64_t &iova) noexcept;
    /* kNoEnt for an unknown or stale handle, kBusy while `completed` has not reached the buffer's last use,
     * kTimeout when the unmap flush failed (the buffer is then quarantined and its handle gone). */
    int bo_free(uint32_t handle, uint32_t completed) noexcept;
    /* Like bo_free, but a busy buffer is closed anyway: its handle is gone at once, the mapping and backing
     * stay until reap() sees its fences passed. kNoEnt for an unknown or stale handle. */
    int bo_close(uint32_t handle, uint32_t completed) noexcept;
    /* Frees closed buffers whose fences passed; returns how many (a flush timeout quarantines instead). */
    uint32_t reap(uint32_t completed) noexcept;
    int bo_info(uint32_t handle, BoInfo &out) const noexcept;
    /* Records that submission `seqno` uses the buffer (bo_free waits for it). */
    int bo_use(uint32_t handle, uint32_t seqno) noexcept;
    /* Records submission `seqno` from this address space: no buffer is freed before it completed. */
    void submitted(uint32_t seqno) noexcept {
        last_submit_ = seqno;
        submitted_ = true;
    }

    /* An indirect buffer inside a live buffer: `offset` 4-byte aligned, `dwords` nonzero and below 2^20, the
     * range inside the buffer. kNoEnt for the handle, kInval for the rest. */
    int resolve_ib(uint32_t handle, uint64_t offset, uint32_t dwords, gpu_ring::Ib &out) const noexcept;

    uint64_t table() const noexcept { return root_.phys; }
    uint32_t live() const noexcept;
    uint32_t quarantined() const noexcept;

private:
    struct Slot {
        uint64_t iova, size, cookie;
        uint32_t flags, last_use;
        uint16_t gen;
        bool live, used, quarantined, closing;
    };
    bool busy(const Slot &s, uint32_t completed) const noexcept;
    int release(Slot &s) noexcept;
    const Slot *find(uint32_t handle) const noexcept;
    int reserve(uint64_t size, uint32_t &idx, uint32_t &pos, uint64_t &at) const noexcept;
    int install(uint32_t idx, uint32_t pos, uint64_t at, uint64_t cookie, uint64_t size, uint32_t flags,
                uint32_t &handle, uint64_t &iova) noexcept;
    void occupy(uint32_t idx, uint32_t pos, const Slot &s) noexcept;

    gpu_smmu::Env smmu_{};
    MemEnv mem_{};
    gpu_smmu::Root root_{};
    int bank_ = 0;
    uint32_t last_submit_ = 0;
    bool submitted_ = false;
    uint32_t closing_ = 0; /* slots waiting for reap() */
    uint32_t norder_ = 0;
    uint16_t order_[kMaxBos]{}; /* the slots that hold an address range, by address */
    Slot slots_[kMaxBos]{};
};

} // namespace malum::a690vm
