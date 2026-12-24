#pragma once
/* A690 GPU SMMU-500 (qcom,sc8280xp-smmu-500) stage-1 tables and context-bank setup, KPI-free: memory, TLB flush
 * and barriers come through Env, so the host tests (tests/test_q8b_gpu.py) drive it against fakes.
 *
 * Ported from PureDarwin PDDRMmsm pd_msm_smmu500.c (pt_index, leaf_table, range_ok, table_map, table_unmap,
 * smmu_bank_gpu, smmu_bank_gmu), commit 6c726b7b339d3bf6b71544f23198d8774e521647,
 * src/Kernel/Extensions/PDDRMmsm/. Copyright (c) 2026 The PureDarwin Project,
 * SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause OR MIT (used under MIT).
 * Deliberate differences: map() rejects an already mapped page (-EEXIST) and undoes a partial map on failure;
 * tables are reached through Env::table_va instead of shadow child arrays; the GPU bank's walk cacheability is
 * a parameter (PDDRMmsm: non-cacheable after observed FSR 0x80000402 faults; upstream: coherent WBWA/IS because
 * gpu_smmu is dma-coherent; audit 2.1). Not board-verified. */

#include <stddef.h>
#include <stdint.h>

namespace malum::gpu_smmu {

inline constexpr uint64_t kPage = 0x1000, kVaHalf = 1ull << 48, kDescAddr = 0x0000fffffffff000ull;
inline constexpr uint64_t kDescTable = 0x3;   /* valid table descriptor, levels 0-2 */
inline constexpr uint64_t kDescPage = 0xe43;  /* page, AP read-write, outer shareable, AF, nG, AttrIndx 0 */
inline constexpr uint64_t kDescPagePriv = 0xe03; /* the same without unprivileged access (AP[1] clear) */
inline constexpr uint64_t kDescReadOnly = 1ull << 7; /* AP[2] */
/* AttrIndx 1 (write-back, bank_config's MAIR) and inner shareable, as Linux maps IOMMU_CACHE: the GPU's accesses snoop
 * the CPU's caches. Memory the CPU maps write-back needs no maintenance then. */
inline constexpr uint64_t kDescCoherent = 0x104;

/* Access for map(): unprivileged read-write by default. kPermPriv: only privileged GPU accesses (APRIV CP
 * state, the GMU) - for ring, fence and other kernel-owned buffers; kPermReadOnly: no GPU writes; kPermCoherent: kDescCoherent. The GMU bank
 * is always privileged. */
enum : uint32_t { kPermRw = 0, kPermPriv = 1u << 0, kPermReadOnly = 1u << 1, kPermCoherent = 1u << 2 };
inline constexpr uint32_t kEntries = 512;

enum : int { kOk = 0, kNoMem = -12, kExist = -17, kInval = -22, kTimeout = -60 };

struct Env {
    void *ctx;
    /* A zeroed, 4 KB-aligned table the SMMU walks; its CPU view (uncached or kept coherent by the caller). */
    uint64_t *(*alloc_table)(void *ctx, uint64_t *phys);
    void (*free_table)(void *ctx, uint64_t phys);
    uint64_t *(*table_va)(void *ctx, uint64_t phys);
    /* TLBIASID + TLBSYNC for the bank, bounded wait: kOk or kTimeout. */
    int (*flush)(void *ctx, int bank);
    void (*barrier)(void *ctx); /* table writes visible to the walker (wmb) */
};

/* Index of `iova` at `level` 0..3 (4 KB granule, 48-bit: bit 48 only selects TTBR1). */
inline constexpr uint32_t pt_index(uint64_t iova, int level) noexcept {
    return static_cast<uint32_t>((iova >> (39 - 9 * level)) & (kEntries - 1));
}

/* [iova, iova + size) non-empty, not wrapping, and inside one half: the kernel's (bit 48 set) or a file's. */
inline constexpr bool range_ok(uint64_t iova, uint64_t size, bool kernel_half) noexcept {
    const uint64_t lo = kernel_half ? kVaHalf : 0, hi = kernel_half ? 2 * kVaHalf : kVaHalf;
    return size != 0 && iova + size > iova && iova >= lo && iova + size <= hi;
}

/* A level-0 table; phys 0 = none. */
struct Root {
    uint64_t phys;
};
int root_new(const Env &e, Root &r) noexcept;
/* Frees the root and every table under it; the caller made sure no walk can reach it any more. */
void free_tree(const Env &e, Root &r) noexcept;

/* Maps 4 KB pages with `perm` (kPerm* bits). kInval for misalignment, a range outside its half or unknown perm
 * bits, kExist when any page is mapped already (nothing changed), kNoMem / kTimeout with the partial map undone
 * as far as unmap() could. */
int map(const Env &e, const Root &r, int bank, bool kernel_half, uint64_t iova, uint64_t phys, uint64_t size,
        uint32_t perm = kPermRw) noexcept;
/* Clears the leaves, flushes, then frees level-3 tables left empty (flushed again before each free). kTimeout
 * when a flush did not complete: the walker may still hold the old translations, so no table is freed and the
 * caller must not free or reuse the unmapped pages (quarantine them, or stop the GPU first). */
int unmap(const Env &e, const Root &r, int bank, uint64_t iova, uint64_t size) noexcept;
/* The level-3 descriptor for `iova`, 0 when unmapped (fault decoding, tests). */
uint64_t lookup(const Env &e, const Root &r, uint64_t iova) noexcept;

/* Context-bank programming as data: `gr1` writes are offsets in global space 1 (CBAR/CBA2R), the rest offsets in
 * the bank's own page; 64-bit registers are one write. */
enum class Walk : uint8_t { NonCacheable, Coherent };
struct BankWrite {
    bool gr1;
    uint32_t off;
    uint64_t value;
    bool is64;
};
inline constexpr size_t kBankWrites = 10;
/* Bank 0 (GPU, ASID 0, TTBR0 = a file's table or the empty one, TTBR1 = the kernel's) or bank 1 (GMU, ASID 1,
 * TTBR0 only). Returns the number of writes; 0 for an unknown bank, a small `cap`, or a coherent GMU bank (no
 * evidence for its TCR). */
size_t bank_config(int bank, Walk walk, uint64_t ttbr0_table, uint64_t ttbr1_table, BankWrite *out,
                   size_t cap) noexcept;

} // namespace malum::gpu_smmu
