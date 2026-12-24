/* See mt7925_dma.hpp. */
#include "mt7925_dma.hpp"

namespace malum::mt7925 {

namespace {

constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint32_t kResetHoldUs = 50000, kResetTries = 500, kIdleTries = 100;
constexpr uint32_t kShortPolls = 100, kShortPollUs = 10, kLongPollUs = 1000, kTxTimeoutUs = 1000000;

/* GLO_CFG: what Linux mt792x_dma_disable clears and mt792x_dma_enable sets for this chip */
constexpr uint32_t kGloClear = kTxDmaEn | kRxDmaEn | 1u << 15 | 1u << 21 | 1u << 27 | 1u << 28;
constexpr uint32_t kGloSet = 1u << 6 | 1u << 12 | 1u << 30 | 3u << 4 | 1u << 11 | 1u << 13 | 1u << 15 | 1u << 21 |
                             1u << 28;

uint32_t rd(const Io &io, uint32_t offset) noexcept {
    return io.rd(io.ctx, offset);
}
void wr(const Io &io, uint32_t offset, uint32_t value) noexcept {
    io.wr(io.ctx, offset, value);
}
void set(const Io &io, uint32_t offset, uint32_t bits) noexcept {
    wr(io, offset, rd(io, offset) | bits);
}
void clear(const Io &io, uint32_t offset, uint32_t bits) noexcept {
    wr(io, offset, rd(io, offset) & ~bits);
}

/* One step of a bounded poll: short waits first, then milliseconds. Returns the time waited. */
uint32_t wait_step(const Io &io, uint32_t poll) noexcept {
    const uint32_t us = poll < kShortPolls ? kShortPollUs : kLongPollUs;
    io.sleep_us(io.ctx, us);
    return us;
}

volatile uint32_t *desc_of(const Dev &dev, const Ring &ring, uint32_t i) noexcept {
    return dev.pool.va + (ring.desc + i * kDescBytes) / 4;
}

bool setup_ring(Dev &dev, Ring &ring, uint32_t base, uint32_t queue, uint32_t slot, uint32_t entries, uint32_t bufs,
                uint32_t buf_bytes, bool rx) noexcept {
    ring = {base + queue * kRingStride, slot * kRingSpacing, bufs, buf_bytes, entries, 0};
    for (uint32_t i = 0; i < entries; ++i) {
        volatile uint32_t *d = desc_of(dev, ring, i);
        d[0] = rx ? static_cast<uint32_t>(dev.pool.pa) + bufs + i * buf_bytes : 0u;
        d[1] = rx ? ctrl_len0(buf_bytes) : kCtrlDmaDone;
        d[2] = 0;
        d[3] = 0;
    }
    const uint32_t at = static_cast<uint32_t>(dev.pool.pa) + ring.desc;
    wr(dev.io, ring.regs + 8, 0);
    wr(dev.io, ring.regs + 12, 0);
    wr(dev.io, ring.regs + 4, entries);
    wr(dev.io, ring.regs, at);
    if (rx) wr(dev.io, ring.regs + 8, entries - 1); /* all but one buffer are the card's */
    return rd(dev.io, ring.regs) == at && rd(dev.io, ring.regs + 4) == entries;
}

} // namespace

Err wfsys_reset(const Io &io) noexcept {
    uint32_t v = 0;
    Err e = read32(io, kWfsysReset, v);
    if (e != Err::kOk) return e;
    if (v == kAllOnes) return Err::kNoDevice;
    if ((e = write32(io, kWfsysReset, v & ~kWfsysResetB)) != Err::kOk) return e;
    io.sleep_us(io.ctx, kResetHoldUs);
    if ((e = write32(io, kWfsysReset, v | kWfsysResetB)) != Err::kOk) return e;
    for (uint32_t i = 0; i < kResetTries; ++i) {
        if ((e = read32(io, kWfsysReset, v)) != Err::kOk) return e;
        if (v != kAllOnes && (v & kWfsysInitDone)) return Err::kOk;
        io.sleep_us(io.ctx, kLongPollUs);
    }
    return Err::kResetTimeout;
}

Err dma_stop(const Io &io) noexcept {
    const uint32_t glo = rd(io, kGloCfg);
    if (glo == kAllOnes) return Err::kNoDevice;
    wr(io, kGloCfg, glo & ~kGloClear);
    for (uint32_t i = 0; i < kIdleTries; ++i) {
        if (!(rd(io, kGloCfg) & (kTxDmaBusy | kRxDmaBusy))) return Err::kOk;
        io.sleep_us(io.ctx, kLongPollUs);
    }
    return Err::kDmaBusy;
}

Err dma_start(Dev &dev) noexcept {
    const Io &io = dev.io;
    const Pool &pool = dev.pool;
    if (io.bar_size < kMinBarSize) return Err::kOutOfBar;
    if (!pool.va || (pool.pa & 0xfffu) || pool.size < kPoolBytes || pool.pa + kPoolBytes > (1ull << 32) || !pool.pa)
        return Err::kBadPool;

    wr(io, kHostIntEna, 0); /* everything is polled */
    Err e = dma_stop(io);
    if (e != Err::kOk) return e;
    /* the scheduler out of the way and the DMA logic reset */
    clear(io, kGloCfgExt0, 1u << 6);
    set(io, kDmashdlControl, kDmashdlBypass);
    clear(io, kWfdmaRst, kRstLogic | kRstDmashdl);
    set(io, kWfdmaRst, kRstLogic | kRstDmashdl);
    set(io, kPcieMacPm, kL0sDisable);

    /* prefetch: where each ring's descriptors are cached in the card, and how many */
    for (uint32_t q = 0; q < 4; ++q) {
        wr(io, kRxExtCtrl + 4 * q, (0x40u * q) << 16 | 4u);
        wr(io, kTxExtCtrl + 4 * q, (0x100u + 0x100u * q) << 16 | 0x10u);
    }
    wr(io, kTxExtCtrl + 0x3c, 0x500u << 16 | 4u);
    wr(io, kTxExtCtrl + 0x40, 0x540u << 16 | 4u);

    if (!setup_ring(dev, dev.data_tx, kTxRingBase, kTxqBand0, 0, kTxEntries, kTxdBufs, kTxdBufBytes, false) ||
        !setup_ring(dev, dev.wm, kTxRingBase, kTxqMcuWm, 1, kTxEntries, kWmBufs, kWmBufBytes, false) ||
        !setup_ring(dev, dev.fwdl, kTxRingBase, kTxqFwdl, 2, kTxEntries, kFwdlBufs, kFwdlBufBytes, false) ||
        !setup_ring(dev, dev.rx_mcu, kRxRingBase, kRxqMcu, 3, kRxEntries, kRxMcuBufs, kRxBufBytes, true) ||
        !setup_ring(dev, dev.rx_data, kRxRingBase, kRxqData, 4, kRxEntries, kRxDataBufs, kRxBufBytes, true))
        return Err::kRingRefused;

    wr(io, kRstDtxPtr, kAllOnes);
    wr(io, kRstDrxPtr, kAllOnes);
    const Ring *const rings[] = {&dev.data_tx, &dev.wm, &dev.fwdl, &dev.rx_mcu, &dev.rx_data};
    for (const Ring *r : rings)
        if (rd(io, r->regs + 12) != 0) return Err::kRingRefused;
    wr(io, kDlyIntCfg, 0);
    set(io, kGloCfg, kGloSet);
    set(io, kGloCfg, kTxDmaEn | kRxDmaEn);
    set(io, kGloCfgExt1, 1u << 28);
    set(io, kIntRxPri, 0x0f00u);
    set(io, kIntTxPri, 0x7f00u);
    set(io, kDummyCr, kNeedReinit);
    return Err::kOk;
}

Err ring_send(Dev &dev, Ring &ring, const void *head, uint32_t head_len, const void *body, uint32_t len) noexcept {
    const uint32_t total = head_len + len;
    if (total > ring.buf_bytes || total < len) return Err::kTooLong;
    const uint32_t slot = ring.index, at = ring.bufs + slot * ring.buf_bytes;
    const auto *h = static_cast<const uint8_t *>(head);
    const auto *b = static_cast<const uint8_t *>(body);
    for (uint32_t i = 0; i < total; i += 4) { /* the pool takes aligned words only */
        uint32_t word = 0;
        for (uint32_t k = 0; k < 4 && i + k < total; ++k)
            word |= uint32_t(i + k < head_len ? h[i + k] : b[i + k - head_len]) << (8 * k);
        dev.pool.va[(at + i) / 4] = word;
    }
    volatile uint32_t *d = desc_of(dev, ring, slot);
    d[0] = static_cast<uint32_t>(dev.pool.pa) + at;
    d[2] = 0;
    d[3] = 0;
    d[1] = ctrl_len0(total) | kCtrlLastSec0;
    ring.index = (slot + 1) % ring.entries;
    wr(dev.io, ring.regs + 8, ring.index);
    for (uint32_t waited = 0, poll = 0; waited < kTxTimeoutUs; ++poll) {
        if (d[1] & kCtrlDmaDone) return Err::kOk;
        waited += wait_step(dev.io, poll);
    }
    return Err::kTxTimeout;
}

Err ring_receive(Dev &dev, Ring &ring, uint8_t *out, uint32_t cap, uint32_t &len, uint32_t timeout_us) noexcept {
    const uint32_t slot = ring.index;
    volatile uint32_t *d = desc_of(dev, ring, slot);
    for (uint32_t waited = 0, poll = 0;; ++poll) {
        if (d[1] & kCtrlDmaDone) break;
        if (waited >= timeout_us) return Err::kEventTimeout;
        waited += wait_step(dev.io, poll);
    }
    len = ctrl_get_len0(d[1]);
    if (len > ring.buf_bytes) len = ring.buf_bytes;
    const uint32_t at = ring.bufs + slot * ring.buf_bytes, n = len < cap ? len : cap & ~3u;
    for (uint32_t i = 0; i < n; i += 4) {
        const uint32_t word = dev.pool.va[(at + i) / 4];
        for (uint32_t k = 0; k < 4 && i + k < cap; ++k)
            out[i + k] = static_cast<uint8_t>(word >> (8 * k));
    }
    d[1] = ctrl_len0(ring.buf_bytes);
    ring.index = (slot + 1) % ring.entries;
    wr(dev.io, ring.regs + 8, slot);
    return Err::kOk;
}

} // namespace malum::mt7925
