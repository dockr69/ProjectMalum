// SPDX-License-Identifier: MIT
#pragma once
/* What nvme_core.cpp logs about a command that was not answered as it should be: one short line each, no user
 * data and no buffer addresses. Free of kernel calls (tests/nvme_diag_driver.cpp).
 *
 * With d.coherent_dma the rings have one cacheable mapping and there is nothing to compare. Otherwise the driver
 * maps the rings and the PRP list uncached; the same pages also have a cached mapping, and the
 * drive's DMA may be coherent: it reads and writes what the caches hold. A difference between the two mappings
 * names a stale line (a completion the CPU did not see, or a command or PRP list the drive may have fetched
 * old). But reading through the cached mapping leaves lines that a later fetch of the drive would hit, so
 * only after_reset() does it, on a stopped controller, and drops them again before the rings are reused.
 *
 * Cached: (region) -> the cached address of that region's memory. Drop: (region) -> clean+invalidate all of
 * its cached mapping, with a DSB. Log: printf-like. */

#include <stdint.h>

namespace malum::nvme_diag {

namespace detail {

struct Entry {
    uint16_t status, cid;
};

template <typename Cqe> Entry read(const void *ring, uint32_t i) noexcept {
    const auto *cqe = static_cast<const volatile Cqe *>(ring) + i;
    const uint16_t status = cqe->status;
    return {status, cqe->cid};
}

inline bool differ(const void *a, const void *b, uint32_t words) noexcept {
    for (uint32_t i = 0; i < words; ++i)
        if (static_cast<const volatile uint32_t *>(a)[i] != static_cast<const volatile uint32_t *>(b)[i])
            return true;
    return false;
}

/* An I/O-queue Write (01h) or Read (02h): the commands with a block count and data pages. */
template <typename Queue, typename Sqe> bool moves_blocks(const Queue &q, const Sqe &cmd) noexcept {
    return q.qid != 0u && (cmd.opc == 1u || cmd.opc == 2u);
}

template <typename Sqe> uint64_t lba(const Sqe &cmd) noexcept {
    return (static_cast<uint64_t>(cmd.cdw11) << 32) | cmd.cdw10;
}

/* The last command of q in both mappings, and the PRP list entries it uses. */
template <typename Sqe, typename Driver, typename Queue, typename Cached, typename Log>
void compare_issued(const Driver &d, const Queue &q, Cached &&cached, Log &&log) noexcept {
    const uint32_t slot = (q.sq_tail + q.depth - 1u) % q.depth;
    const Sqe *issued = q.sq_dma.template as<const Sqe>() + slot;
    const bool sqe = differ(issued, static_cast<const Sqe *>(cached(q.sq_dma)) + slot, sizeof(Sqe) / 4u);
    bool list = false;
    if (moves_blocks(q, *issued)) {
        const uint64_t bytes = (issued->cdw12 + 1ULL) * d.info.sector_bytes + (issued->prp1 & 4095u);
        const uint32_t pages = static_cast<uint32_t>((bytes + 4095u) / 4096u);
        if (pages > 2u && pages <= 513u)
            list = differ(d.prp_list_dma.template as<const uint64_t>(), cached(d.prp_list_dma), (pages - 1u) * 2u);
    }
    log("%s  cached mapping: sqe %s, prp list %s\n", d.tag, sqe ? "DIFFERS" : "same", list ? "DIFFERS" : "same");
}

} // namespace detail

/* No completion within the timeout, before the reset. Looks again after 1 ms. */
template <typename Cqe, typename Driver, typename Queue, typename Sqe, typename Log, typename Delay>
void timeout(const Driver &d, const Queue &q, const Sqe &cmd, uint32_t waited_ms, uint32_t csts, Log &&log,
             Delay &&delay_us) noexcept {
    const void *ring = q.cq_dma.template as<const Cqe>();
    const detail::Entry first = detail::read<Cqe>(ring, q.cq_head);
    log("%s timeout q%u opc 0x%02x cid %u lba %llu n %u after %u ms: CSTS 0x%x sqt %u cqh %u ph %u\n", d.tag,
        q.qid, cmd.opc, cmd.cid, detail::lba(cmd), detail::moves_blocks(q, cmd) ? cmd.cdw12 + 1u : 0u, waited_ms,
        csts, q.sq_tail, q.cq_head, q.cq_phase);
    delay_us(1000u);
    const detail::Entry later = detail::read<Cqe>(ring, q.cq_head);
    log("%s  cqe st 0x%04x cid %u, 1 ms later st 0x%04x cid %u\n", d.tag, first.status, first.cid, later.status,
        later.cid);
}

/* After CC.EN=0, before the rings are cleared: the same completion entry and, if the controller stopped,
 * what the cached mapping holds for it, for the last command and for its PRP list. */
template <typename Cqe, typename Sqe, typename Driver, typename Queue, typename Cached, typename Drop,
          typename Log>
void after_reset(const Driver &d, const Queue &q, bool stopped, Cached &&cached, Drop &&drop, Log &&log) noexcept {
    const detail::Entry cqe = detail::read<Cqe>(q.cq_dma.template as<const Cqe>(), q.cq_head);
    const char *posted = (cqe.status & 1u) == q.cq_phase ? "posted" : "not posted";
    if (!stopped) {
        log("%s  CC.EN=0 did not take: cqe %s (st 0x%04x cid %u)\n", d.tag, posted, cqe.status, cqe.cid);
        return;
    }
    if (d.coherent_dma) {
        log("%s  after CC.EN=0: cqe %s (st 0x%04x cid %u)\n", d.tag, posted, cqe.status, cqe.cid);
        return;
    }
    const detail::Entry other = detail::read<Cqe>(cached(q.cq_dma), q.cq_head);
    log("%s  after CC.EN=0: cqe %s (st 0x%04x cid %u), cached st 0x%04x cid %u\n", d.tag, posted, cqe.status,
        cqe.cid, other.status, other.cid);
    detail::compare_issued<Sqe>(d, q, cached, log);
    drop(q.sq_dma);
    drop(q.cq_dma);
    drop(d.prp_list_dma);
}

/* An answer with an error status, or for another command than the one waited for. */
template <typename Driver, typename Queue, typename Sqe, typename Log>
void answer(const Driver &d, const Queue &q, const Sqe &cmd, uint16_t got_cid, uint16_t status, uint32_t csts,
            Log &&log) noexcept {
    log("%s answer q%u opc 0x%02x cid %u lba %llu n %u: got cid %u status 0x%x CSTS 0x%x\n", d.tag, q.qid,
        cmd.opc, cmd.cid, detail::lba(cmd), detail::moves_blocks(q, cmd) ? cmd.cdw12 + 1u : 0u, got_cid, status, csts);
}

/* Logs the current Autonomous Power State Transition (0Ch) and Host Memory Buffer (0Dh) features, and changes
 * neither. data: a 4 KiB page for the feature's data, as the CPU reads it. Submit: (sqe, dw0) -> answered.
 * A Controller Level Reset disables the buffer (NVMe 1.4, 5.21.2.4), so "on" would be the drive's fault. */
template <typename Sqe, typename Submit, typename Log>
void power_features(const char *tag, uint64_t data_dma, const void *data, Submit &&submit, Log &&log) noexcept {
    Sqe get{};
    get.opc = 0x0Au;
    get.prp1 = data_dma;
    get.cdw10 = 0x0Cu;
    uint32_t dw0 = 0u;
    if (submit(get, &dw0)) {
        /* 32 entries of 8 bytes, one per power state: ITPS in bits 7:3, idle time in ms in bits 31:8. */
        const auto *entry = static_cast<const volatile uint32_t *>(data);
        uint32_t set = 0u;
        for (uint32_t i = 0; i < 32u; ++i)
            set += entry[2u * i] != 0u ? 1u : 0u;
        const uint32_t first = entry[0];
        log("%s APST %s, %u transitions set, from state 0 to %u after %u ms\n", tag, (dw0 & 1u) ? "on" : "off",
            set, (first >> 3) & 0x1Fu, first >> 8);
    } else {
        log("%s APST not read\n", tag);
    }
    get.cdw10 = 0x0Du;
    if (submit(get, &dw0))
        log("%s HMB %s after our reset\n", tag, (dw0 & 1u) ? "on" : "off");
    else
        log("%s HMB not read\n", tag);
}

} // namespace malum::nvme_diag
