/* The block device of nvme_core: request memory to PRP lists, and the IOBlockStorageDevice that macOS sees. */

#include "nvme_core_internal.hpp"
#include "request_memory.hpp"

namespace malum::nvme_core {

namespace {

CustomMetaClass g_prov_meta{};
CustomMetaClass g_blk_meta{};
uint64_t *g_prov_vptr = nullptr;
uint64_t *g_blk_vptr = nullptr;
void *g_prov_inst = nullptr;
void *g_blk_inst = nullptr;
BlockNames g_names{};

/* Explicit ARM64 cache maintenance on host block buffer before WRITE and after READ, for a device that does
 * not snoop the CPU caches (Hw::cache_maintenance). false: the memory cannot be mapped, so a write would store
 * stale memory and a read would be hidden by stale lines. */
bool cache_sync_md_slice(const NvmeDriver &d, IOMemoryDescriptor *md, uint64_t offset,
                         uint64_t bytes) noexcept {
    if (!d.cache_maintenance || !md || bytes == 0ULL) return true;
    IOMemoryMap *mp = kpi_IOMemoryDescriptor_map(md, 0u);
    if (!mp) return false;
    const uintptr_t va = kpi_IOMemoryMap_getVirtualAddress(mp);
    const uint64_t md_len = kpi_IOMemoryDescriptor_getLength(md);
    if (va != 0u && offset < md_len) {
        const uint64_t avail = md_len - offset;
        const size_t sync_len = static_cast<size_t>(bytes < avail ? bytes : avail);
        cpu_cache_clean_inv(reinterpret_cast<void *>(va + static_cast<uintptr_t>(offset)), sync_len);
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(mp));
    return va != 0u;
}

} // namespace

bool build_rw(const NvmeDriver &d, IOMemoryDescriptor *md, uint64_t md_offset, uint64_t lba, uint32_t nblocks,
              bool is_write, volatile uint64_t *list, uint64_t list_dma, NvmeSqe &io) noexcept {
    if (nblocks == 0u || lba >= d.info.total_blocks || nblocks > (d.info.total_blocks - lba)) return false;
    const uint64_t total_bytes = static_cast<uint64_t>(nblocks) * d.info.sector_bytes;
    if (total_bytes > d.info.max_transfer_bytes) return false;
    uint64_t prp1 = 0ULL;
    uint64_t prp2 = 0ULL;
    uint32_t list_count = 0u;
    uint64_t done = 0ULL;

    while (done < total_bytes) {
        uint64_t seg_len = 0ULL;
        const uint64_t pa = request_memory::segment(md, md_offset + done, &seg_len);
        if (pa == 0ULL || seg_len == 0ULL) return false;

        uint64_t rem_seg = seg_len;
        uint64_t cur_pa = pa;
        while (rem_seg > 0ULL && done < total_bytes) {
            const uint64_t page_off = cur_pa & (kPrpPageSize - 1u);
            uint64_t chunk = kPrpPageSize - page_off;
            if (chunk > rem_seg) chunk = rem_seg;
            if (chunk > (total_bytes - done)) chunk = total_bytes - done;
            /* PRP entries describe whole pages: every chunk but the last must end on a page
             * boundary, or the controller would read/write past it into the wrong memory. */
            if (done + chunk < total_bytes && ((cur_pa + chunk) & (kPrpPageSize - 1u)) != 0ULL) return false;

            const uint64_t dma_addr = d.to_dma(cur_pa);
            if (done == 0ULL) {
                prp1 = dma_addr;
            } else {
                if (page_off != 0ULL) return false;
                if (list_count >= kMaxPrpListEntries) return false;
                list[list_count++] = dma_addr;
            }
            cur_pa += chunk;
            rem_seg -= chunk;
            done += chunk;
        }
    }

    if (list_count == 1u) {
        prp2 = list[0];
    } else if (list_count > 1u) {
        platform::dsb_st();
        prp2 = list_dma;
    }

    io = NvmeSqe{};
    io.opc = is_write ? kIoWrite : kIoRead;
    io.nsid = 1u;
    io.prp1 = prp1;
    io.prp2 = prp2;
    io.cdw10 = static_cast<uint32_t>(lba & 0xFFFFFFFFULL);
    io.cdw11 = static_cast<uint32_t>(lba >> 32);
    io.cdw12 = nblocks - 1u;
    return true;
}

namespace {

/* kIOReturnNoMemory: the CPU's caches cannot be kept right for this memory; it has to go through a buffer. */
IOReturn nvme_rw_chunk_locked(NvmeDriver &d, IOMemoryDescriptor *md, uint64_t md_offset, uint64_t lba,
                          uint32_t nblocks, bool is_write) noexcept {
    if (nblocks == 0u || lba >= d.info.total_blocks || nblocks > (d.info.total_blocks - lba)) return kIOReturnIOError;
    const uint64_t total_bytes = static_cast<uint64_t>(nblocks) * d.info.sector_bytes;
    if (total_bytes > d.info.max_transfer_bytes) return kIOReturnIOError;
    if (!ready_for_io_locked(d)) return kIOReturnIOError; /* this request may have waited for the lock */

    /* Flush dirty CPU lines before DMA WRITE (or evict stale lines before DMA READ) */
    if (!cache_sync_md_slice(d, md, md_offset, total_bytes)) return kIOReturnNoMemory;

    NvmeSqe io{};
    if (!build_rw(d, md, md_offset, lba, nblocks, is_write, d.prp_list_dma.as<volatile uint64_t>(),
                  d.to_dma(d.prp_list_dma.phys), io))
        return kIOReturnIOError;

    bool ok = submit_io_cmd_locked(d, io, 5000000ULL);
    if (!ok && !is_write && d.online) {
        /* Reads are idempotent: retry once (after any reset above). Failed writes are never replayed. */
        ok = submit_io_cmd_locked(d, io, 5000000ULL);
    }
    /* A drive that was not stopped may still write a read's buffer and still read a write's. */
    if (!ok && d.buffer_held) return kBufferHeld;
    if (!is_write && !cache_sync_md_slice(d, md, md_offset, total_bytes)) return kIOReturnNoMemory;
    if (ok) {
        if (is_write) {
            ++d.write_ops;
        } else {
            ++d.read_ops;
        }
    }
    return ok ? kIOReturnSuccess : kIOReturnIOError;
}

/* =========================================================================
 * IOBlockStorageDevice virtual methods
 * ========================================================================= */
const OSMetaClass *prov_getMetaClass(const void *) noexcept {
    return g_prov_meta.as_meta();
}
const OSMetaClass *blk_getMetaClass(const void *) noexcept {
    return g_blk_meta.as_meta();
}
OSObject *meta_alloc_null(const OSMetaClass *) noexcept {
    return nullptr;
}
void dtor_noop(void *) noexcept {}

IOReturn blk_doEjectMedia(void *) noexcept {
    return kIOReturnUnsupported;
}
IOReturn blk_doFormatMedia(void *, uint64_t) noexcept {
    return kIOReturnUnsupported;
}
uint32_t blk_doGetFormatCapacities(void *, uint64_t *caps, uint32_t max_caps) noexcept {
    if (caps && max_caps > 0u && g_nvme) {
        caps[0] = g_nvme->info.total_blocks * g_nvme->info.sector_bytes;
        return 1u;
    }
    return 0u;
}
IOReturn blk_doLockUnlockMedia(void *, bool) noexcept {
    return kIOReturnSuccess;
}
IOReturn blk_doSynchronizeCache(void *) noexcept {
    if (!g_nvme || !g_nvme->online) return kIOReturnNotReady;
    NvmeSqe fl{};
    fl.opc = kIoFlush;
    fl.nsid = 1u;
    if (g_nvme->parallel)
        return parallel_command(*g_nvme, fl, nullptr, nullptr, 0u) ? kIOReturnSuccess : kIOReturnIOError;
    platform::ScopedIoLock guard(g_nvme->lock);
    return submit_io_cmd_locked(*g_nvme, fl, 5000000ULL) ? kIOReturnSuccess : kIOReturnIOError;
}
const char *blk_getVendor(void *) noexcept {
    return "NVMe";
}
const char *blk_getProduct(void *) noexcept {
    return (g_nvme && g_nvme->info.model[0]) ? g_nvme->info.model : g_names.product_fallback;
}
const char *blk_getRevision(void *) noexcept {
    return (g_nvme && g_nvme->info.firmware[0]) ? g_nvme->info.firmware : "1.4";
}
const char *blk_getInfo(void *) noexcept {
    return g_names.info;
}
IOReturn blk_reportBlockSize(void *, uint64_t *bs) noexcept {
    if (!bs || !g_nvme) return kIOReturnBadArgument;
    *bs = g_nvme->info.sector_bytes;
    return kIOReturnSuccess;
}
IOReturn blk_reportEjectability(void *, bool *ej) noexcept {
    if (ej) *ej = false;
    return kIOReturnSuccess;
}
IOReturn blk_reportLockability(void *, bool *lk) noexcept {
    if (lk) *lk = false;
    return kIOReturnSuccess;
}
IOReturn blk_reportMaxValidBlock(void *, uint64_t *mb) noexcept {
    if (!mb || !g_nvme || g_nvme->info.total_blocks == 0ULL) return kIOReturnBadArgument;
    *mb = g_nvme->info.total_blocks - 1ULL;
    return kIOReturnSuccess;
}
IOReturn blk_reportMediaState(void *, bool *pres, bool *chg) noexcept {
    if (pres) *pres = (g_nvme && g_nvme->online);
    if (chg) *chg = false;
    return kIOReturnSuccess;
}
IOReturn blk_reportPollReqs(void *, bool *pr, bool *pe) noexcept {
    if (pr) *pr = false;
    if (pe) *pe = false;
    return kIOReturnSuccess;
}
IOReturn blk_reportRemovability(void *, bool *rm) noexcept {
    if (rm) *rm = false;
    return kIOReturnSuccess;
}
IOReturn blk_reportWriteProtection(void *, bool *wp) noexcept {
    if (wp) *wp = false;
    return kIOReturnSuccess;
}
IOReturn blk_getWriteCache(void *, bool *en) noexcept {
    if (en) *en = g_nvme && g_nvme->info.supports_vwc;
    return kIOReturnSuccess;
}
IOReturn blk_setWriteCache(void *, bool) noexcept {
    return kIOReturnSuccess;
}
IOReturn blk_doSynchronize(void *self, uint64_t, uint64_t, uint32_t) noexcept {
    return blk_doSynchronizeCache(self);
}

} // namespace

/* Reads or writes the request from byte 'moved' on, straight from or into buffer. moved: what is done by the end. */
IOReturn direct_rw(NvmeDriver &d, IOMemoryDescriptor *buffer, uint64_t block, uint64_t nblks, bool is_write,
                   uint64_t &moved) noexcept {
    if (d.parallel) return parallel_rw(d, buffer, block, nblks, is_write, moved);
    const uint64_t sb = d.info.sector_bytes;
    const uint32_t max_blks_per_cmd = d.info.max_transfer_bytes / d.info.sector_bytes;
    platform::ScopedIoLock guard(d.lock);
    for (uint64_t done = moved / sb; done < nblks; done = moved / sb) {
        const uint64_t left = nblks - done;
        const uint32_t chunk = left > max_blks_per_cmd ? max_blks_per_cmd : static_cast<uint32_t>(left);
        const IOReturn st = nvme_rw_chunk_locked(d, buffer, moved, block + done, chunk, is_write);
        if (st != kIOReturnSuccess) return st;
        moved += chunk * sb;
    }
    return kIOReturnSuccess;
}

namespace {

/* The same through a buffer of our own, for a request whose memory the drive can't be pointed at. */
IOReturn bounced_rw(NvmeDriver &d, IOMemoryDescriptor *buffer, uint64_t block, uint64_t nblks, bool is_write,
                    uint64_t &moved) noexcept {
    const uint64_t sb = d.info.sector_bytes;
    const uint64_t total = nblks * sb;
    const uint64_t most = d.info.max_transfer_bytes / sb * sb;
    const uint64_t step = total - moved < most ? total - moved : most;
    auto *own = kpi_IOBufferMemoryDescriptor_withOptions(kIODirectionInOut, step, 4096u);
    if (!own) return kIOReturnNoMemory;
    auto *md = reinterpret_cast<IOMemoryDescriptor *>(own);
    void *bytes = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(own);
    IOReturn st = kIOReturnNoMemory;
    if (bytes && kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) == kIOReturnSuccess) {
        st = kIOReturnSuccess;
        while (moved < total && st == kIOReturnSuccess) {
            const uint64_t n = total - moved < step ? total - moved : step;
            uint64_t part = 0ULL;
            if (is_write && kpi_IOMemoryDescriptor_readBytes(buffer, moved, bytes, n) != n) {
                st = kIOReturnIOError;
                break;
            }
            st = direct_rw(d, md, block + moved / sb, n / sb, is_write, part);
            if (!is_write && kpi_IOMemoryDescriptor_writeBytes(buffer, moved, bytes, part) != part) {
                st = kIOReturnIOError;
                break;
            }
            moved += part;
        }
        /* The drive may still access this one. It never had the caller's buffer, which gets its error. */
        if (st == kBufferHeld) return kIOReturnIOError;
        kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(own));
    return st;
}

IOReturn blk_doAsyncReadWrite(void *, IOMemoryDescriptor *buffer, uint64_t block, uint64_t nblks,
                              IOStorageAttributes *, IOStorageCompletion *completion) noexcept {
    if (!g_nvme || !g_nvme->online || !buffer) return kIOReturnBadArgument;
    NvmeDriver &d = *g_nvme;
    const bool is_write = kpi_IOMemoryDescriptor_getDirection(buffer) == kIODirectionOut;
    if (d.info.max_transfer_bytes < d.info.sector_bytes) return kIOReturnIOError;

    if (d.activity) d.activity();
    uint64_t moved = 0ULL;
    IOReturn st = request_memory::has_segments(buffer) ? direct_rw(d, buffer, block, nblks, is_write, moved)
                                                       : kIOReturnNoMemory;
    if (st == kIOReturnNoMemory && nblks != 0u) st = bounced_rw(d, buffer, block, nblks, is_write, moved);
    if (st == kIOReturnNoMemory && moved == 0ULL) return st;
    if (st == kBufferHeld) {
        /* Completing it would free memory that the drive may still access. The request stays open for good. */
        klog("%s %s not completed: the drive was not stopped and owns its buffer\n", d.tag,
             is_write ? "write" : "read");
        return kIOReturnSuccess;
    }
    if (completion && completion->action) {
        completion->action(completion->target, completion->parameter, st, moved);
    }
    return kIOReturnSuccess;
}

} // namespace

