/* See mt7925_sta.hpp. Payloads are built byte by byte (little endian). */
#include "mt7925_sta.hpp"

namespace malum::mt7925 {

namespace {

constexpr uint32_t kWtblItcr = 0x820d43b0u, kWtblItdr0 = 0x820d43b8u, kWtblItdr1 = 0x820d43bcu;
constexpr uint32_t kItcrWrite = 1u << 16, kItcrExec = 1u << 31, kSpeIdxSel = 1u << 6;
constexpr uint32_t kTxwi = 32, kTxp = 32, kQueueMgmt = 0x10, kQueueBestEffort = 1;
constexpr uint32_t kTxTypeNotify = 6;

uint8_t g_payload[384]; /* one command at a time */

void put16(uint8_t *p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
void put32(uint8_t *p, uint32_t v) noexcept {
    put16(p, v);
    put16(p + 2, v >> 16);
}
void copy(uint8_t *to, const uint8_t *from, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        to[i] = from[i];
}

/* A command about the BSS or a station: 4 or 8 fixed bytes whose third and fourth count the elements. */
struct Record {
    Tlv t;
    uint32_t count;
    uint8_t *add(uint16_t tag, uint32_t body) noexcept {
        uint8_t *p = t.add(tag, body);
        if (p) put16(t.buf + 2, ++count);
        return p;
    }
    Err send(Dev &dev, uint16_t cid) noexcept { return t.full ? Err::kTooLong : uni(dev, cid, t.buf, t.len); }
};
Record bss_record() noexcept {
    for (uint32_t i = 0; i < sizeof(g_payload); ++i)
        g_payload[i] = 0;
    g_payload[0] = kBssIndex;
    return {{g_payload, sizeof(g_payload), 4, false}, 0};
}
Record sta_record(uint8_t wlan, uint8_t muar) noexcept {
    for (uint32_t i = 0; i < sizeof(g_payload); ++i)
        g_payload[i] = 0;
    g_payload[0] = kBssIndex;
    g_payload[1] = wlan;
    g_payload[4] = 1; /* append */
    g_payload[5] = muar;
    return {{g_payload, sizeof(g_payload), 8, false}, 0};
}

constexpr uint32_t kInfraStation = 1u | 1u << 16;

Err queue(Dev &dev, Tx &tx, const uint8_t *frame, uint32_t len, uint32_t txwi[8]) noexcept {
    uint32_t token = 0;
    while (token < kTxFrames && (tx.busy & (1u << token)))
        ++token;
    if (token == kTxFrames) {
        ++tx.full;
        return Err::kNoBuffer;
    }
    const uint32_t at = kFwdlBufs + token * kTxFrameBytes;
    for (uint32_t i = 0; i < len; i += 4) {
        uint32_t word = 0;
        for (uint32_t k = 0; k < 4 && i + k < len; ++k)
            word |= uint32_t(frame[i + k]) << (8 * k);
        dev.pool.va[(at + i) / 4] = word;
    }
    uint8_t desc[kTxwi + kTxp] = {};
    for (int i = 0; i < 8; ++i)
        put32(desc + 4 * i, txwi[i]);
    put16(desc + kTxwi, token | 1u << 15); /* the frame's number, which the card returns */
    put32(desc + kTxwi + 8, static_cast<uint32_t>(dev.pool.pa) + at);
    put16(desc + kTxwi + 12, len | 1u << 15); /* the last piece */
    tx.busy |= 1u << token;
    tx.age[token] = 0;
    const Err e = ring_send(dev, dev.data_tx, desc, sizeof(desc), nullptr, 0);
    if (e == Err::kOk) ++tx.sent;
    return e;
}

/* The words every frame shares (mt7925_mac_write_txwi) */
void txwi_common(uint32_t w[8], uint32_t len, uint32_t queue_idx, uint32_t wlan) noexcept {
    for (int i = 0; i < 8; ++i)
        w[i] = 0;
    w[0] = (len + kTxwi) | queue_idx << 25; /* packet format 0: cut-through */
    w[1] = wlan;
    w[3] = 15u << 11;              /* tries */
    w[6] = 1u << 2 | 1u << 4 | 1u << 3; /* DAS, one MSDU, no address translation by the card */
}

} // namespace

Err set_fixed_rates(const Io &io) noexcept {
    const struct {
        uint32_t entry, rate; /* mode << 6 | index */
    } rates[] = {{kRateCck1, 0}, {kRateOfdm6, 1u << 6 | 11}};
    for (const auto &r : rates) {
        Err e = write32(io, kWtblItdr0, r.rate);
        if (e == Err::kOk) e = write32(io, kWtblItdr1, kSpeIdxSel);
        if (e == Err::kOk) e = write32(io, kWtblItcr, kItcrWrite | kItcrExec | r.entry);
        if (e != Err::kOk) return e;
    }
    return Err::kOk;
}

Err bss_update(Dev &dev, const wlan::Bss &bss, const uint8_t own[6], bool connected) noexcept {
    const bool g = bss.band == wlan::kBand2g;
    Record r = bss_record();
    if (uint8_t *p = r.add(0, 28)) { /* basic: must be first */
        p[0] = 1;                    /* active; own MAC, hardware BSS and band 0 */
        put32(p + 4, kInfraStation);
        p[8] = connected ? 0 : 1;
        copy(p + 10, bss.bssid, 6);
        put16(p + 16, kWlanSelf);
        put16(p + 18, bss.interval ? bss.interval : 100);
        p[20] = 1;                   /* DTIM period */
        p[21] = g ? 2 | 4 : 1;       /* B and G, or A */
        put16(p + 22, kWlanPeer);
        put16(p + 24, g ? 1 : 3);    /* basic PHY: ERP or OFDM */
    }
    if (uint8_t *p = r.add(16, 4)) p[0] = 7, p[1] = 6, p[2] = kCipherCcmpMcu; /* WPA2-PSK */
    if (uint8_t *p = r.add(11, 12)) {
        put16(p + 2, g ? 0xfu : (1u << 6 | 1u << 8 | 1u << 10)); /* basic rates */
        p[8] = g;
        p[9] = p[10] = g ? kRateCck1 : kRateOfdm6;
    }
    (void)r.add(15, 4); /* no QoS */
    if (uint8_t *p = r.add(26, 16)) {
        p[0] = 0xff, p[1] = 32; /* not a multi-link device */
        copy(p + 2, own, 6);
        p[8] = 0xff, p[9] = 0xff;
    }
    if (uint8_t *p = r.add(23, 12)) p[0] = 1, put16(p + 4, 9); /* slot time */
    if (uint8_t *p = r.add(2, 12)) { /* the channel, 20 MHz */
        p[0] = p[1] = bss.channel;
        p[4] = p[5] = 2; /* both antennas */
        p[8] = bss.band;
    }
    return r.send(dev, kUniBssInfo);
}

Err sta_update(Dev &dev, const wlan::Bss &bss, bool associated, uint16_t aid) noexcept {
    const bool g = bss.band == wlan::kBand2g;
    Record r = sta_record(kWlanPeer, 0);
    if (uint8_t *p = r.add(0, 16)) {
        put32(p, kInfraStation);
        p[4] = 2; /* port secure, as Linux says it for every enabled station */
        put16(p + 6, aid);
        copy(p + 8, bss.bssid, 6);
        put16(p + 14, associated ? 1u : 3u); /* version, and new before association */
    }
    if (uint8_t *p = r.add(0x15, 8)) {
        put16(p, g ? 0xfu : (1u << 6 | 1u << 8 | 1u << 10));
        p[2] = g ? 1 | 2 : 8; /* HR-DSSS and ERP, or OFDM */
    }
    if (uint8_t *p = r.add(1, 12)) put16(p, g ? 0x3fcfu : 0x3fc0u); /* legacy rates */
    if (uint8_t *p = r.add(7, 12)) p[0] = associated ? 2 : 0;
    if (associated)
        if (uint8_t *p = r.add(0x20, 24)) { /* one link */
            copy(p, bss.bssid, 6);
            put16(p + 6, kWlanPeer);
            put16(p + 10, kWlanPeer);
            p[12] = 1;
            put16(p + 16, kWlanPeer);
        }
    if (uint8_t *p = r.add(0x2b, 4)) p[1] = 1; /* to the DS; the card translates headers */
    return r.send(dev, kUniStaRec);
}

Err sta_remove(Dev &dev) noexcept {
    Record r = sta_record(kWlanPeer, 0);
    (void)r.add(0x25, 4);
    return r.send(dev, kUniStaRec);
}

Err set_key(Dev &dev, const uint8_t bssid[6], bool pairwise, uint8_t index, const uint8_t key[16],
            const uint8_t rsc[6]) noexcept {
    const uint8_t wlan = pairwise ? kWlanPeer : kWlanSelf;
    Record r = sta_record(wlan, pairwise ? 0 : 0xe);
    if (uint8_t *p = r.add(0x27, 64)) {
        p[0] = 1; /* add */
        p[1] = p[2] = pairwise ? 1 : 0;
        copy(p + 4, bssid, 6);
        p[10] = kBssIndex;
        p[11] = kCipherCcmpMcu;
        p[12] = index;
        p[13] = 16;
        p[14] = wlan;
        p[15] = 1;
        copy(p + 16, key, 16);
        if (rsc) copy(p + 48, rsc, 6);
    }
    const Err e = r.send(dev, kUniStaRec);
    for (uint32_t i = 0; i < sizeof(g_payload); ++i)
        g_payload[i] = 0; /* no key stays behind */
    return e;
}

Err roc_acquire(Dev &dev, const wlan::Bss &bss, uint32_t duration_ms) noexcept {
    Record r = bss_record();
    r.t.buf[0] = 0; /* this command has no BSS header */
    if (uint8_t *p = r.t.add(0, 20)) {
        p[0] = kBssIndex;
        p[1] = kRocToken;
        p[2] = bss.channel;
        p[4] = bss.band;
        p[6] = p[9] = bss.channel; /* 20 MHz: the centre is the channel */
        put32(p + 12, duration_ms);
        p[16] = 0xff; /* either radio */
    }
    return r.send(dev, kUniRoc);
}

Err roc_abort(Dev &dev) noexcept {
    Record r = bss_record();
    r.t.buf[0] = 0;
    if (uint8_t *p = r.t.add(1, 8)) p[0] = kBssIndex, p[1] = kRocToken, p[2] = 0xff;
    return r.send(dev, kUniRoc);
}

Err send_mgmt(Dev &dev, Tx &tx, const uint8_t *frame, uint32_t len, uint8_t rate) noexcept {
    if (len < wlan::kMacHeader || len > kTxFrameBytes) return Err::kTooLong;
    uint32_t w[8];
    txwi_common(w, len, kQueueMgmt, kWlanPeer);
    w[1] |= 2u << 14 | (wlan::kMacHeader / 2) << 16 | 1u << 31; /* 802.11 header, fixed rate */
    w[2] = (frame[0] >> 4) & 0xfu;                              /* frame type 0 */
    w[3] |= 1u << 28;                                           /* no block ack */
    w[6] |= uint32_t(rate) << 16;
    return queue(dev, tx, frame, len, w);
}

Err send_data(Dev &dev, Tx &tx, const uint8_t *frame, uint32_t len, bool protect) noexcept {
    if (len < wlan::kEthHeader || len > wlan::kEthMax) return Err::kTooLong;
    uint32_t w[8];
    txwi_common(w, len, kQueueBestEffort, kWlanPeer);
    if ((uint32_t(frame[12]) << 8 | frame[13]) >= 0x600u) w[1] |= 1u << 20; /* Ethernet II */
    w[2] = 2u << 4;                                                        /* data */
    if (protect) w[3] |= 1u << 1;
    return queue(dev, tx, frame, len, w);
}

bool tx_done(Tx &tx, const uint8_t *buf, uint32_t len) noexcept {
    const auto word = [buf](uint32_t i) {
        return uint32_t(buf[i]) | uint32_t(buf[i + 1]) << 8 | uint32_t(buf[i + 2]) << 16 | uint32_t(buf[i + 3]) << 24;
    };
    if (len < 8 || word(0) >> 27 != kTxTypeNotify) return false;
    uint32_t left = (word(0) >> 16) & 0x3ffu;
    if (((word(4) >> 16) & 0xfu) < 4) return true; /* a format we do not know: the age limit frees the buffers */
    for (uint32_t at = 8; left && at <= len - 4; at += 4) {
        const uint32_t info = word(at);
        if (info & (3u << 30)) continue; /* which station, or how it went */
        for (int i = 0; i < 2; ++i) {
            const uint32_t id = (info >> (15 * i)) & 0x7fffu;
            if (id == 0x7fffu || !left) continue;
            --left;
            if (id < kTxFrames) tx.busy &= ~(1u << id);
        }
    }
    return true;
}

void tx_age(Tx &tx, uint32_t limit) noexcept {
    for (uint32_t i = 0; i < kTxFrames; ++i)
        if ((tx.busy & (1u << i)) && ++tx.age[i] >= limit) {
            tx.busy &= ~(1u << i);
            ++tx.reclaimed;
        }
}

} // namespace malum::mt7925
