/* Read-only SMEM view and SMP2P "ready" bit for the Q8B DSPs; see q8b_smem.hpp. */
#include "q8b_smem.hpp"

namespace malum::q8b_smem {

namespace {

constexpr uint32_t kTableSize = 0x1000;
constexpr uint32_t kTableHeader = 32, kTableEntry = 48;
constexpr uint32_t kPartHeader = 32, kEntryHeader = 16;
constexpr uint32_t kMagicToc = 0x434f5424;  // "$TOC"
constexpr uint32_t kMagicPrt = 0x54525024;  // "$PRT"
constexpr uint32_t kMagicSmp = 0x504d5324;  // "$SMP"
constexpr uint16_t kCanary = 0xa5a5;
constexpr uint16_t kAppsHost = 0, kGlobalHost = 0xfffe;
constexpr uint32_t kSmp2pEntryAt = 20, kSmp2pEntrySize = 20;
constexpr uint32_t kMaxItems = 4096;  // bounds every walk, whatever the headers say

bool rd(const Mem &m, uint64_t off, uint32_t &v) {
    if (off & 3 || off + 4 > m.size) return false;
    v = m.rd32(m.ctx, uint32_t(off));
    return true;
}

/* Two 16-bit fields packed in one aligned word */
bool rd_pair(const Mem &m, uint64_t off, uint16_t &lo, uint16_t &hi) {
    uint32_t v;
    if (!rd(m, off, v)) return false;
    lo = uint16_t(v), hi = uint16_t(v >> 16);
    return true;
}

uint32_t align_up(uint32_t v, uint32_t a) { return a ? (v + a - 1) / a * a : v; }

bool check_partition(const Mem &m, uint32_t off, uint32_t size, uint16_t h0, uint16_t h1) {
    uint32_t magic, psize, free_unc, free_cached;
    uint16_t ph0, ph1;
    if (!rd(m, off, magic) || !rd_pair(m, uint64_t(off) + 4, ph0, ph1) || !rd(m, uint64_t(off) + 8, psize) ||
        !rd(m, uint64_t(off) + 12, free_unc) || !rd(m, uint64_t(off) + 16, free_cached))
        return false;
    return magic == kMagicPrt && ph0 == h0 && ph1 == h1 && psize == size && free_unc >= kPartHeader &&
           free_unc <= size && free_cached <= size && free_unc <= free_cached;
}

/* Compares the NUL-padded 16-byte name at off with want. */
bool name_is(const Mem &m, uint64_t off, const char *want) {
    uint32_t len = 0;
    while (want[len] && len < kSmp2pName) ++len;
    for (uint32_t w = 0; w < kSmp2pName / 4; ++w) {
        uint32_t v;
        if (!rd(m, off + 4 * w, v)) return false;
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t i = 4 * w + k;
            const char c = char(v >> (8 * k));
            if (c != (i < len ? want[i] : '\0')) return false;
        }
    }
    return true;
}

}  // namespace

bool find_partition(const Mem &m, uint16_t remote_host, Part &out) noexcept {
    if (m.size < kTableSize) return false;
    const uint32_t t = m.size - kTableSize;
    uint32_t magic, count;
    if (!rd(m, t, magic) || magic != kMagicToc || !rd(m, uint64_t(t) + 8, count)) return false;
    if (count > (kTableSize - kTableHeader) / kTableEntry) return false;
    bool have_global = false;
    Part global{};
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t e = uint64_t(t) + kTableHeader + uint64_t(kTableEntry) * i;
        uint32_t off, size, cacheline;
        uint16_t h0, h1;
        if (!rd(m, e, off) || !rd(m, e + 4, size) || !rd_pair(m, e + 12, h0, h1) || !rd(m, e + 16, cacheline))
            return false;
        if (!off || !size || uint64_t(off) + size > t || size < kPartHeader) continue;
        const bool mine = (h0 == kAppsHost && h1 == remote_host) || (h1 == kAppsHost && h0 == remote_host);
        const bool is_global = h0 == kGlobalHost && h1 == kGlobalHost;
        if ((!mine && !is_global) || !check_partition(m, off, size, h0, h1)) continue;
        const Part p{off, size, cacheline, is_global};
        if (mine) {
            out = p;
            return true;
        }
        global = p, have_global = true;
    }
    if (have_global) out = global;
    return have_global;
}

bool find_item(const Mem &m, const Part &p, uint16_t item, uint32_t &off, uint32_t &len,
               bool *absent) noexcept {
    if (absent) *absent = false;
    uint32_t free_unc, free_cached;
    if (!rd(m, uint64_t(p.base) + 12, free_unc) || !rd(m, uint64_t(p.base) + 16, free_cached)) return false;
    if (free_unc > p.size || free_cached > p.size) return false;
    // uncached: up from the header to offset_free_uncached
    uint64_t e = kPartHeader;
    for (uint32_t n = 0; e < free_unc && n < kMaxItems; ++n) {
        uint16_t canary, id, pad_data, pad_hdr;
        uint32_t size;
        if (!rd_pair(m, p.base + e, canary, id) || !rd(m, p.base + e + 4, size) ||
            !rd_pair(m, p.base + e + 8, pad_data, pad_hdr))
            return false;
        if (canary != kCanary || size > p.size || pad_data > size) return false;
        const uint64_t data = e + kEntryHeader + pad_hdr;
        if (data + size > p.size) return false;
        if (id == item) {
            off = uint32_t(p.base + data), len = size - pad_data;
            return true;
        }
        e = data + size;
    }
    if (e != free_unc) return false; // too many items, or the last one runs past the end mark
    // cached: down from the end to offset_free_cached
    const uint32_t slot = align_up(kEntryHeader, p.cacheline);
    if (slot > p.size) return false;
    int64_t c = int64_t(p.size) - slot;
    for (uint32_t n = 0; c > int64_t(free_cached) && n < kMaxItems; ++n) {
        uint16_t canary, id, pad_data, pad_hdr;
        uint32_t size;
        if (!rd_pair(m, p.base + uint64_t(c), canary, id) || !rd(m, p.base + uint64_t(c) + 4, size) ||
            !rd_pair(m, p.base + uint64_t(c) + 8, pad_data, pad_hdr))
            return false;
        if (canary != kCanary || size > p.size || pad_data > size || int64_t(size) > c) return false;
        if (id == item) {
            off = uint32_t(p.base + uint64_t(c) - size), len = size - pad_data;
            return true;
        }
        c -= int64_t(size) + slot;
    }
    if (absent) *absent = c <= int64_t(free_cached);
    return false;
}