bool register_block_classes(const BlockNames &names) noexcept {
    static bool s_ready = false;
    if (s_ready) return true;
    g_names = names;
    void *mod = mod_load_begin("com.apple.driver.FairPlayIOKit");
    s_ready = g_prov_meta.init(names.controller_class, &kpi_gMetaClass_IOService, kProvInstanceSize,
                               meta_alloc_null) &&
              g_blk_meta.init(names.device_class, &kpi_gMetaClass_IOBlockStorageDevice, kBlkInstanceSize,
                              meta_alloc_null);
    mod_load_end(mod);
    return s_ready;
}

bool register_block_device(const BlockNames &names) noexcept {
    if (!g_nvme || !g_nvme->online || !register_block_classes(names)) return false;
    NvmeDriver *drv = g_nvme;
    g_names = names;
    start_parallel(*drv);

    g_prov_vptr = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    g_blk_vptr = clone_vtable(kpi_vtable_IOBlockStorageDevice, kpi::kVtableSlotsIOBlockStorageDevice);
    g_prov_inst = kpi_IOMallocData(kProvInstanceSize);
    g_blk_inst = kpi_IOMallocData(kBlkInstanceSize);
    if (!g_prov_vptr || !g_blk_vptr || !g_prov_inst || !g_blk_inst) return false;

    mem_zero(g_prov_inst, kProvInstanceSize);
    set_vslot(g_prov_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_prov_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_prov_vptr, kpi::kSlotGetMetaClass, prov_getMetaClass);
    auto *prov = static_cast<IOService *>(g_prov_inst);
    kpi_IOService_ctor(prov, g_prov_meta.as_meta());
    install_vptr(prov, g_prov_vptr);
    kpi_OSMetaClass_instanceConstructed(g_prov_meta.as_meta());
    if (!kpi_IOService_init(prov, nullptr)) return false;
    kpi_IORegistryEntry_setName(prov, names.controller_class, nullptr);
    kpi_IORegistryEntry_setPropStr(prov, "Model", drv->info.model);
    kpi_IORegistryEntry_setPropStr(prov, "Serial Number", drv->info.serial);
    kpi_IORegistryEntry_setPropStr(prov, "Firmware Revision", drv->info.firmware);
    kpi_IORegistryEntry_setPropU64(prov, "PCIeLinkGen", drv->info.pcie_gen, 32u);
    kpi_IORegistryEntry_setPropU64(prov, "HMBPreferredPages", drv->info.hmpre_pages, 32u);
    kpi_IORegistryEntry_setPropU64(
        prov, "SMARTTemperatureC",
        drv->info.smart.temperature_k > 273u ? (drv->info.smart.temperature_k - 273u) : 0u, 32u);
    kpi_IORegistryEntry_setPropU64(prov, "SMARTPercentUsed", drv->info.smart.pct_used, 32u);

    mem_zero(g_blk_inst, kBlkInstanceSize);
    set_vslot(g_blk_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_blk_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_blk_vptr, kpi::kSlotGetMetaClass, blk_getMetaClass);
    set_vslot(g_blk_vptr, kpi::kSlotBlkDoEjectMedia, blk_doEjectMedia);
    set_vslot(g_blk_vptr, kpi::kSlotBlkDoFormatMedia, blk_doFormatMedia);
    set_vslot(g_blk_vptr, kpi::kSlotBlkDoGetFormatCapacities, blk_doGetFormatCapacities);
    set_vslot(g_blk_vptr, kpi::kSlotBlkDoLockUnlockMedia, blk_doLockUnlockMedia);
    set_vslot(g_blk_vptr, kpi::kSlotBlkDoSynchronizeCache, blk_doSynchronizeCache);
    set_vslot(g_blk_vptr, kpi::kSlotBlkGetVendorString, blk_getVendor);
    set_vslot(g_blk_vptr, kpi::kSlotBlkGetProductString, blk_getProduct);
    set_vslot(g_blk_vptr, kpi::kSlotBlkGetRevisionString, blk_getRevision);
    set_vslot(g_blk_vptr, kpi::kSlotBlkGetAdditionalInfo, blk_getInfo);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportBlockSize, blk_reportBlockSize);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportEjectability, blk_reportEjectability);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportLockability, blk_reportLockability);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportMaxValidBlock, blk_reportMaxValidBlock);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportMediaState, blk_reportMediaState);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportPollRequirements, blk_reportPollReqs);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportRemovability, blk_reportRemovability);
    set_vslot(g_blk_vptr, kpi::kSlotBlkReportWriteProtection, blk_reportWriteProtection);
    set_vslot(g_blk_vptr, kpi::kSlotBlkGetWriteCacheState, blk_getWriteCache);
    set_vslot(g_blk_vptr, kpi::kSlotBlkSetWriteCacheState, blk_setWriteCache);
    set_vslot(g_blk_vptr, kpi::kSlotBlkDoAsyncReadWrite, blk_doAsyncReadWrite);
    set_vslot(g_blk_vptr, kpi::kSlotBlkDoSynchronize, blk_doSynchronize);

    auto *blk = static_cast<IOService *>(g_blk_inst);
    kpi_IOBlockStorageDevice_ctor(blk, g_blk_meta.as_meta());
    install_vptr(blk, g_blk_vptr);
    kpi_OSMetaClass_instanceConstructed(g_blk_meta.as_meta());
    if (!kpi_IOBlockStorageDevice_init(blk, nullptr)) return false; /* see usb_storage_rp1.cpp */
    kpi_IORegistryEntry_setName(blk, names.device_class, nullptr);

    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(prov, resources)) return false;
    kpi_IOService_start(prov, resources);
    if (!kpi_IOService_attach(blk, prov)) return false;
    kpi_IOService_start(blk, prov);
    kpi_IOService_registerService(blk, 0u);
    return true;
}

} // namespace malum::nvme_core
