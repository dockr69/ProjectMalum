/* Q8B: is the drive's DMA coherent with the CPU caches? nvme_core asks before the block device is published. */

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
} // namespace

bool check_dma_coherency() noexcept {
    if (!is_online()) return false;
    const uint32_t size = g_nvme->info.sector_bytes;
    auto *want = static_cast<uint8_t *>(kpi_IOMallocData(size));
    auto *own = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, 4096u, 4096u);
    auto *md = reinterpret_cast<IOMemoryDescriptor *>(own);
    auto *bytes = own ? static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(own)) : nullptr;
    int result = -1;
    if (want && bytes && size <= 4096u && read_block(1u, want, size) &&
        kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) == kIOReturnSuccess) {
        result = cached_read_matches(md, bytes, want, size);
        if (result == 0) {
            klog("%s DMA does not see the CPU caches: cache maintenance on\n", g_nvme->tag);
            g_nvme->cache_maintenance = true;
            result = cached_read_matches(md, bytes, want, size);
        }
        if (g_nvme->buffer_held) own = nullptr; /* the drive may still access it: never freed */
        else kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
    }
    klog("%s cached read test: %s\n", g_nvme->tag,
         result == 1 ? "data correct" : result == 0 ? "WRONG DATA" : "could not run");
    if (own) kpi_OSObject_release(reinterpret_cast<const OSObject *>(own));
    if (want) kpi_IOFreeData(want, size);
    return result == 1;
}

} // namespace malum::nvme_core
