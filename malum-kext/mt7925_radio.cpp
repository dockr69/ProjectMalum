/* See mt7925_radio.hpp. Payloads are built byte by byte (little endian). */
#include "mt7925_radio.hpp"

namespace malum::mt7925 {

namespace {

constexpr uint8_t kOptionSet = 0x7, kOptionQuery = 0x3; /* answer wanted, uni format, set or query */
constexpr uint32_t kTxdBytes = 32, kEventStatus = 48, kPayload = kEventHeader;

/* MAC registers (mt7925/regs.h, mt792x_regs.h), all in the fixed map */
constexpr uint32_t kMdpDcr0 = 0x820cc800u, kMdpDcr1 = 0x820cc804u, kWtblUpdate = 0x820d4380u;
constexpr uint32_t kDamsduEn = 1u << 15, kMaxRxLen = 1536;
constexpr uint32_t kAdmCountClear = 1u << 14, kWtblBusy = 1u << 31, kWtblEntries = 20;
constexpr uint32_t kTmac = 0x820e4000u, kRmac = 0x820e5000u, kWfDma = 0x820e7000u, kWtblOff = 0x820e9000u,
                   kMib = 0x820ed000u, kBandStep = 0x10000u;

constexpr uint32_t kClcHeader = 16, kClcSegment = 16, kClcRule = 8, kClcCommand = 84;
constexpr uint32_t kHwTypeOffset = 0xa71;
constexpr uint8_t kEnvIndoor = 1;

constexpr uint32_t kScanTimeoutUs = 15000000u, kScanStepUs = 1000u;
constexpr uint32_t kDwellMs = 120; /* longer than the usual beacon interval, 102.4 ms */

void put16(uint8_t *p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
void put32(uint8_t *p, uint32_t v) noexcept {
    put16(p, v);
    put16(p + 2, v >> 16);
}
uint32_t get32(const uint8_t *p) noexcept {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
void zero(uint8_t *p, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        p[i] = 0;
}

Err rmw(const Io &io, uint32_t addr, uint32_t clear, uint32_t set) noexcept {
    uint32_t v = 0;
    const Err e = read32(io, addr, v);
    return e != Err::kOk ? e : write32(io, addr, (v & ~clear) | set);
}

Err mac_setup(const Io &io) noexcept {
    Err e = rmw(io, kMdpDcr1, 0x1fffu << 3, kMaxRxLen << 3);
    if (e == Err::kOk) e = rmw(io, kMdpDcr0, 0, kDamsduEn);
    for (uint32_t i = 0; e == Err::kOk && i < kWtblEntries; ++i) {
        e = rmw(io, kWtblUpdate, 0xfffu, i | kAdmCountClear);
        uint32_t v = kWtblBusy;
        for (uint32_t tries = 0; e == Err::kOk && (v & kWtblBusy) && tries < 500; ++tries) {
            e = read32(io, kWtblUpdate, v);
            if (v & kWtblBusy) io.sleep_us(io.ctx, 10);
        }
    }
    for (uint32_t band = 0; e == Err::kOk && band < 2; ++band) { /* mt792x_mac_init_band */
        const uint32_t s = band * kBandStep;
        e = rmw(io, kTmac + s + 0x0f4u, 0x3fu, 0x3fu | 1u << 17 | 1u << 18);
        if (e == Err::kOk) e = rmw(io, kRmac + s + 0x3c4u, 0, 1u << 30);
        if (e == Err::kOk) e = rmw(io, kRmac + s + 0x380u, 0, 1u << 30);
        if (e == Err::kOk) e = rmw(io, kMib + s + 0x004u, 0, 1u << 8 | 1u << 9);
        if (e == Err::kOk) e = rmw(io, kWfDma + s, 0x1fffu << 3 | 1u << 23, kMaxRxLen << 3);
        if (e == Err::kOk) e = rmw(io, kWtblOff + s + 0x008u, 3u << 30 | 3u << 24, 3u << 24);
    }
    return e;
}

/* The data of the CLC region of the RAM code file, null without one. */
const uint8_t *clc_region(const uint8_t *file, size_t size, uint32_t &len, Err &e) noexcept {
    static Ram ram;
    e = parse_ram(file, size, ram);
    len = 0;
    if (e != Err::kOk) return nullptr;
    for (uint32_t i = 0; i < ram.regions; ++i) {
        const RamRegion &r = ram.region[i];
        if ((r.feature_set & kRegionNotDownloaded) && r.type == kRegionClc) {
            len = r.len;
            return file + r.offset;
        }
    }
    return nullptr;
}

/* The rules for "00" of one table (mt7925_mcu_set_clc). */
Err send_clc(Dev &dev, const uint8_t *record, uint32_t record_len, uint32_t &sent) noexcept {
    const uint8_t idx = record[4], ver = record[5];
    const uint32_t segments = record[8];
    const uint8_t *data = record + kClcHeader;
    const uint32_t size = record_len - kClcHeader;
    if (!segments || segments > size / kClcSegment) return Err::kBadClc;
    const uint32_t rules = segments * kClcSegment, rules_end = get32(data + 4); /* the first segment's offset */
    if (rules_end < rules || rules_end > size) return Err::kBadClc;

    for (uint32_t at = rules; rules_end - at >= kClcRule; at += kClcRule) {
        const uint8_t *rule = data + at;
        if (rule[0] != '0' || rule[1] != '0') continue;
        const uint32_t seg = rule[4];
        if (!seg || seg > segments) return Err::kBadClc;
        const uint8_t *s = data + (seg - 1) * kClcSegment;
        const uint32_t offset = get32(s + 4), len = get32(s + 8);
        if (offset > size || len > size - offset || len > kUniMax - kClcCommand) return Err::kBadClc;
        uint8_t *const cmd = dev.work->cmd;
        zero(cmd, kClcCommand);
        put16(cmd + 4, 0x3);
        put16(cmd + 6, kClcCommand - 4 + len);
        cmd[8] = ver;
        put16(cmd + 10, len);
        cmd[12] = idx;
        cmd[13] = kEnvIndoor;
        cmd[16] = '0', cmd[17] = '0';
        cmd[18] = rule[2], cmd[19] = rule[3];
        for (uint32_t i = 0; i < len; ++i)
            cmd[kClcCommand + i] = data[offset + i];
        const Err e = uni(dev, kUniPowerLimit, cmd, kClcCommand + len);
        if (e != Err::kOk) return e;
        ++sent;
    }
    return Err::kOk;
}

/* What a scan makes of one received buffer. */
void take_frame(const uint8_t *buf, uint32_t len, uint8_t band, wlan::ScanTable &table, ScanStats &stats,
                ScanTarget *target) noexcept {
    RxFrame rx;
    if (!parse_rx(buf, len, rx) || rx.header_translated || rx.fcs_error) {
        for (uint32_t i = 0; !stats.unreadable && i < 4 && 4 * i + 4 <= len; ++i)
            stats.first[i] = get32(buf + 4 * i);
        ++stats.unreadable;
        return;
    }
    ++stats.frames;
    if (rx.len && !(rx.data[0] & 0x0fu)) ++stats.kinds[rx.data[0] >> 4];
    if (rx.has_signal && (!stats.strongest || rx.signal > stats.strongest)) stats.strongest = rx.signal;
    wlan::Bss bss;
    if (!wlan::parse_beacon(rx.data, rx.len, bss)) {
        ++stats.other;
        return;
    }
    ++stats.beacons;
    bss.band = rx.band;
    if (rx.band != band || !bss.channel) bss.channel = rx.channel;
    bss.signal = rx.has_signal ? rx.signal : -127;
    wlan::scan_add(table, bss);
    if (!target || bss.ssid_len != target->ssid_len || !wlan::joinable(bss) || bss.band == wlan::kBand6g) return;
    for (uint32_t i = 0; i < bss.ssid_len; ++i)
        if (bss.ssid[i] != target->ssid[i]) return;
    if (!target->found || bss.signal > target->best.signal) target->best = bss;
    target->found = true;
}

bool drain_data(Dev &dev, uint8_t band, wlan::ScanTable &table, ScanStats &stats, ScanTarget *target) noexcept {
    bool any = false;
    uint32_t len = 0;
    /* at most one ring's worth per turn: a busy channel must not keep the deadline from counting */
    for (uint32_t i = 0; i < kRxEntries && ring_receive(dev, dev.rx_data, dev.work->frame, sizeof(dev.work->frame), len, 0) == Err::kOk;
         ++i) {
        any = true;
        take_frame(dev.work->frame, len < sizeof(dev.work->frame) ? len : sizeof(dev.work->frame), band, table, stats, target);
    }
    return any;
}

} // namespace

uint8_t *Tlv::add(uint16_t tag, uint32_t body) noexcept {
    if (full || body > cap || len > cap - body || cap - body - len < 4) {
        full = true;
        return nullptr;
    }
    uint8_t *p = buf + len;
    zero(p, 4 + body);
    put16(p, tag);
    put16(p + 2, 4 + body);
    len += 4 + body;
    return p + 4;
}

Err uni(Dev &dev, uint16_t cid, const uint8_t *payload, uint32_t n, uint8_t *event, uint32_t cap, uint32_t &event_len,
        bool query) noexcept {
    if (n > kUniMax) return Err::kTooLong;
    uint8_t head[kUniHeader] = {};
    dev.seq = (dev.seq + 1) & 0xf;
    if (!dev.seq) dev.seq = 1;
    const uint32_t total = kUniHeader + n;
    put32(head, total | 2u << 23 | 0x20u << 25);
    put32(head + 4, 1u << 14);
    put16(head + kTxdBytes, total - kTxdBytes);
    put16(head + 34, cid);
    head[37] = 0xa0;
    head[39] = dev.seq;
    head[43] = query ? kOptionQuery : kOptionSet;
    Err e = ring_send(dev, dev.wm, head, sizeof(head), payload, n);
    if (e != Err::kOk) return e;
    for (uint32_t i = 0; i < 64; ++i) {
        e = ring_receive(dev, dev.rx_mcu, event, cap, event_len, kEventTimeoutUs);
        if (e != Err::kOk) return e;
        if (event_len > cap) event_len = cap;
        if (event_len >= kPayload && event[37] == dev.seq) return Err::kOk;
    }
    return Err::kEventTimeout;
}

Err uni(Dev &dev, uint16_t cid, const uint8_t *payload, uint32_t n) noexcept {
    uint32_t len = 0;
    const Err e = uni(dev, cid, payload, n, dev.work->answer, sizeof(dev.work->answer), len);
    if (e != Err::kOk) return e;
    if (cid == kUniDevInfo || cid == kUniBssInfo || cid == kUniStaRec) {
        if (len < kEventStatus + 4 || get32(dev.work->answer + kEventStatus) != 0) return Err::kMcuRefused;
    }
    return Err::kOk;
}

Err efuse_byte(Dev &dev, uint32_t offset, uint8_t &value) noexcept {
    uint8_t req[32] = {};
    put16(req + 4, 1); /* access */
    put16(req + 6, sizeof(req) - 4);
    put32(req + 8, offset & ~15u);
    uint32_t len = 0;
    const Err e = uni(dev, kUniEfuse, req, sizeof(req), dev.work->answer, sizeof(dev.work->answer), len, true);
    if (e != Err::kOk) return e;
    const uint32_t at = kPayload + 48 + (offset & 15u); /* reserved, tag, length, ten words, then the block */
    if (len <= at) return Err::kMcuRefused;
    value = dev.work->answer[at];
    return Err::kOk;
}

Err radio_setup(Dev &dev) noexcept {
    uint8_t req[12] = {};
    put16(req + 4, 2); /* buffer mode: the card takes its own efuse, whole */
    put16(req + 6, sizeof(req) - 4);
    req[9] = 1;
    const Err e = uni(dev, kUniEfuse, req, sizeof(req));
    return e != Err::kOk ? e : mac_setup(dev.io);
}

Err add_interface(Dev &dev, const uint8_t mac[6]) noexcept {
    uint8_t info[16] = {}; /* omac 0, band 0; DEV_INFO_ACTIVE */
    put16(info + 6, 12);
    info[8] = 1;
    for (int i = 0; i < 6; ++i)
        info[10 + i] = mac[i];
    Err e = uni(dev, kUniDevInfo, info, sizeof(info));
    if (e != Err::kOk) return e;
    uint8_t bss[36] = {};
    bss[0] = kBssIndex;
    put16(bss + 6, 32); /* UNI_BSS_INFO_BASIC */
    bss[8] = 1;         /* active */
    put32(bss + 12, 1u | 1u << 16); /* infrastructure station */
    bss[16] = 1;                    /* not connected */
    put16(bss + 24, kWlanSelf);
    put16(bss + 30, kWlanSelf);
    return uni(dev, kUniBssInfo, bss, sizeof(bss));
}

Err rx_filter(Dev &dev) noexcept {
    uint8_t req[72] = {}; /* band 0; mode 0: the flags, not a bit map */
    put16(req + 4, 0x0c);
    put16(req + 6, sizeof(req) - 4);
    put32(req + 12, 1u << 31); /* enable; no broken, control or foreign frames */
    return uni(dev, kUniBandConfig, req, sizeof(req));
}

Err load_clc(Dev &dev, const uint8_t *ram, size_t size, uint32_t &sent) noexcept {
    sent = 0;
    uint32_t len = 0;
    Err e = Err::kOk;
    const uint8_t *clc = clc_region(ram, size, len, e);
    if (!clc) return e;
    uint8_t type = 0;
    if ((e = efuse_byte(dev, kHwTypeOffset, type)) != Err::kOk) return e;
    for (uint32_t at = 0; at < len;) {
        if (len - at < kClcHeader) return Err::kBadClc;
        const uint32_t n = get32(clc + at);
        if (n < kClcHeader || n > len - at) return Err::kBadClc;
        /* tables 0 and 1 are the power limits; the hardware type must be this card's */
        if (clc[at + 4] < 2 && (clc[at + 7] & 3u) == (type & 3u))
            if ((e = send_clc(dev, clc + at, n, sent)) != Err::kOk) return e;
        at += n;
    }
    return Err::kOk;
}

uint32_t band_channels(uint8_t band, Channel out[kMaxBandChannels]) noexcept {
    uint32_t n = 0;
    if (band == wlan::kBand2g) {
        for (uint32_t c = 1; c <= 13; ++c)
            out[n++] = {static_cast<uint8_t>(c), c > 11 ? kNoTransmit : 0u};
    } else if (band == wlan::kBand5g) {
        for (uint32_t c = 36; c <= 64; c += 4)
            out[n++] = {static_cast<uint8_t>(c), c >= 52 ? kNoTransmit | kRadar : kNoTransmit};
        for (uint32_t c = 100; c <= 144; c += 4)
            out[n++] = {static_cast<uint8_t>(c), kNoTransmit | kRadar};
        for (uint32_t c = 149; c <= 165; c += 4)
            out[n++] = {static_cast<uint8_t>(c), kNoTransmit};
    } else if (band == wlan::kBand6g) {
        for (uint32_t c = 1; c <= 233; c += 4)
            out[n++] = {static_cast<uint8_t>(c), kNoTransmit};
    }
    return n;
}

Err set_domain(Dev &dev, uint32_t bands) noexcept {
    uint8_t *const cmd = dev.work->cmd;
    zero(cmd, 16);
    cmd[0] = '0', cmd[1] = '0';
    cmd[5] = 3, cmd[6] = 3; /* up to 160 MHz on 5 and 6 GHz */
    put16(cmd + 8, 2);
    uint32_t len = 16;
    for (uint8_t band = wlan::kBand2g; band <= wlan::kBand6g; ++band) {
        Channel ch[kMaxBandChannels];
        const uint32_t n = bands & (1u << band) ? band_channels(band, ch) : 0u;
        cmd[12 + band - 1] = static_cast<uint8_t>(n);
        for (uint32_t i = 0; i < n && len + 8 <= kUniMax; ++i, len += 8) {
            put16(cmd + len, ch[i].number);
            put16(cmd + len + 2, 0);
            put32(cmd + len + 4, ch[i].flags);
        }
    }
    put16(cmd + 10, len - 8);
    return uni(dev, kUniSetDomain, cmd, len);
}

Err scan(Dev &dev, uint8_t band, wlan::ScanTable &table, ScanStats &stats, ScanTarget *target) noexcept {
    Channel ch[kMaxBandChannels];
    const uint32_t n = band_channels(band, ch);
    if (!n) return Err::kTooLong;
    dev.scan_seq = (dev.scan_seq + 1) & 0x7f;
    uint8_t *const cmd = dev.work->cmd;
    zero(cmd, 4);
    cmd[0] = dev.scan_seq;
    cmd[1] = kBssIndex;
    Tlv t{cmd, kUniMax, 4, false};
    uint8_t *req = t.add(1, 16);             /* type 0: passive, no probe requests */
    if (req) req[2] = 1u << 5;               /* split scan */
    if (req) {
        put16(req + 4, kDwellMs), put16(req + 6, kDwellMs); /* shortest and usual stay on a channel */
        put16(req + 8, n * kDwellMs);
    }
    uint8_t *ssid = t.add(10, 364);          /* room for ten names */
    if (ssid) ssid[0] = 1;                   /* any */
    uint8_t *bssid = t.add(11, 12);
    if (bssid)
        for (int i = 0; i < 6; ++i)
            bssid[i] = 0xff;
    uint8_t *chan = t.add(12, 132);
    if (chan) {
        chan[0] = 4; /* the channels listed */
        chan[1] = static_cast<uint8_t>(n);
        for (uint32_t i = 0; i < n; ++i)
            chan[4 + 2 * i] = band, chan[5 + 2 * i] = ch[i].number;
    }
    (void)t.add(14, 8); /* no random address */
    if (t.full) return Err::kTooLong;
    Err e = uni(dev, kUniScan, cmd, t.len);
    if (e != Err::kOk) return e;

    for (uint32_t waited = 0; waited < kScanTimeoutUs;) {
        const bool frames = drain_data(dev, band, table, stats, target);
        uint32_t len = 0;
        bool event = false;
        /* the firmware passes management frames on between its own events */
        uint8_t *const buf = dev.work->frame;
        if (ring_receive(dev, dev.rx_mcu, buf, sizeof(dev.work->frame), len, 0) == Err::kOk) {
            event = true;
            if (len > sizeof(dev.work->frame)) len = sizeof(dev.work->frame);
            RxFrame rx;
            if (parse_rx(buf, len, rx)) {
                ++stats.by_mcu;
                take_frame(buf, len, band, table, stats, target);
            } else if (len >= kEventHeader && buf[kEventEid] == kEventScanDone) {
                (void)drain_data(dev, band, table, stats, target);
                return Err::kOk;
            }
        }
        if (!frames && !event) dev.io.sleep_us(dev.io.ctx, kScanStepUs);
        waited += kScanStepUs;
        stats.ms = waited / 1000u;
    }
    return Err::kEventTimeout;
}

} // namespace malum::mt7925
