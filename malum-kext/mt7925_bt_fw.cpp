/* MT7925 Bluetooth patch image and WMT download framing; see mt7925_bt_fw.hpp. */
#include "mt7925_bt_fw.hpp"

namespace ravyn::mt7925bt {

namespace {

uint32_t le32(const uint8_t *p) { return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t le16(const uint8_t *p) { return uint16_t(p[0] | p[1] << 8); }

}  // namespace

Err parse(const uint8_t *fw, size_t len, Image &out) noexcept {
    if (!fw || len < kHeaderSize + kGlobalSize) return Err::kTooSmall;
    for (int i = 0; i < 16; ++i) out.datetime[i] = char(fw[i]);
    out.datetime[16] = 0;
    out.hwver = le16(fw + 20);
    out.swver = le16(fw + 22);
    out.sections = le32(fw + kHeaderSize + 12);
    if (!out.sections) return Err::kNoSections;
    // 64-bit arithmetic: a count up to 2^32 - 1 times 64 cannot wrap
    const uint64_t need = uint64_t(kHeaderSize) + kGlobalSize + uint64_t(kSectionMapSize) * out.sections;
    return need > len ? Err::kTruncated : Err::kOk;
}

Err section(const uint8_t *fw, size_t len, uint32_t i, Section &out) noexcept {
    Image img{};
    if (const Err e = parse(fw, len, img); e != Err::kOk) return e;
    if (i >= img.sections) return Err::kNoSuchSection;
    const uint8_t *m = fw + kHeaderSize + kGlobalSize + size_t(kSectionMapSize) * i;
    out.type = le32(m);
    out.offset = le32(m + 4);
    out.size = le32(m + 8);
    out.spec = m + kSectionSpecOffset;
    out.dl_addr = le32(out.spec);
    out.dl_size = le32(out.spec + 4);
    out.payload = nullptr;
    if (out.offset > len || out.dl_size > len - out.offset) return Err::kSectionOutOfBounds;
    out.payload = fw + out.offset;
    return Err::kOk;
}

size_t wmt_command(uint8_t op, uint8_t flag, const uint8_t *data, uint16_t dlen, uint8_t *out, size_t cap) noexcept {
    const size_t plen = 5u + dlen;  // WMT header + data
    if (dlen > kBlockSize + 1 || !out || cap < 3 + plen || (dlen && !data)) return 0;
    out[0] = uint8_t(kWmtOpcode), out[1] = uint8_t(kWmtOpcode >> 8), out[2] = uint8_t(plen);
    out[3] = 1;  // direction: host to chip
    out[4] = op;
    out[5] = uint8_t(dlen + 1), out[6] = uint8_t((dlen + 1) >> 8);
    out[7] = flag;
    for (uint16_t k = 0; k < dlen; ++k) out[8 + k] = data[k];
    return 3 + plen;
}

size_t announce(const Section &s, uint8_t *out, size_t cap) noexcept {
    uint8_t data[1 + kSectionSpecSize];
    data[0] = 0;  // legacy download mode
    for (uint32_t k = 0; k < kSectionSpecSize; ++k) data[1 + k] = s.spec[k];
    return wmt_command(kWmtPatchDownload, 0, data, sizeof(data), out, cap);
}

bool Chunker::next(const uint8_t *&data, uint16_t &len, uint8_t &flag) noexcept {
    if (!left) return false;
    len = uint16_t(left < kBlockSize ? left : kBlockSize);
    flag = !started ? kPktStart : left == len ? kPktEnd : kPktContinue;
    started = true;
    data = p;
    p += len;
    left -= len;
    return true;
}

bool firmware_name(uint32_t dev_id, uint32_t fw_version, char *out, size_t cap) noexcept {
    if (dev_id != 0x7925 || !out) return false;
    static const char kPrefix[] = "mediatek/mt7925/BT_RAM_CODE_MT7925_1_";
    static const char kSuffix[] = "_hdr.bin";
    static const char kHex[] = "0123456789abcdef";
    char num[4];
    size_t n = 0;
    for (uint32_t v = (fw_version & 0xff) + 1; v; v >>= 4) num[n++] = kHex[v & 0xf];
    if (cap < sizeof(kPrefix) - 1 + n + sizeof(kSuffix)) return false;
    size_t at = 0;
    for (size_t k = 0; k + 1 < sizeof(kPrefix); ++k) out[at++] = kPrefix[k];
    while (n) out[at++] = num[--n];
    for (size_t k = 0; k < sizeof(kSuffix); ++k) out[at++] = kSuffix[k];
    return true;
}

}  // namespace ravyn::mt7925bt
