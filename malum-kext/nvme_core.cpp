/* NVMe 1.4+ controller core shared by the board bindings (nvme_bcm2712: Pi 5 PCIe1 behind the brcmstb RC;
 * nvme_q8b: the BAR0 the Q8B loader found through UEFI). Admin & I/O queues, Identify/SMART telemetry,
 * PRP1/PRP2/PRP-List 64-bit DMA with optional ARM64 cache maintenance, TRIM/DSM, Flush, CSTS.CFS/timeout
 * reset recovery, and macOS IOBlockStorageDevice registration. Completions are polled.
 */

#include "nvme_core.hpp"
#include "nvme_diag.hpp"
#include "quiesce_policy.hpp"
#include "request_memory.hpp"
#include "vma2_kpi.hpp"

namespace malum::nvme_core {

namespace {

/* NVMe Controller Registers (BAR0) */
inline constexpr uint32_t kRegCapLo = 0x0000u;
inline constexpr uint32_t kRegCapHi = 0x0004u;
inline constexpr uint32_t kRegVs = 0x0008u;
inline constexpr uint32_t kRegIntms = 0x000Cu;
inline constexpr uint32_t kRegCc = 0x0014u;
inline constexpr uint32_t kRegCsts = 0x001Cu;
inline constexpr uint32_t kRegAqa = 0x0024u;
inline constexpr uint32_t kRegAsqLo = 0x0028u;
inline constexpr uint32_t kRegAsqHi = 0x002Cu;
inline constexpr uint32_t kRegAcqLo = 0x0030u;
inline constexpr uint32_t kRegAcqHi = 0x0034u;
inline constexpr uint32_t kRegDoorbellBase = 0x1000u;

/* NVMe Opcodes */
inline constexpr uint8_t kAdminCreateIoSq = 0x01u;
inline constexpr uint8_t kAdminGetLogPage = 0x02u;
inline constexpr uint8_t kAdminCreateIoCq = 0x05u;
inline constexpr uint8_t kAdminIdentify = 0x06u;
inline constexpr uint8_t kAdminSetFeatures = 0x09u;

inline constexpr uint8_t kIoFlush = 0x00u;
inline constexpr uint8_t kIoWrite = 0x01u;
inline constexpr uint8_t kIoRead = 0x02u;
inline constexpr uint8_t kIoDsm = 0x09u;

inline constexpr uint32_t kAdminQDepth = 32u;
inline constexpr uint32_t kIoQDepth = 64u;
inline constexpr uint32_t kPrpPageSize = 4096u;
inline constexpr uint32_t kMaxPrpListEntries = 512u;
inline constexpr uint32_t kBlkInstanceSize = 0x400u;
inline constexpr uint32_t kProvInstanceSize = 0x200u;
/* kIOReturnNotResponding, inside the driver only: the drive may still access this request's buffer. */
inline constexpr IOReturn kBufferHeld = static_cast<IOReturn>(0xe00002edU);

struct alignas(64) NvmeSqe {
    uint8_t opc;
    uint8_t flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t rsvd2;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
};
static_assert(sizeof(NvmeSqe) == 64u, "NVMe SQE must be 64 bytes");

struct alignas(16) NvmeCqe {
    uint32_t dw0;
    uint32_t dw1;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
};
static_assert(sizeof(NvmeCqe) == 16u, "NVMe CQE must be 16 bytes");

struct NvmeDsmRange {
    uint32_t cattr;
    uint32_t nlb;
    uint64_t slba;
};
static_assert(sizeof(NvmeDsmRange) == 16u, "NVMe DSM range must be 16 bytes");

struct QueuePair {
    platform::UncachedDmaRegion sq_dma;
    platform::UncachedDmaRegion cq_dma;
    uint32_t depth;
    uint16_t qid;
    uint16_t sq_tail;
    uint16_t cq_head;
    uint16_t next_cid;
    uint8_t cq_phase;
};

struct NvmeDriver {
    bool online;
    bool needs_reset; /* a command timed out or completed out of order: queues are out of sync */
    bool may_write;   /* CSTS.RDY did not clear: the controller may still access what it was given */
    bool buffer_held; /* the last I/O command failed and may_write: its buffer must stay as it is */
    QueuePair *late_q; /* a command timed out on it: look for its completion again after the reset */
    IOLock *lock;
    MmioRegion bar0;
    platform::dma_addr_t (*to_dma)(platform::phys_addr_t) noexcept;
    bool cache_maintenance;
    const char *tag;
    void (*activity)() noexcept;
    uint32_t db_stride_bytes;
    uint32_t timeout_ms;
    QueuePair admin_q;
    QueuePair io_q;
    platform::UncachedDmaRegion scratch_dma;
    platform::UncachedDmaRegion prp_list_dma;
    ControllerInfo info;
    uint64_t read_ops;
    uint64_t write_ops;
    uint64_t trim_ops;
    uint64_t io_errors;
    uint32_t resets;
    uint32_t rtd3e_us; /* Identify Controller RTD3E: worst-case shutdown latency, 0 = not reported */
};

NvmeDriver *g_nvme = nullptr;
CustomMetaClass g_prov_meta{};
CustomMetaClass g_blk_meta{};
uint64_t *g_prov_vptr = nullptr;
uint64_t *g_blk_vptr = nullptr;
void *g_prov_inst = nullptr;
void *g_blk_inst = nullptr;
BlockNames g_names{};

inline void trim_ascii(char *dst, const uint8_t *src, size_t len) noexcept {
    size_t end = len;
    while (end > 0u && (src[end - 1u] == ' ' || src[end - 1u] == '\0'))
        --end;
    for (size_t i = 0; i < end; ++i) {
        const uint8_t ch = src[i];
        dst[i] = (ch >= 0x20u && ch <= 0x7Eu) ? static_cast<char>(ch) : ' ';
    }
    dst[end] = 0;
}

inline uint64_t read_le64(const uint8_t *p) noexcept {
    uint64_t v = 0ULL;
    for (uint32_t i = 0; i < 8u; ++i)
        v |= static_cast<uint64_t>(p[i]) << (i * 8u);
    return v;
}

inline uint32_t read_le32(const uint8_t *p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

inline uint16_t read_le16(const uint8_t *p) noexcept {
    return static_cast<uint16_t>(p[0]) | static_cast<uint16_t>(static_cast<uint16_t>(p[1]) << 8);
}

inline void ring_sq_doorbell(NvmeDriver &d, const QueuePair &q) noexcept {
    const uint32_t off = kRegDoorbellBase + static_cast<uint32_t>(2u * q.qid) * d.db_stride_bytes;
    d.bar0.wr32(off, q.sq_tail);
    platform::dsb_st();
}

inline void ring_cq_doorbell(NvmeDriver &d, const QueuePair &q) noexcept {
    const uint32_t off = kRegDoorbellBase + static_cast<uint32_t>(2u * q.qid + 1u) * d.db_stride_bytes;
    d.bar0.wr32(off, q.cq_head);
    platform::dsb_st();
}

void reset_queue_indices(QueuePair &q) noexcept {
    if (q.sq_dma.valid()) mem_zero(reinterpret_cast<void *>(q.sq_dma.uncached_va), q.sq_dma.size_bytes);
    if (q.cq_dma.valid()) mem_zero(reinterpret_cast<void *>(q.cq_dma.uncached_va), q.cq_dma.size_bytes);
    q.sq_tail = 0u;
    q.cq_head = 0u;
    q.next_cid = 1u;
    q.cq_phase = 1u;
    platform::dsb_sy();
}

bool init_queue_pair(QueuePair &q, uint16_t qid, uint32_t depth) noexcept {
    if (!q.sq_dma.alloc(depth * sizeof(NvmeSqe), 4096u)) return false;
    if (!q.cq_dma.alloc(depth * sizeof(NvmeCqe), 4096u)) {
        q.sq_dma.release();
        return false;
    }
    q.qid = qid;
    q.depth = depth;
    reset_queue_indices(q);
    return true;
}

void release_queue_pair(QueuePair &q) noexcept {
    q.sq_dma.release();
    q.cq_dma.release();
    q.depth = 0u;
}

void cleanup_driver(NvmeDriver *drv) noexcept {
    if (!drv) return;
    release_queue_pair(drv->io_q);
    release_queue_pair(drv->admin_q);
    drv->prp_list_dma.release();
    drv->scratch_dma.release();
    if (drv->lock) {
        kpi_IOLockFree(drv->lock);
        drv->lock = nullptr;
    }
    kpi_IOFreeData(drv, sizeof(NvmeDriver));
}

/* For nvme_diag.hpp, which describes a command that was not answered as it should be. */
constexpr auto kLog = [](const char *fmt, auto... args) noexcept { klog(fmt, args...); };
constexpr auto kCached = [](const platform::UncachedDmaRegion &r) noexcept -> const void * {
    return kpi_IOBufferMemoryDescriptor_getBytesNoCopy(r.desc);
};

void report_timeout(NvmeDriver &d, QueuePair &q, const NvmeSqe &cmd, uint64_t since_us) noexcept {
    const uint32_t waited_ms = static_cast<uint32_t>((now_usec() - since_us) / 1000ULL);
    nvme_diag::timeout<NvmeCqe>(d, q, cmd, waited_ms, d.bar0.rd32(kRegCsts), kCached, kLog,
                                [](uint32_t us) noexcept { kpi_IODelay(us); });
    d.late_q = &q;
}

void report_answer(NvmeDriver &d, QueuePair &q, const NvmeSqe &cmd, uint16_t cid, uint16_t status) noexcept {
    nvme_diag::answer(d, q, cmd, cid, status, d.bar0.rd32(kRegCsts), kCached, kLog);
}

void report_after_reset(NvmeDriver &d) noexcept {
    if (d.late_q) nvme_diag::after_reset<NvmeCqe>(d, *d.late_q, kCached, kLog);
    d.late_q = nullptr;
}

bool submit_sync_cmd(NvmeDriver &d, QueuePair &q, NvmeSqe cmd, uint64_t timeout_us,
                     uint32_t *dw0_out = nullptr) noexcept {
    auto *sq = q.sq_dma.as<volatile NvmeSqe>();
    auto *cq = q.cq_dma.as<volatile NvmeCqe>();
    const uint16_t cid = q.next_cid++;
    if (q.next_cid == 0u) q.next_cid = 1u;
    cmd.cid = cid;

    const uint16_t slot = q.sq_tail;
    mem_copy(const_cast<NvmeSqe *>(&sq[slot]), &cmd, sizeof(NvmeSqe));
    platform::dsb_st();

    q.sq_tail = static_cast<uint16_t>((q.sq_tail + 1u) % q.depth);
    const uint64_t since_us = now_usec();
    ring_sq_doorbell(d, q);

    const bool got_cqe = platform::wait_us_until(timeout_us, 1u, [&]() noexcept {
        platform::dsb_ld();
        return (cq[q.cq_head].status & 1u) == q.cq_phase;
    });
    if (!got_cqe) {
        /* The command is still outstanding: its late CQE would be consumed by the next command,
         * leaving every later completion off by one. Only a controller reset resynchronizes. */
        ++d.io_errors;
        d.needs_reset = true;
        report_timeout(d, q, cmd, since_us);
        if (&q == &d.admin_q) {
            /* The admin queues and their completions travel by DMA: a blocked SMMU looks exactly like this */
            klog("%s admin command 0x%02x timed out after %u ms (DMA blocked?)\n", d.tag, cmd.opc,
                 static_cast<uint32_t>(timeout_us / 1000u));
        }
        return false;
    }
    /* Order the phase bit before the rest of the entry and before the data the command returned. */
    platform::dsb_ld();

    const uint32_t dw0 = cq[q.cq_head].dw0;
    const uint16_t cqe_cid = cq[q.cq_head].cid;
    const uint16_t status_code = static_cast<uint16_t>(cq[q.cq_head].status >> 1);

    q.cq_head = static_cast<uint16_t>(q.cq_head + 1u);
    if (q.cq_head >= q.depth) {
        q.cq_head = 0u;
        q.cq_phase ^= 1u;
    }
    ring_cq_doorbell(d, q);

    if (dw0_out) *dw0_out = dw0;
    if (cqe_cid != cid) d.needs_reset = true;
    if (cqe_cid != cid || status_code != 0u) {
        ++d.io_errors;
        report_answer(d, q, cmd, cqe_cid, status_code);
        return false;
    }
    return true;
}

bool wait_csts_ready(NvmeDriver &d, bool expect_ready) noexcept {
    const uint64_t wait_us = static_cast<uint64_t>(d.timeout_ms) * 1000ULL;
    return platform::wait_us_until(wait_us, 100u, [&]() noexcept {
        const uint32_t csts = d.bar0.rd32(kRegCsts);
        if (expect_ready && (csts & (1u << 1))) return false; /* CSTS.CFS */
        return ((csts & 1u) != 0u) == expect_ready;
    });
}

/* Controller reset. True once CSTS.RDY = 0: it has dropped its queues and writes no host memory any more. */
bool stop_controller(NvmeDriver &d) noexcept {
    d.bar0.wr32(kRegCc, 0u);
    d.may_write = !wait_csts_ready(d, false);
    if (d.may_write) klog("%s CSTS.RDY still set %u ms after CC.EN=0\n", d.tag, d.timeout_ms);
    report_after_reset(d); /* before the rings are cleared */
    return !d.may_write;
}

/* For a start that failed: frees the driver, unless the controller still has access to its rings. */
void discard_driver(NvmeDriver *drv) noexcept {
    if (!stop_controller(*drv)) {
        klog("%s the controller cannot be stopped, keeping its memory\n", drv->tag);
        return;
    }
    cleanup_driver(drv);
}

bool enable_controller_and_create_ioq(NvmeDriver &d) noexcept {
    d.bar0.wr32(kRegIntms, 0xFFFFFFFFu);
    if (!stop_controller(d)) return false;

    reset_queue_indices(d.admin_q);
    const uint64_t asq_dma = d.to_dma(d.admin_q.sq_dma.phys);
    const uint64_t acq_dma = d.to_dma(d.admin_q.cq_dma.phys);
    d.bar0.wr32(kRegAqa, (kAdminQDepth - 1u) | ((kAdminQDepth - 1u) << 16));
    d.bar0.wr32(kRegAsqLo, static_cast<uint32_t>(asq_dma));
    d.bar0.wr32(kRegAsqHi, static_cast<uint32_t>(asq_dma >> 32));
    d.bar0.wr32(kRegAcqLo, static_cast<uint32_t>(acq_dma));
    d.bar0.wr32(kRegAcqHi, static_cast<uint32_t>(acq_dma >> 32));
    platform::dsb_st();
    d.bar0.wr32(kRegCc, 1u | (6u << 16) | (4u << 20));
    if (!wait_csts_ready(d, true)) {
        klog("%s CSTS.RDY not set (or CFS) %u ms after CC.EN=1\n", d.tag, d.timeout_ms);
        return false;
    }

    NvmeSqe set_nq{};
    set_nq.opc = kAdminSetFeatures;
    set_nq.cdw10 = 0x07u;
    set_nq.cdw11 = 0u;
    if (!submit_sync_cmd(d, d.admin_q, set_nq, 1000000ULL)) return false;

    reset_queue_indices(d.io_q);
    NvmeSqe mk_cq{};
    mk_cq.opc = kAdminCreateIoCq;
    mk_cq.prp1 = d.to_dma(d.io_q.cq_dma.phys);
    mk_cq.cdw10 = 1u | ((kIoQDepth - 1u) << 16);
    mk_cq.cdw11 = 1u;
    if (!submit_sync_cmd(d, d.admin_q, mk_cq, 1000000ULL)) return false;

    NvmeSqe mk_sq{};
    mk_sq.opc = kAdminCreateIoSq;
    mk_sq.prp1 = d.to_dma(d.io_q.sq_dma.phys);
    mk_sq.cdw10 = 1u | ((kIoQDepth - 1u) << 16);
    mk_sq.cdw11 = 1u | (1u << 16);
    if (!submit_sync_cmd(d, d.admin_q, mk_sq, 1000000ULL)) return false;
    d.needs_reset = false;
    return true;
}

bool nvme_recover_controller_locked(NvmeDriver &d) noexcept {
    ++d.resets;
    klog("%s Controller timeout/CFS detected; executing reset recovery #%u\n", d.tag, d.resets);
    const bool ok = enable_controller_and_create_ioq(d);
    if (!ok) {
        d.online = false;
        d.info.online = false;
        klog("%s Controller reset recovery failed; marking offline\n", d.tag);
    }
    return ok;
}

/* Before anything the drive reads is rewritten (SQ, PRP list, scratch page): does a reset that is due, and is
 * false if the drive is offline or was not stopped, so that an earlier command may still own them. */
bool ready_for_io_locked(NvmeDriver &d) noexcept {
    if (d.online && d.needs_reset) (void)nvme_recover_controller_locked(d);
    return d.online && !d.may_write;
}

/* Run one I/O-queue command; if it leaves the queues out of sync (timeout, stray CQE, CFS),
 * reset the controller so later commands work. The failed command itself is never replayed. */
bool submit_io_cmd_locked(NvmeDriver &d, const NvmeSqe &cmd, uint64_t timeout_us) noexcept {
    d.buffer_held = false;
    if (!ready_for_io_locked(d)) return false;
    const bool ok = submit_sync_cmd(d, d.io_q, cmd, timeout_us);
    if (!ok && (d.needs_reset || (d.bar0.rd32(kRegCsts) & (1u << 1)) != 0u)) {
        (void)nvme_recover_controller_locked(d);
        d.buffer_held = !ok && d.may_write;
    }
    return ok;
}

bool nvme_identify_and_smart(NvmeDriver &d) noexcept {
    NvmeSqe id_ctrl{};
    id_ctrl.opc = kAdminIdentify;
    id_ctrl.prp1 = d.to_dma(d.scratch_dma.phys);
    id_ctrl.cdw10 = 1u;
    if (!submit_sync_cmd(d, d.admin_q, id_ctrl, 2000000ULL)) return false;

    const auto *ctrl = d.scratch_dma.as<const uint8_t>();
    trim_ascii(d.info.serial, ctrl + 4u, 20u);
    trim_ascii(d.info.model, ctrl + 24u, 40u);
    trim_ascii(d.info.firmware, ctrl + 64u, 8u);
    if (d.info.vendor_id == 0u) d.info.vendor_id = read_le16(ctrl + 0u); /* VID: the PCI vendor ID */
    const uint8_t mdts = ctrl[77u];
    d.info.hmpre_pages = read_le32(ctrl + 272u);
    d.info.hmmin_pages = read_le32(ctrl + 276u);
    d.rtd3e_us = read_le32(ctrl + quiesce::kNvmeIdRtd3eOffset);
    const uint16_t oncs = read_le16(ctrl + 520u);
    const uint8_t vwc = ctrl[525u];
    d.info.supports_trim = (oncs & (1u << 2)) != 0u;
    d.info.supports_vwc = (vwc & 1u) != 0u;
    const uint32_t mdts_bytes = (mdts > 0u && mdts < 12u) ? (kPrpPageSize << mdts) : (256u * 1024u);
    d.info.max_transfer_bytes =
        mdts_bytes > (kMaxPrpListEntries * kPrpPageSize) ? (kMaxPrpListEntries * kPrpPageSize) : mdts_bytes;

    NvmeSqe id_ns{};
    id_ns.opc = kAdminIdentify;
    id_ns.nsid = 1u;
    id_ns.prp1 = d.to_dma(d.scratch_dma.phys);
    id_ns.cdw10 = 0u;
    if (!submit_sync_cmd(d, d.admin_q, id_ns, 2000000ULL)) return false;

    const auto *ns = d.scratch_dma.as<const uint8_t>();
    d.info.total_blocks = read_le64(ns + 0u);
    const uint8_t flbas = ns[26u] & 0x0Fu;
    const uint32_t lbaf = read_le32(ns + 128u + static_cast<size_t>(flbas) * 4u);
    const uint8_t lbads = static_cast<uint8_t>((lbaf >> 16) & 0xFFu);
    if (lbads < 9u || lbads > 16u || d.info.total_blocks == 0ULL) return false;
    d.info.sector_bytes = 1u << lbads;

    NvmeSqe smart_cmd{};
    smart_cmd.opc = kAdminGetLogPage;
    smart_cmd.nsid = 0xFFFFFFFFu;
    smart_cmd.prp1 = d.to_dma(d.scratch_dma.phys);
    smart_cmd.cdw10 = 0x02u | (127u << 16);
    if (submit_sync_cmd(d, d.admin_q, smart_cmd, 1000000ULL)) {
        const auto *sm = d.scratch_dma.as<const uint8_t>();
        d.info.smart.valid = true;
        d.info.smart.critical_warning = sm[0u];
        d.info.smart.temperature_k = read_le16(sm + 1u);
        d.info.smart.avail_spare = sm[3u];
        d.info.smart.avail_spare_thresh = sm[4u];
        d.info.smart.pct_used = sm[5u];
        d.info.smart.data_units_read = read_le64(sm + 32u);
        d.info.smart.data_units_written = read_le64(sm + 48u);
        d.info.smart.power_cycles = read_le64(sm + 112u);
        d.info.smart.power_on_hours = read_le64(sm + 128u);
        d.info.smart.media_errors = read_le64(sm + 160u);
    }
    return true;
}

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

/* kIOReturnNoMemory: the CPU's caches cannot be kept right for this memory; it has to go through a buffer. */
IOReturn nvme_rw_chunk_locked(NvmeDriver &d, IOMemoryDescriptor *md, uint64_t md_offset, uint64_t lba,
                          uint32_t nblocks, bool is_write) noexcept {
    if (nblocks == 0u || lba >= d.info.total_blocks || nblocks > (d.info.total_blocks - lba)) return kIOReturnIOError;
    const uint64_t total_bytes = static_cast<uint64_t>(nblocks) * d.info.sector_bytes;
    if (total_bytes > d.info.max_transfer_bytes) return kIOReturnIOError;
    if (!ready_for_io_locked(d)) return kIOReturnIOError; /* this request may have waited for the lock */

    /* Flush dirty CPU lines before DMA WRITE (or evict stale lines before DMA READ) */
    if (!cache_sync_md_slice(d, md, md_offset, total_bytes)) return kIOReturnNoMemory;

    auto *prp_list = d.prp_list_dma.as<volatile uint64_t>();
    uint64_t prp1 = 0ULL;
    uint64_t prp2 = 0ULL;
    uint32_t list_count = 0u;
    uint64_t done = 0ULL;

    while (done < total_bytes) {
        uint64_t seg_len = 0ULL;
        const uint64_t pa = request_memory::segment(md, md_offset + done, &seg_len);
        if (pa == 0ULL || seg_len == 0ULL) return kIOReturnIOError;

        uint64_t rem_seg = seg_len;
        uint64_t cur_pa = pa;
        while (rem_seg > 0ULL && done < total_bytes) {
            const uint64_t page_off = cur_pa & (kPrpPageSize - 1u);
            uint64_t chunk = kPrpPageSize - page_off;
            if (chunk > rem_seg) chunk = rem_seg;
            if (chunk > (total_bytes - done)) chunk = total_bytes - done;
            /* PRP entries describe whole pages: every chunk but the last must end on a page
             * boundary, or the controller would read/write past it into the wrong memory. */
            if (done + chunk < total_bytes && ((cur_pa + chunk) & (kPrpPageSize - 1u)) != 0ULL) return kIOReturnIOError;

            const uint64_t dma_addr = d.to_dma(cur_pa);
            if (done == 0ULL) {
                prp1 = dma_addr;
            } else {
                if (page_off != 0ULL) return kIOReturnIOError;
                if (list_count >= kMaxPrpListEntries) return kIOReturnIOError;
                prp_list[list_count++] = dma_addr;
            }
            cur_pa += chunk;
            rem_seg -= chunk;
            done += chunk;
        }
    }

    if (list_count == 1u) {
        prp2 = prp_list[0];
    } else if (list_count > 1u) {
        platform::dsb_st();
        prp2 = d.to_dma(d.prp_list_dma.phys);
    }

    NvmeSqe io{};
    io.opc = is_write ? kIoWrite : kIoRead;
    io.nsid = 1u;
    io.prp1 = prp1;
    io.prp2 = prp2;
    io.cdw10 = static_cast<uint32_t>(lba & 0xFFFFFFFFULL);
    io.cdw11 = static_cast<uint32_t>(lba >> 32);
    io.cdw12 = nblocks - 1u;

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
    platform::ScopedIoLock guard(g_nvme->lock);
    NvmeSqe fl{};
    fl.opc = kIoFlush;
    fl.nsid = 1u;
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

/* Reads or writes the request from byte 'moved' on, straight from or into buffer. moved: what is done by the end. */
IOReturn direct_rw(NvmeDriver &d, IOMemoryDescriptor *buffer, uint64_t block, uint64_t nblks, bool is_write,
                   uint64_t &moved) noexcept {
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

bool is_online() noexcept {
    return g_nvme != nullptr && g_nvme->online;
}

bool shutdown_notify(uint32_t max_ms) noexcept {
    if (!g_nvme) return false;
    NvmeDriver &d = *g_nvme;
    platform::ScopedIoLock guard(d.lock);
    if (!d.online) return false;
    d.online = false;
    d.info.online = false;
    const uint32_t csts = d.bar0.rd32(kRegCsts);
    if (csts == 0xFFFFFFFFu || (csts & 1u) == 0u) {
        klog("%s shutdown: controller not ready (CSTS=0x%08x), no notification\n", d.tag, csts);
        return false;
    }
    uint32_t limit_ms = quiesce::nvme_shutdown_timeout_ms(d.rtd3e_us);
    if (max_ms != 0u && limit_ms > max_ms) limit_ms = max_ms;
    const uint64_t t0 = now_usec();
    d.bar0.wr32(kRegCc, quiesce::nvme_cc_with_shutdown(d.bar0.rd32(kRegCc)));
    platform::dsb_sy();
    const bool done = platform::wait_us_until(uint64_t(limit_ms) * 1000ULL, 1000u, [&]() noexcept {
        return quiesce::nvme_shutdown_complete(d.bar0.rd32(kRegCsts));
    });
    klog("%s shutdown notification %s in %u ms (CSTS=0x%08x RTD3E=%u us limit=%u ms)\n", d.tag,
         done ? "complete" : "TIMED OUT", static_cast<uint32_t>((now_usec() - t0) / 1000ULL), d.bar0.rd32(kRegCsts),
         d.rtd3e_us, limit_ms);
    return done;
}

void query_info(ControllerInfo &out) noexcept {
    if (!g_nvme) {
        mem_zero(&out, sizeof(out));
        return;
    }
    mem_copy(&out, &g_nvme->info, sizeof(out));
}

bool trim_range(uint64_t start_lba, uint32_t block_count) noexcept {
    if (!g_nvme || !g_nvme->online || !g_nvme->info.supports_trim || block_count == 0u) return false;
    if (start_lba >= g_nvme->info.total_blocks || block_count > (g_nvme->info.total_blocks - start_lba)) {
        return false;
    }
    platform::ScopedIoLock guard(g_nvme->lock);
    if (!ready_for_io_locked(*g_nvme)) return false;
    auto *rng = g_nvme->scratch_dma.as<NvmeDsmRange>();
    rng->cattr = 0u;
    rng->nlb = block_count;
    rng->slba = start_lba;
    platform::dsb_st();

    NvmeSqe dsm{};
    dsm.opc = kIoDsm;
    dsm.nsid = 1u;
    dsm.prp1 = g_nvme->to_dma(g_nvme->scratch_dma.phys);
    dsm.cdw10 = 0u;
    dsm.cdw11 = (1u << 2);
    const bool ok = submit_io_cmd_locked(*g_nvme, dsm, 5000000ULL);
    if (ok) ++g_nvme->trim_ops;
    return ok;
}

bool start(const Hw &hw, const Identity &id) noexcept {
    if (g_nvme) return g_nvme->online;
    auto *drv = static_cast<NvmeDriver *>(kpi_IOMallocData(sizeof(NvmeDriver)));
    if (!drv) return false;
    mem_zero(drv, sizeof(NvmeDriver));
    drv->lock = kpi_IOLockAlloc();
    drv->bar0 = hw.bar0;
    drv->to_dma = hw.to_dma;
    drv->cache_maintenance = hw.cache_maintenance;
    drv->tag = hw.tag;
    drv->activity = hw.activity;
    drv->info.pcie_gen = id.pcie_gen;
    drv->info.pcie_width = id.pcie_width;
    drv->info.vendor_id = id.vendor_id;
    drv->info.device_id = id.device_id;

    if (!drv->lock || !drv->bar0.valid() || !drv->scratch_dma.alloc(4096u, 4096u) ||
        !drv->prp_list_dma.alloc(kMaxPrpListEntries * sizeof(uint64_t), 4096u) ||
        !init_queue_pair(drv->admin_q, 0u, kAdminQDepth) || !init_queue_pair(drv->io_q, 1u, kIoQDepth)) {
        klog("%s Failed to allocate the DMA rings (or BAR0 is not mapped)\n", hw.tag);
        cleanup_driver(drv);
        return false;
    }

    const uint64_t cap = static_cast<uint64_t>(drv->bar0.rd32(kRegCapLo)) |
                         (static_cast<uint64_t>(drv->bar0.rd32(kRegCapHi)) << 32);
    drv->info.nvme_version = drv->bar0.rd32(kRegVs);
    drv->db_stride_bytes = 4u << ((cap >> 32) & 0xFu);
    const uint32_t to_500ms = static_cast<uint32_t>((cap >> 24) & 0xFFu);
    drv->timeout_ms = (to_500ms ? to_500ms : 10u) * 500u;

    /* Firmware that booted from the SSD (edk2 NvmExpressDxe, Pi 5 EEPROM) leaves it enabled with its own
     * queues; enable_controller_and_create_ioq clears CC.EN and waits for CSTS.RDY = 0 within CAP.TO. */
    if (drv->bar0.rd32(kRegCc) & 1u) klog("%s controller was enabled by firmware; reset\n", hw.tag);
    if (!enable_controller_and_create_ioq(*drv) || !nvme_identify_and_smart(*drv)) {
        klog("%s NVMe controller init/Identify failed\n", hw.tag);
        discard_driver(drv);
        return false;
    }

    nvme_diag::power_features<NvmeSqe>(
        drv->tag, drv->to_dma(drv->scratch_dma.phys), drv->scratch_dma.as<const void>(),
        [drv](const NvmeSqe &c, uint32_t *dw0) noexcept { return submit_sync_cmd(*drv, drv->admin_q, c, 1000000ULL, dw0); },
        kLog);

    drv->online = true;
    drv->info.online = true;
    g_nvme = drv;

    klog("%s Online! %04x:%04x '%s' fw=%s %llu blks x %uB (%llu MiB) TRIM=%u HMB=%u SMART=%u temp=%uC\n",
         hw.tag, drv->info.vendor_id, drv->info.device_id, drv->info.model, drv->info.firmware,
         drv->info.total_blocks, drv->info.sector_bytes,
         (drv->info.total_blocks * drv->info.sector_bytes) >> 20, drv->info.supports_trim ? 1u : 0u,
         drv->info.hmpre_pages, drv->info.smart.valid ? 1u : 0u,
         drv->info.smart.temperature_k > 273u ? (drv->info.smart.temperature_k - 273u) : 0u);
    return true;
}

bool read_block(uint64_t lba, uint8_t *out, uint32_t out_bytes) noexcept {
    if (!g_nvme || !g_nvme->online || !out || g_nvme->info.sector_bytes > g_nvme->scratch_dma.size_bytes ||
        lba >= g_nvme->info.total_blocks) {
        return false;
    }
    platform::ScopedIoLock guard(g_nvme->lock);
    NvmeSqe rd{};
    rd.opc = kIoRead;
    rd.nsid = 1u;
    rd.prp1 = g_nvme->to_dma(g_nvme->scratch_dma.phys);
    rd.cdw10 = static_cast<uint32_t>(lba & 0xFFFFFFFFULL);
    rd.cdw11 = static_cast<uint32_t>(lba >> 32);
    if (!submit_io_cmd_locked(*g_nvme, rd, 5000000ULL)) return false;
    ++g_nvme->read_ops;
    mem_copy(out, g_nvme->scratch_dma.as<const uint8_t>(),
             out_bytes < g_nvme->info.sector_bytes ? out_bytes : g_nvme->info.sector_bytes);
    return true;
}

#ifdef MALUM_Q8B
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
#endif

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
