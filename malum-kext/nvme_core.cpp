/* NVMe 1.4+ controller core for the board bindings without a driver of their own (nvme_q8b: the BAR0 the Q8B
 * loader found through UEFI). Admin & I/O queues, Identify/SMART telemetry, TRIM/DSM, CSTS.CFS/timeout reset
 * recovery and shutdown. The block device and its data path are in nvme_block.cpp. Completions are polled.
 */

#include "nvme_core_internal.hpp"
#include "nvme_diag.hpp"
#include "nvme_diag_kernel.hpp"
#include "quiesce_policy.hpp"
#include "vma2_kpi.hpp"

namespace malum::nvme_core {

NvmeDriver *g_nvme = nullptr;

namespace {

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

void reset_queue_indices(QueuePair &q) noexcept {
    if (q.sq_dma.valid()) mem_zero(q.sq_dma.as<void>(), q.sq_dma.size_bytes);
    if (q.cq_dma.valid()) mem_zero(q.cq_dma.as<void>(), q.cq_dma.size_bytes);
    q.sq_tail = 0u;
    q.cq_head = 0u;
    q.next_cid = 1u;
    q.cq_phase = 1u;
    platform::dsb_sy();
}

bool init_queue_pair(QueuePair &q, uint16_t qid, uint32_t depth, bool coherent) noexcept {
    if (!q.sq_dma.alloc(depth * sizeof(NvmeSqe), 4096u, coherent)) return false;
    if (!q.cq_dma.alloc(depth * sizeof(NvmeCqe), 4096u, coherent)) {
        q.sq_dma.release();
        return false;
    }
    q.qid = qid;
    q.depth = depth;
    reset_queue_indices(q);
    return true;
}

} // namespace

void ring_cq_doorbell(NvmeDriver &d, const QueuePair &q) noexcept {
    const uint32_t off = kRegDoorbellBase + static_cast<uint32_t>(2u * q.qid + 1u) * d.db_stride_bytes;
    d.bar0.wr32(off, q.cq_head);
    platform::dsb_st();
}

void put_command(NvmeDriver &d, QueuePair &q, const NvmeSqe &cmd) noexcept {
    mem_copy(const_cast<NvmeSqe *>(&q.sq_dma.as<volatile NvmeSqe>()[q.sq_tail]), &cmd, sizeof(NvmeSqe));
    platform::dsb_st();
    q.sq_tail = static_cast<uint16_t>((q.sq_tail + 1u) % q.depth);
    ring_sq_doorbell(d, q);
}

/* Everything the drive is pointed at. */
bool alloc_memory(NvmeDriver &d) noexcept {
    return d.scratch_dma.alloc(4096u, 4096u, d.coherent_dma) &&
           d.prp_list_dma.alloc(kMaxPrpListEntries * sizeof(uint64_t), 4096u, d.coherent_dma) &&
           init_queue_pair(d.admin_q, 0u, kAdminQDepth, d.coherent_dma) &&
           init_queue_pair(d.io_q, 1u, kIoQDepth, d.coherent_dma);
}

namespace {

void release_queue_pair(QueuePair &q) noexcept {
    q.sq_dma.release();
    q.cq_dma.release();
    q.depth = 0u;
}

} // namespace

void release_memory(NvmeDriver &d) noexcept {
    release_queue_pair(d.io_q);
    release_queue_pair(d.admin_q);
    d.prp_list_dma.release();
    d.scratch_dma.release();
}

namespace {

void cleanup_driver(NvmeDriver *drv) noexcept {
    if (!drv) return;
    release_memory(*drv);
    if (drv->lock) {
        kpi_IOLockFree(drv->lock);
        drv->lock = nullptr;
    }
    kpi_IOFreeData(drv, sizeof(NvmeDriver));
}

/* A command that was not answered as it should be: nvme_diag.hpp says what is logged. */
using nvme_diag::kLog;

void report_timeout(NvmeDriver &d, QueuePair &q, const NvmeSqe &cmd, uint64_t since_us) noexcept {
    const uint32_t waited_ms = static_cast<uint32_t>((now_usec() - since_us) / 1000ULL);
    nvme_diag::timeout<NvmeCqe>(d, q, cmd, waited_ms, d.bar0.rd32(kRegCsts), kLog,
                                [](uint32_t us) noexcept { kpi_IODelay(us); });
    d.late_q = &q;
}

void report_answer(NvmeDriver &d, QueuePair &q, const NvmeSqe &cmd, uint16_t cid, uint16_t status) noexcept {
    nvme_diag::answer(d, q, cmd, cid, status, d.bar0.rd32(kRegCsts), kLog);
    if (cid != cmd.cid) d.late_q = &q; /* a reset follows: look again then */
}

void report_after_reset(NvmeDriver &d) noexcept {
    if (d.late_q)
        nvme_diag::after_reset<NvmeCqe, NvmeSqe>(d, *d.late_q, !d.may_write, nvme_diag::kCached, nvme_diag::kDrop, kLog);
    d.late_q = nullptr;
}

} // namespace

bool submit_sync_cmd(NvmeDriver &d, QueuePair &q, NvmeSqe cmd, uint64_t timeout_us,
                     uint32_t *dw0_out) noexcept {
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
    platform::dsb_ld(); /* the entry is read before the drive may write its slot again */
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

namespace {

bool wait_csts_ready(NvmeDriver &d, bool expect_ready) noexcept {
    const uint64_t wait_us = static_cast<uint64_t>(d.timeout_ms) * 1000ULL;
    return platform::wait_us_until(wait_us, 100u, [&]() noexcept {
        const uint32_t csts = d.bar0.rd32(kRegCsts);
        if (expect_ready && (csts & (1u << 1))) return false; /* CSTS.CFS */
        return ((csts & 1u) != 0u) == expect_ready;
    });
}

} // namespace

/* Controller reset. True once CSTS.RDY = 0: it has dropped its queues and writes no host memory any more. */
bool stop_controller(NvmeDriver &d) noexcept {
    d.bar0.wr32(kRegCc, 0u);
    d.may_write = !wait_csts_ready(d, false);
    if (d.may_write) klog("%s CSTS.RDY still set %u ms after CC.EN=0\n", d.tag, d.timeout_ms);
    report_after_reset(d); /* before the rings are cleared */
    return !d.may_write;
}

namespace {

/* For a start that failed: frees the driver, unless the controller still has access to its rings. */
void discard_driver(NvmeDriver *drv) noexcept {
    if (!stop_controller(*drv)) {
        klog("%s the controller cannot be stopped, keeping its memory\n", drv->tag);
        return;
    }
    cleanup_driver(drv);
}

} // namespace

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

/* The way back from cacheable memory: a controller reset, then uncached rings, PRP list and scratch page, and
 * cache maintenance on the request buffers. False: the controller did not stop (it keeps the old memory) or did
 * not come back. */
bool fall_back_to_uncached(NvmeDriver &d) noexcept {
    klog("%s coherent DMA not usable: falling back to uncached rings and cache maintenance\n", d.tag);
    if (!stop_controller(d)) return false;
    release_memory(d);
    d.coherent_dma = false;
    d.cache_maintenance = true;
    d.needs_reset = false;
    return alloc_memory(d) && enable_controller_and_create_ioq(d);
}

namespace {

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

} // namespace

bool is_online() noexcept {
    return g_nvme != nullptr && g_nvme->online;
}

bool shutdown_notify(uint32_t max_ms) noexcept {
    if (!g_nvme) return false;
    NvmeDriver &d = *g_nvme;
    {
        platform::ScopedIoLock guard(d.lock);
        if (!d.online) return false;
        d.online = false; /* no new commands; those in flight end first */
        d.info.online = false;
    }
    const uint32_t drain_ms = max_ms != 0u && max_ms < 2000u ? max_ms : 2000u;
    if (d.parallel && !parallel_drain(d, drain_ms * 1000ULL))
        klog("%s shutdown: commands still in flight after %u ms\n", d.tag, drain_ms);
    platform::ScopedIoLock guard(d.lock);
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
    if (g_nvme->parallel) {
        const NvmeDsmRange range{0u, block_count, start_lba};
        NvmeSqe cmd{};
        cmd.opc = kIoDsm;
        cmd.nsid = 1u;
        cmd.cdw11 = 1u << 2;
        const bool done = parallel_command(*g_nvme, cmd, &range, nullptr, sizeof(range));
        if (done) __atomic_add_fetch(&g_nvme->trim_ops, 1ULL, __ATOMIC_RELAXED);
        return done;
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
    drv->coherent_dma = hw.coherent_dma;
    drv->tag = hw.tag;
    drv->activity = hw.activity;
    drv->info.pcie_gen = id.pcie_gen;
    drv->info.pcie_width = id.pcie_width;
    drv->info.vendor_id = id.vendor_id;
    drv->info.device_id = id.device_id;

    if (!drv->lock || !drv->bar0.valid() || !alloc_memory(*drv)) {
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
    klog("%s rings, PRP list and scratch page: %s\n", hw.tag,
         drv->coherent_dma ? "cacheable (coherent DMA)" : "uncached");
    bool up = enable_controller_and_create_ioq(*drv) && nvme_identify_and_smart(*drv);
    if (!up && drv->coherent_dma) up = fall_back_to_uncached(*drv) && nvme_identify_and_smart(*drv);
    if (!up) {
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
    NvmeSqe rd{};
    rd.opc = kIoRead;
    rd.nsid = 1u;
    rd.cdw10 = static_cast<uint32_t>(lba & 0xFFFFFFFFULL);
    rd.cdw11 = static_cast<uint32_t>(lba >> 32);
    if (g_nvme->parallel) {
        /* the slot's page takes the whole block, the caller only what it asked for */
        uint8_t *whole = static_cast<uint8_t *>(kpi_IOMallocData(g_nvme->info.sector_bytes));
        const bool ok = whole && parallel_command(*g_nvme, rd, nullptr, whole, g_nvme->info.sector_bytes);
        if (ok) mem_copy(out, whole, out_bytes < g_nvme->info.sector_bytes ? out_bytes : g_nvme->info.sector_bytes);
        if (whole) kpi_IOFreeData(whole, g_nvme->info.sector_bytes);
        return ok;
    }
    platform::ScopedIoLock guard(g_nvme->lock);
    rd.prp1 = g_nvme->to_dma(g_nvme->scratch_dma.phys);
    if (!submit_io_cmd_locked(*g_nvme, rd, 5000000ULL)) return false;
    ++g_nvme->read_ops;
    mem_copy(out, g_nvme->scratch_dma.as<const uint8_t>(),
             out_bytes < g_nvme->info.sector_bytes ? out_bytes : g_nvme->info.sector_bytes);
    return true;
}

} // namespace malum::nvme_core
