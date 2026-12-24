/* See mt7925_mcu.hpp. Messages are built byte by byte (little endian). */
#include "mt7925_mcu.hpp"

namespace malum::mt7925 {

namespace {

constexpr uint32_t kTxdBytes = 32;
/* TXD word 0 above the length: packet format "command", queue RX_Q0 of the MCU port; word 1: header format */
constexpr uint32_t kTxd0 = 2u << 23 | 0x20u << 25, kTxd1 = 1u << 14;
constexpr uint8_t kPktId = 0xa0, kQueryNone = 3, kUniOption = 0x6;
constexpr uint32_t kEventSeq = 37, kShortEvent = 40; /* a semaphore or finish answer: status right at 40 */
constexpr uint32_t kMaxStrayEvents = 64;
constexpr uint32_t kReadyTries = 1500;
constexpr uint16_t kCapMac = 7, kCapPhy = 8, kCap6g = 0x18, kCapChip = 0x20;
constexpr uint32_t kNeedResponse = 1u << 31, kModeEncrypt = 1u << 0, kModeResetIv = 1u << 3, kModeScramble = 1u << 6;


void put16(uint8_t *p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}
void put32(uint8_t *p, uint32_t v) noexcept {
    put16(p, v);
    put16(p + 2, v >> 16);
}
uint32_t get16(const uint8_t *p) noexcept {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8;
}

uint8_t next_seq(Dev &dev) noexcept {
    dev.seq = (dev.seq + 1) & 0xf;
    if (!dev.seq) dev.seq = 1;
    return dev.seq;
}

/* Sends header and payload on the command ring and waits for the event with the same sequence number. */
Err transact(Dev &dev, const uint8_t *head, uint32_t head_len, const void *payload, uint32_t n, uint8_t seq,
             uint8_t *event, uint32_t cap, uint32_t &event_len) noexcept {
    Err e = ring_send(dev, dev.wm, head, head_len, payload, n);
    if (e != Err::kOk) return e;
    for (uint32_t i = 0; i < kMaxStrayEvents; ++i) {
        e = ring_receive(dev, dev.rx_mcu, event, cap, event_len, kEventTimeoutUs);
        if (e != Err::kOk) return e;
        if (event_len > kShortEvent && cap > kEventSeq && event[kEventSeq] == seq) return Err::kOk;
    }
    return Err::kEventTimeout;
}

void txd(uint8_t *head, uint32_t total) noexcept {
    put32(head, total | kTxd0);
    put32(head + 4, kTxd1);
    put16(head + kTxdBytes, total - kTxdBytes);
}

Err download(Dev &dev, uint32_t addr, const uint8_t *data, uint32_t len, uint32_t mode) noexcept {
    uint8_t req[12], event[64];
    uint32_t got = 0;
    put32(req, addr);
    put32(req + 4, len);
    put32(req + 8, mode);
    const bool patch = addr == kPatchStartAddr0 || addr == kPatchStartAddr1;
    Err e = command(dev, patch ? kCmdPatchStart : kCmdTargetAddress, req, sizeof(req), event, sizeof(event), got);
    for (uint32_t at = 0; e == Err::kOk && at < len; at += kFwdlChunk) {
        const uint32_t n = len - at < kFwdlChunk ? len - at : kFwdlChunk;
        e = ring_send(dev, dev.fwdl, nullptr, 0, data + at, n); /* FW_SCATTER: the bytes alone, no answer */
    }
    return e;
}

} // namespace

Err command(Dev &dev, uint8_t cid, const void *payload, uint32_t n, uint8_t *event, uint32_t cap,
            uint32_t &event_len) noexcept {
    uint8_t head[kCmdHeader] = {};
    const uint8_t seq = next_seq(dev);
    txd(head, kCmdHeader + n);
    put16(head + 34, 0x8000); /* pq_id: MCU port, RX_Q0 */
    head[36] = cid;
    head[37] = kPktId;
    head[38] = kQueryNone;
    head[39] = seq;
    return transact(dev, head, sizeof(head), payload, n, seq, event, cap, event_len);
}

Err patch_semaphore(Dev &dev, uint32_t op, uint8_t &status) noexcept {
    uint8_t req[4], event[64] = {};
    uint32_t len = 0;
    put32(req, op);
    const Err e = command(dev, kCmdPatchSem, req, sizeof(req), event, sizeof(event), len);
    status = e == Err::kOk ? event[kShortEvent] : 0;
    return e;
}

uint32_t patch_mode(uint32_t sec_info) noexcept {
    uint32_t mode = kNeedResponse;
    if (sec_info == 0xffffffffu) return mode;
    const uint32_t type = sec_info >> 24;
    if (type == 1) /* AES: the low two bits of the key index */
        mode |= kModeEncrypt | (sec_info & 3u) << 1 | kModeResetIv;
    else if (type == 2)
        mode |= kModeEncrypt | kModeScramble | kModeResetIv;
    return mode;
}

uint32_t ram_mode(uint8_t feature_set) noexcept {
    uint32_t mode = kNeedResponse | (feature_set & 0x6u); /* key index: same two bits in both */
    if (feature_set & 1u) mode |= kModeEncrypt | kModeResetIv;
    if (feature_set & 0x10u) mode |= kModeScramble;
    return mode;
}

Err load_patch(Dev &dev, const uint8_t *file, size_t size) noexcept {
    Patch patch;
    Err e = parse_patch(file, size, patch);
    if (e != Err::kOk) return e;
    uint8_t status = 0;
    if ((e = patch_semaphore(dev, kSemGet, status)) != Err::kOk) return e;
    if (status == kSemIsDownloaded) return Err::kOk;
    if (status != kSemGranted) return Err::kPatchSemaphore;

    for (uint32_t i = 0; e == Err::kOk && i < patch.sections; ++i) {
        const PatchSection &s = patch.section[i];
        e = download(dev, s.addr, file + s.offset, s.len, patch_mode(s.sec_info));
    }
    if (e == Err::kOk) {
        const uint8_t req[4] = {};
        uint8_t event[64] = {};
        uint32_t len = 0;
        e = command(dev, kCmdPatchFinish, req, sizeof(req), event, sizeof(event), len);
        if (e == Err::kOk && event[kShortEvent] != 0) e = Err::kPatchRefused;
    }
    const Err released = patch_semaphore(dev, kSemRelease, status);
    if (e != Err::kOk) return e;
    if (released != Err::kOk) return released;
    return status == kSemReleased ? Err::kOk : Err::kPatchSemaphore;
}

Err load_ram(Dev &dev, const uint8_t *file, size_t size) noexcept {
    Ram ram;
    Err e = parse_ram(file, size, ram);
    if (e != Err::kOk) return e;
    uint32_t start = 0;
    for (uint32_t i = 0; i < ram.regions; ++i) {
        const RamRegion &r = ram.region[i];
        if (r.feature_set & kRegionNotDownloaded) continue;
        if (r.feature_set & 0x20u) start = r.addr;
        if ((e = download(dev, r.addr, file + r.offset, r.len, ram_mode(r.feature_set))) != Err::kOk) return e;
    }
    uint8_t req[8], event[64] = {};
    uint32_t len = 0;
    put32(req, start ? 1u : 0u); /* option: start at the given address */
    put32(req + 4, start);
    if ((e = command(dev, kCmdFwStart, req, sizeof(req), event, sizeof(event), len)) != Err::kOk) return e;
    for (uint32_t i = 0; i < kReadyTries; ++i) {
        uint32_t v = 0;
        if ((e = read32(dev.io, kConnMisc, v)) != Err::kOk) return e;
        if (v != 0xffffffffu && (v & kFwReady) == kFwReady) return Err::kOk;
        dev.io.sleep_us(dev.io.ctx, 1000);
    }
    return Err::kNotReady;
}

Err read_capability(Dev &dev, Capability &cap) noexcept {
    cap = {};
    uint8_t head[kUniHeader] = {};
    const uint8_t seq = next_seq(dev);
    uint8_t req[8] = {};
    put16(req + 4, kUniNicCapability);
    put16(req + 6, 4);
    txd(head, kUniHeader + sizeof(req));
    put16(head + 34, kUniChipConfig);
    head[37] = kPktId;
    head[39] = seq;
    head[43] = kUniOption;
    uint32_t len = 0;
    const Err e = transact(dev, head, sizeof(head), req, sizeof(req), seq, dev.work->event, sizeof(dev.work->event), len);
    if (e != Err::kOk) return e;
    if (len > sizeof(dev.work->event)) len = sizeof(dev.work->event);
    if (len < kEventHeader + 4) return Err::kNoCapability;

    uint32_t at = kEventHeader + 4;
    for (uint32_t n = get16(dev.work->event + kEventHeader); n && at + 4 <= len; --n) {
        const uint32_t tag = get16(dev.work->event + at), size = get16(dev.work->event + at + 2);
        if (size < 4 || size > len - at) break;
        const uint8_t *data = dev.work->event + at + 4;
        const uint32_t bytes = size - 4;
        if (tag == kCapMac && bytes >= 6) {
            for (int i = 0; i < 6; ++i)
                cap.mac[i] = data[i];
            cap.has_mac = true;
        } else if (tag == kCapPhy && bytes >= 11) {
            /* ht vht 5g max_bw nss dbdc tx_ldpc rx_ldpc tx_stbc rx_stbc hw_path he eht */
            cap.has_5ghz = data[2];
            cap.max_bw = data[3];
            cap.nss = data[4];
            cap.dbdc = data[5];
            cap.he = bytes > 11 ? data[11] : 0;
            cap.eht = bytes > 12 ? data[12] : 0;
            cap.has_phy = true;
        } else if (tag == kCap6g && bytes >= 1) {
            cap.has_6ghz = data[0];
        } else if (tag == kCapChip && bytes >= 8) {
            for (int i = 7; i >= 0; --i)
                cap.chip_cap = cap.chip_cap << 8 | data[i];
        }
        at += size;
    }
    return cap.has_mac || cap.has_phy ? Err::kOk : Err::kNoCapability;
}

} // namespace malum::mt7925
