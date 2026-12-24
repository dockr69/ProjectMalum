/* A690 GPU SMMU-500 tables; provenance and differences in gpu_smmu.hpp (PDDRMmsm, MPL-2.0 OR BSD-2-Clause OR MIT). */

#include "gpu_smmu.hpp"

namespace malum::gpu_smmu {

namespace {

bool is_table(uint64_t d) noexcept { return (d & 0x3u) == kDescTable; }

/* The table at `depth` (1..3) covering `iova`, creating missing tables when `create`; 0 when absent or out of
 * memory. */
uint64_t table_at(const Env &e, uint64_t root, uint64_t iova, int depth, bool create) noexcept {
    uint64_t t = root;
    for (int level = 0; level < depth; ++level) {
        uint64_t *va = e.table_va(e.ctx, t);
        uint64_t &d = va[pt_index(iova, level)];
        if (!is_table(d)) {
            uint64_t phys = 0;
            if (!create || !e.alloc_table(e.ctx, &phys) || phys == 0 || (phys & (kPage - 1)) != 0) return 0;
            d = (phys & kDescAddr) | kDescTable;
        }
        t = d & kDescAddr;
    }
    return t;
}

uint64_t leaf_table(const Env &e, uint64_t root, uint64_t iova, bool create) noexcept {
    return table_at(e, root, iova, 3, create);
}

bool table_empty(const uint64_t *va) noexcept {
    for (uint32_t i = 0; i < kEntries; ++i)
        if (va[i] != 0) return false;
    return true;
}

void free_level(const Env &e, uint64_t t, int level) noexcept {
    if (level < 3) {
        const uint64_t *va = e.table_va(e.ctx, t);
        for (uint32_t i = 0; i < kEntries; ++i)
            if (is_table(va[i])) free_level(e, va[i] & kDescAddr, level + 1);
    }
    e.free_table(e.ctx, t);
}

} // namespace

int root_new(const Env &e, Root &r) noexcept {
    uint64_t phys = 0;
    if (!e.alloc_table(e.ctx, &phys) || phys == 0 || (phys & (kPage - 1)) != 0) return kNoMem;
    r.phys = phys;
    return kOk;
}

void free_tree(const Env &e, Root &r) noexcept {
    if (r.phys != 0) free_level(e, r.phys, 0);
    r.phys = 0;
}

uint64_t lookup(const Env &e, const Root &r, uint64_t iova) noexcept {
    if (r.phys == 0) return 0;
    const uint64_t l3 = leaf_table(e, r.phys, iova, false);
    return l3 ? e.table_va(e.ctx, l3)[pt_index(iova, 3)] : 0;
}

int map(const Env &e, const Root &r, int bank, bool kernel_half, uint64_t iova, uint64_t phys, uint64_t size,
        uint32_t perm) noexcept {
    if (r.phys == 0 || (bank != 0 && bank != 1) || (perm & ~(kPermPriv | kPermReadOnly | kPermCoherent)) != 0 || ((iova | phys | size) & (kPage - 1)) != 0 ||
        !range_ok(iova, size, kernel_half) || phys + size < phys || ((phys + size - 1) >> 48) != 0)
        return kInval;
    for (uint64_t off = 0; off < size; off += kPage)
        if (lookup(e, r, iova + off) != 0) return kExist;
    const uint64_t attr = (bank == 1 || (perm & kPermPriv) ? kDescPagePriv : kDescPage) |
                          (perm & kPermReadOnly ? kDescReadOnly : 0) | (perm & kPermCoherent ? kDescCoherent : 0);
    for (uint64_t off = 0; off < size; off += kPage) {
        const uint64_t l3 = leaf_table(e, r.phys, iova + off, true);
        if (l3 == 0) {
            /* nothing mapped yet: nothing to undo (unmap() rejects an empty range) */
            return off == 0 || unmap(e, r, bank, iova, off) == kOk ? kNoMem : kTimeout;
        }
        e.table_va(e.ctx, l3)[pt_index(iova + off, 3)] = ((phys + off) & kDescAddr) | attr;
    }
    e.barrier(e.ctx);
    const int rc = e.flush(e.ctx, bank);
    if (rc != kOk) {
        (void)unmap(e, r, bank, iova, size); /* keeps every table: the flush already failed once */
        return kTimeout;
    }
    return kOk;
}

int unmap(const Env &e, const Root &r, int bank, uint64_t iova, uint64_t size) noexcept {
    if (r.phys == 0 || size == 0 || iova + size < iova) return kInval;
    for (uint64_t off = 0; off < size; off += kPage) {
        const uint64_t l3 = leaf_table(e, r.phys, iova + off, false);
        if (l3) e.table_va(e.ctx, l3)[pt_index(iova + off, 3)] = 0;
    }
    e.barrier(e.ctx);
    if (e.flush(e.ctx, bank) != kOk) return kTimeout;
    constexpr uint64_t k2M = 0x200000;
    for (uint64_t va = iova & ~(k2M - 1); va < iova + size; va += k2M) {
        const uint64_t l3 = leaf_table(e, r.phys, va, false);
        if (l3 == 0 || !table_empty(e.table_va(e.ctx, l3))) continue;
        e.table_va(e.ctx, table_at(e, r.phys, va, 2, false))[pt_index(va, 2)] = 0;
        e.barrier(e.ctx);
        if (e.flush(e.ctx, bank) != kOk) return kTimeout; /* the walker may still hold it: leak, never free */
        e.free_table(e.ctx, l3);
        if (va + k2M < va) break;
    }
    return kOk;
}

size_t bank_config(int bank, Walk walk, uint64_t ttbr0_table, uint64_t ttbr1_table, BankWrite *out,
                   size_t cap) noexcept {
    if ((bank != 0 && bank != 1) || cap < kBankWrites || (bank == 1 && walk == Walk::Coherent)) return 0;
    constexpr uint32_t CB_SCTLR = 0x000, CB_ACTLR = 0x004, CB_TCR2 = 0x010, CB_TTBR0 = 0x020, CB_TTBR1 = 0x028,
                       CB_TCR = 0x030, CB_MAIR0 = 0x038, CB_MAIR1 = 0x03c;
    const uint32_t n = static_cast<uint32_t>(bank);
    const uint64_t asid = static_cast<uint64_t>(n) << 48;
    /* T0SZ/T1SZ 16, 4 KB granules; non-cacheable non-shareable walks (PDDRMmsm) or upstream's coherent
     * WBWA inner-shareable walks (Linux 0xb5103510). The GMU bank walks TTBR0 only. */
    const uint64_t tcr = bank == 1 ? 0x00800010u : walk == Walk::Coherent ? 0xb5103510u : 0x80100010u;
    size_t i = 0;
    out[i++] = BankWrite{false, CB_ACTLR, 0x00000303, false};
    out[i++] = BankWrite{true, 0x800 + 4 * n, 0x00000001, false}; /* CBA2R: VA64 */
    out[i++] = BankWrite{true, 0x000 + 4 * n, 0x0001f300, false}; /* CBAR: stage 1, stage 2 bypass */
    out[i++] = BankWrite{false, CB_TCR2, 0x00038011, false};      /* PASize 36-bit, 16-bit ASID, SEP 7 */
    out[i++] = BankWrite{false, CB_TCR, tcr, false};
    out[i++] = BankWrite{false, CB_TTBR0, (ttbr0_table & kDescAddr) | asid, true};
    out[i++] = BankWrite{false, CB_TTBR1, bank == 1 ? asid : (ttbr1_table & kDescAddr) | asid, true};
    out[i++] = BankWrite{false, CB_MAIR0, 0xf404ff44, false};
    out[i++] = BankWrite{false, CB_MAIR1, 0xffffffff, false};
    out[i++] = BankWrite{false, CB_SCTLR, 0x00001167, false}; /* last: translation on once the rest is set */
    return i;
}

} // namespace malum::gpu_smmu