Dsp probe(const Mem &m, const DspSpec &dsp) noexcept {
    uint32_t magic = 0;
    if (m.size < kTableSize || !rd(m, m.size - kTableSize, magic) || magic != kMagicToc) return {State::kNoTable, 0, false};
    Part p{};
    if (!find_partition(m, dsp.host, p)) return {State::kNoPartition, 0, false};
    uint32_t off, len;
    const bool own = !p.global;
    bool absent = false;
    if (!find_item(m, p, dsp.item, off, len, &absent)) return {absent ? State::kNoItem : State::kCorrupt, 0, own};
    uint32_t smp, counts;
    if (len < kSmp2pEntryAt || !rd(m, off, smp) || smp != kMagicSmp || !rd(m, uint64_t(off) + 12, counts))
        return {State::kBadItem, 0, own};
    uint32_t valid = counts >> 16;
    if (valid > kSmp2pEntries) valid = kSmp2pEntries;
    for (uint32_t i = 0; i < valid; ++i) {
        const uint64_t e = uint64_t(off) + kSmp2pEntryAt + uint64_t(kSmp2pEntrySize) * i;
        if (e + kSmp2pEntrySize > uint64_t(off) + len) break;
        if (!name_is(m, e, "slave-kernel")) continue;
        uint32_t v;
        if (!rd(m, e + kSmp2pName, v)) break;
        return {(v & kBitFatal) ? State::kFatal : (v & kBitReady) ? State::kReady : State::kNotReady, v, own};
    }
    return {State::kNoEntry, 0, own};
}

bool read_smp2p(const Mem &m, const DspSpec &dsp, Smp2pView &out) noexcept {
    Part p{};
    uint32_t off, len, smp, ver, pids, counts, flags;
    if (!find_partition(m, dsp.host, p) || !find_item(m, p, dsp.item, off, len) || len < kSmp2pEntryAt ||
        !rd(m, off, smp) || smp != kMagicSmp || !rd(m, uint64_t(off) + 4, ver) || !rd(m, uint64_t(off) + 8, pids) ||
        !rd(m, uint64_t(off) + 12, counts) || !rd(m, uint64_t(off) + 16, flags))
        return false;
    out.version = ver & 0xff, out.features = ver >> 8;
    out.local_pid = pids & 0xffff, out.remote_pid = pids >> 16;
    out.total = counts & 0xffff, out.flags = flags;
    uint32_t valid = counts >> 16;
    if (valid > kSmp2pEntries) valid = kSmp2pEntries;
    for (out.valid = 0; out.valid < valid; ++out.valid) {
        const uint64_t e = uint64_t(off) + kSmp2pEntryAt + uint64_t(kSmp2pEntrySize) * out.valid;
        auto &to = out.entry[out.valid];
        uint32_t w;
        if (e + kSmp2pEntrySize > uint64_t(off) + len || !rd(m, e + kSmp2pName, to.value)) break;
        for (uint32_t i = 0; i < kSmp2pName; ++i) {
            if (!rd(m, e + (i & ~3u), w)) return false;
            const char c = char(w >> (8 * (i & 3u)));
            to.name[i] = !c || (c >= ' ' && c <= '~') ? c : '?';
        }
        to.name[kSmp2pName] = 0;
    }
    return true;
}

bool read_crash_reason(const Mem &m, const DspSpec &dsp, char *out, uint32_t len) noexcept {
    if (!len) return false;
    out[0] = 0;
    Part p{};
    uint32_t off, bytes, w = 0;
    if (!find_partition(m, kGlobalHost, p) || !find_item(m, p, dsp.crash_item, off, bytes)) return false;
    uint32_t n = 0;
    for (; n + 1 < len && n < bytes; ++n) {
        if (!(n & 3u) && !rd(m, uint64_t(off) + n, w)) break;
        const char c = char(w >> (8 * (n & 3u)));
        if (!c) break;
        out[n] = c >= ' ' && c <= '~' ? c : '?';
    }
    out[n] = 0;
    return n != 0;
}

const char *state_name(State s) noexcept {
    switch (s) {
    case State::kNoTable: return "no SMEM partition table";
    case State::kNoPartition: return "no SMEM partition for it";
    case State::kCorrupt: return "damaged SMEM partition";
    case State::kNoItem: return "no SMP2P item (not booted)";
    case State::kBadItem: return "SMP2P item without $SMP";
    case State::kNoEntry: return "no slave-kernel entry";
    case State::kNotReady: return "booting, ready bit not set";
    case State::kReady: return "ready";
    case State::kFatal: return "FATAL bit set";
    }
    return "?";
}

}  // namespace malum::q8b_smem
