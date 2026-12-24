/* Q8B: is the drive's DMA coherent with the CPU caches, in both directions? nvme_core asks before the block device
 * is published. */

#include "nvme_core_internal.hpp"

namespace malum::nvme_core {

namespace {
/* LBA 1 through `md`'s cached memory at `bytes`, dirty beforehand: 1 as `want`, 0 different, -1 the read failed. */
int cached_read_matches(IOMemoryDescriptor *md, uint8_t *bytes, const uint8_t *want, uint32_t size) noexcept {
    for (uint32_t i = 0; i < size; ++i)
        const_cast<volatile uint8_t *>(bytes)[i] = static_cast<uint8_t>(~want[i]);
    uint64_t moved = 0ULL;
    if (direct_rw(*g_nvme, md, 1u, 1u, false, moved) != kIOReturnSuccess || moved != size) return -1;
    for (uint32_t i = 0; i < size; ++i)
        if (const_cast<volatile uint8_t *>(bytes)[i] != want[i]) return 0;
    return 1;
}

/* The drive's writes against CPU lines that are dirty: 1 seen, 0 not (cache maintenance is then on and it was
 * tried again), -1 could not run. */
int device_writes_check(NvmeDriver &d) noexcept {
    const uint32_t size = d.info.sector_bytes;
    auto *want = static_cast<uint8_t *>(kpi_IOMallocData(size));
    auto *own = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, 4096u, 4096u);
    auto *md = reinterpret_cast<IOMemoryDescriptor *>(own);
    auto *bytes = own ? static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(own)) : nullptr;
    int result = -1;
    /* so that the reference comes from memory even if the drive's writes are not snooped */
    if (d.coherent_dma) cpu_cache_clean_inv(d.scratch_dma.as<void>(), d.scratch_dma.size_bytes);
    if (want && bytes && size <= 4096u && read_block(1u, want, size) &&
        kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) == kIOReturnSuccess) {
        result = cached_read_matches(md, bytes, want, size);
        if (result == 0) {
            klog("%s DMA does not see the CPU caches: cache maintenance on\n", d.tag);
            d.cache_maintenance = true;
            result = cached_read_matches(md, bytes, want, size);
        }
        if (d.buffer_held) own = nullptr; /* the drive may still access it: never freed */
        else kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
    }
    klog("%s cached read test: %s\n", d.tag,
         result == 1 ? "data correct" : result == 0 ? "WRONG DATA" : "could not run");
    if (own) kpi_OSObject_release(reinterpret_cast<const OSObject *>(own));
    if (want) kpi_IOFreeData(want, size);
    return result;
}

/* The drive's reads against CPU writes that were not cleaned: its SQ entry and PRP list for one read of four
 * pages. What DRAM holds for both is different (an empty entry, a list naming four other pages), so a drive that
 * does not snoop answers nothing or reads into those. True: it used what only the caches held. */
bool device_sees_cpu_writes(NvmeDriver &d) noexcept {
    constexpr uint32_t kPages = 4u, kBytes = kPages * kPrpPageSize;
    constexpr uint8_t kUntouched = 0xA5u;
    const uint32_t sector = d.info.sector_bytes;
    DmaRegion data; /* pages 0..3 are read into, 5..7 are what the stale list names */
    if (sector > kPrpPageSize || d.info.max_transfer_bytes < kBytes || d.info.total_blocks < kBytes / sector ||
        !data.alloc(2u * kBytes, kPrpPageSize, true)) {
        klog("%s DMA read check could not run\n", d.tag);
        return false;
    }
    platform::ScopedIoLock guard(d.lock);
    auto *bytes = data.as<uint8_t>();
    for (uint32_t i = 0; i < 2u * kBytes; ++i)
        bytes[i] = kUntouched;
    cpu_cache_clean_inv(bytes, 2u * kBytes);
    auto *list = d.prp_list_dma.as<uint64_t>();
    for (uint32_t i = 0; i + 1u < kPages; ++i)
        list[i] = d.to_dma(data.phys + (kPages + 1u + i) * kPrpPageSize);
    cpu_cache_clean_inv(list, (kPages - 1u) * sizeof(uint64_t));
    for (uint32_t i = 0; i + 1u < kPages; ++i)
        list[i] = d.to_dma(data.phys + (1u + i) * kPrpPageSize); /* not cleaned */
    NvmeSqe *slot = d.io_q.sq_dma.as<NvmeSqe>() + d.io_q.sq_tail;
    mem_zero(slot, sizeof(*slot));
    cpu_cache_clean_inv(slot, sizeof(*slot));

    NvmeSqe read{};
    read.opc = kIoRead;
    read.nsid = 1u;
    read.prp1 = d.to_dma(data.phys);
    read.prp2 = d.to_dma(d.prp_list_dma.phys);
    read.cdw12 = kBytes / sector - 1u;
    const bool answered = submit_sync_cmd(d, d.io_q, read, 1000000ULL); /* not cleaned either */
    uint32_t listed = 0u, decoys = 0u;
    for (uint32_t page = 1u; page < 2u * kPages; ++page) {
        bool written = false;
        for (uint32_t i = 0; i < kPrpPageSize && !written; ++i)
            written = bytes[page * kPrpPageSize + i] != kUntouched;
        if (written) ++(page < kPages ? listed : decoys);
    }
    const bool seen = answered && listed == kPages - 1u && decoys == 0u;
    klog("%s DMA read check %s: answered %u, listed pages %u/%u, stale pages %u\n", d.tag,
         seen ? "passed (SQ entry and PRP list from the caches)" : "FAILED", answered ? 1u : 0u, listed, kPages - 1u,
         decoys);
    /* Without an answer the command may still be running: the pages go only once the controller has stopped. */
    if (answered || stop_controller(d)) data.release();
    return seen;
}
} // namespace

bool check_dma_coherency() noexcept {
    if (!is_online()) return false;
    NvmeDriver &d = *g_nvme;
    int result = device_writes_check(d);
    /* Cacheable memory only for a drive that was seen to snoop both ways. */
    if (d.coherent_dma && !(result == 1 && !d.cache_maintenance && device_sees_cpu_writes(d))) {
        if (!d.online || !fall_back_to_uncached(d)) {
            d.online = false;
            d.info.online = false;
            return false;
        }
        result = device_writes_check(d);
    }
    return result == 1;
}


} // namespace malum::nvme_core
