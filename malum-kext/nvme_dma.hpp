// SPDX-License-Identifier: MIT
#pragma once
/* The memory nvme_core shares with the drive: rings, PRP list, scratch page. */

#include "malum_platform.hpp"

namespace malum::nvme_core {

/* Physically contiguous, zeroed, with exactly one way for the CPU to reach it.
 * coherent: the kernel's own cacheable mapping, for a drive whose DMA snoops the CPU caches. No second mapping is
 * made, so no line can go stale; the users order their accesses with barriers.
 * not coherent: an uncached mapping (platform::UncachedDmaRegion, whose cached alias stays mapped). */
struct DmaRegion {
    IOBufferMemoryDescriptor *desc = nullptr;
    platform::phys_addr_t phys = 0ULL;
    uintptr_t va = 0u;
    size_t size_bytes = 0u;

    bool alloc(size_t bytes, size_t alignment, bool coherent) noexcept {
        release();
        const size_t pages = (bytes + 4095u) & ~static_cast<size_t>(4095u);
        if (coherent) {
            platform::DeviceDmaRegion memory; /* zeroed and cleaned, not mapped a second time */
            if (!memory.alloc(pages, alignment)) return false;
            void *mapped = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(memory.desc);
            desc = memory.desc;
            phys = memory.phys;
            va = reinterpret_cast<uintptr_t>(mapped);
            size_bytes = memory.size_bytes;
        } else {
            platform::UncachedDmaRegion memory;
            if (!memory.alloc(bytes, alignment)) return false;
            desc = memory.desc;
            phys = memory.phys;
            va = memory.uncached_va;
            size_bytes = memory.size_bytes;
        }
        return true;
    }

    /* Only once the drive cannot access the memory any more. */
    void release() noexcept {
        if (desc) {
            kpi_IOGeneralMemoryDescriptor_complete(reinterpret_cast<IOMemoryDescriptor *>(desc), kIODirectionInOut);
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(desc));
        }
        desc = nullptr;
        phys = 0ULL;
        va = 0u;
        size_bytes = 0u;
    }

    bool valid() const noexcept { return desc != nullptr && phys != 0ULL && va != 0u; }

    template <typename T> T *as() const noexcept { return reinterpret_cast<T *>(va); }
};

} // namespace malum::nvme_core
