/* A690 GMU image and HFI; provenance and differences in gpu_gmu.hpp (PDDRMmsm, MPL-2.0 OR BSD-2-Clause OR MIT). */

#include "gpu_gmu.hpp"

namespace ravyn::gmu {

namespace {

uint32_t le32(const uint8_t *p) noexcept {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

bool in_ranges(uint32_t va, uint32_t size) noexcept {
    const uint64_t end = uint64_t(va) + size;
    for (const Range &r : kRanges)
        if (va >= r.va && end <= uint64_t(r.va) + r.size) return true;
    return false;
}

constexpr uint32_t round4(uint32_t x) noexcept { return (x + 3u) & ~3u; }

} // namespace

int parse_image(const uint8_t *img, size_t len, Block *out, size_t cap, size_t *count) noexcept {
    *count = 0;
    if (!img) return kInval;
    size_t off = 0, n = 0;
    while (len - off >= 16) {
        const uint32_t va = le32(img + off), size = le32(img + off + 4);
        if (size > len - off - 16) return kInval;
        const uint64_t end = uint64_t(va) + size; /* 64-bit: a block cannot wrap into a window */
        Dest d;
        if (size == 0)
            d = Dest::Descriptor;
        else if (end <= kItcmEnd)
            d = Dest::Itcm;
        else if (va >= kDtcmBase && end <= kDtcmEnd)
            d = Dest::Dtcm;
        else if (in_ranges(va, size))
            d = Dest::Memory;
        else
            return kInval;
        if (n == cap) return kNoSpace;
        out[n++] = Block{va, size, static_cast<uint32_t>(off + 16), d};
        const size_t step = 16 + size_t(round4(size));
        if (step > len - off) break; /* padding of the last block may be missing */
        off += step;
    }
    *count = n;
    return kOk;
}

uint32_t *hfi_qhdr(uint32_t *region, int q) noexcept { return region + 6 + 12 * q; }

void hfi_table_init(uint32_t *region) noexcept {
    for (uint32_t i = 0; i < 6 + 2 * 12; ++i) region[i] = 0;
    /* version, table bytes, first queue header (words), header words, queues, active queues */
    region[0] = 0;
    region[1] = 120;
    region[2] = 6;
    region[3] = 12;
    region[4] = 2;
    region[5] = 2;
    for (int q = 0; q < 2; ++q) {
        uint32_t *h = hfi_qhdr(region, q);
        h[0] = 1; /* status */
        h[1] = q == 0 ? kHfiQ0 : kHfiQ1;
        h[2] = 0xa00u + static_cast<uint32_t>(q); /* type */
        h[3] = kQWords;
        h[6] = h[7] = h[8] = 1; /* rx watermark, tx watermark, rx request */
    }
}

int hfi_send(const HfiEnv &e, uint32_t *region, uint32_t &seq, uint32_t id, const uint32_t *payload,
             uint32_t n) noexcept {
    uint32_t *qh = hfi_qhdr(region, 0), *ah = hfi_qhdr(region, 1);
    uint32_t *q = region + (kHfiQ0 - kHfiTable) / 4, *aq = region + (kHfiQ1 - kHfiTable) / 4;
    const uint32_t size = n + 1, slot = round4(size), w = qh[kQhWrite], r0 = qh[kQhRead];
    if (id > 0xffu || size > 0xffu || w >= kQWords || r0 >= kQWords) return kInval;
    const uint32_t free_words = (r0 + kQWords - w - 1) % kQWords; /* one word kept empty: full != empty */
    if (slot > free_words) return kNoSpace;
    const uint32_t hdr = hfi_header(id, size, 0, seq++);
    q[w] = hdr;
    for (uint32_t i = 0; i < n; ++i) q[(w + 1 + i) % kQWords] = payload[i];
    for (uint32_t i = size; i < slot; ++i) q[(w + i) % kQWords] = 0xfafafafau;
    e.barrier(e.ctx); /* the message before its index */
    qh[kQhWrite] = (w + slot) % kQWords;
    e.barrier(e.ctx);
    e.doorbell(e.ctx);
    for (uint32_t i = 0; !e.ack_pending(e.ctx); ++i) {
        if (i == kHfiAckPolls) return kTimeout;
        e.delay_us(e.ctx, kHfiAckPollUs);
    }
    e.ack_clear(e.ctx);
    const uint32_t r = ah[kQhRead], aw = ah[kQhWrite];
    if (r >= kQWords || aw >= kQWords || r == aw) return kIo;
    e.barrier(e.ctx);
    const uint32_t a0 = aq[r], a1 = aq[(r + 1) % kQWords], err = aq[(r + 2) % kQWords];
    const uint32_t asize = (a0 >> 8) & 0xffu, avail = (aw + kQWords - r) % kQWords;
    if (asize < 3 || round4(asize) > avail) return kIo;
    ah[kQhRead] = (r + round4(asize)) % kQWords;
    e.barrier(e.ctx);
    return (a0 & 0xffu) == id && a1 == hdr && err == 0 ? kOk : kIo;
}

} // namespace ravyn::gmu
