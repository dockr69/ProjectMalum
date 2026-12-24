/* See mt7925_rx.hpp. */
#include "mt7925_rx.hpp"

namespace malum::mt7925 {

namespace {

constexpr uint32_t kRxd = 32, kGroup = 16, kGroup5 = 96;
constexpr uint32_t kTypeNormal = 2, kTypeEvent = 7, kSwTypeMask = 0x380f, kSwTypeFrame = 0x3801;

uint32_t le32(const uint8_t *p) noexcept {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

} // namespace

bool parse_rx(const uint8_t *buf, uint32_t size, RxFrame &out) noexcept {
    out = {};
    if (size < kRxd) return false;
    const uint32_t d0 = le32(buf), d1 = le32(buf + 4), d2 = le32(buf + 8), d3 = le32(buf + 12);
    const uint32_t len = d0 & 0xffffu, type = d0 >> 27, flag = (d0 >> 16) & 0xfu;
    if (len < kRxd || len > size) return false;
    if (type != kTypeNormal && !(type == kTypeEvent && flag == 1) && ((d0 >> 16) & kSwTypeMask) != kSwTypeFrame)
        return false;
    if (d2 & (1u << 23)) return false; /* A-MSDU error */

    uint32_t at = kRxd;
    const auto take = [&](uint32_t n) {
        const uint32_t from = at;
        at += n;
        return from;
    };
    const uint32_t groups = d1 >> 16; /* bit n: group n+1 */
    uint32_t g1 = 0, g3 = 0;
    if (groups & (1u << 3)) take(kGroup);
    if (groups & (1u << 0)) g1 = take(kGroup);
    if (groups & (1u << 1)) take(kGroup);
    if (groups & (1u << 2)) {
        g3 = take(kGroup);
        if (groups & (1u << 4)) take(kGroup5);
    }
    at += 2u * ((d2 >> 13) & 7u); /* padding in front of the frame */
    if (at >= len) return false;

    out.data = buf + at;
    out.len = len - at;
    out.header_translated = d2 & (1u << 7);
    const uint32_t ch = (d3 >> 8) & 0xffu;
    out.band = ch > 180 ? 3 : ch > 14 ? 2 : 1;
    out.channel = static_cast<uint8_t>(ch > 180 ? (ch - 181) * 4 + 1 : ch);
    out.wlan_idx = static_cast<uint16_t>(d1 & 0xfffu);
    out.key_id = static_cast<uint8_t>((d1 >> 21) & 3u);
    out.sec_mode = static_cast<uint8_t>((d2 >> 16) & 0x1fu);
    out.cipher_mismatch = d1 & ((1u << 23) | (1u << 24));
    out.icv_error = d1 & (1u << 25);
    out.mic_error = d1 & (1u << 26);
    out.fcs_error = d3 & (1u << 24);
    if (g1) {
        out.has_pn = true;
        for (int i = 0; i < 6; ++i)
            out.pn[i] = buf[g1 + 5 - i];
    }
    if (g3) { /* four RCPI bytes in the group's fourth word; dBm = (rcpi - 220) / 2 */
        const uint32_t v = le32(buf + g3 + 12);
        int best = -128;
        for (int i = 0; i < 4; ++i) {
            const int dbm = (static_cast<int>((v >> (8 * i)) & 0xffu) - 220) / 2;
            if (dbm < 0 && dbm > best) best = dbm;
        }
        out.has_signal = best > -128;
        out.signal = static_cast<int8_t>(best);
    }
    return true;
}

} // namespace malum::mt7925
