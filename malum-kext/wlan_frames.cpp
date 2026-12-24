/* See wlan_frames.hpp. */
#include "wlan_frames.hpp"

namespace malum::wlan {

namespace {

constexpr uint8_t kIeSsid = 0, kIeDsParams = 3, kIeRsn = 48, kIeHtOperation = 61, kIeVendor = 221,
                  kIeExtension = 255, kExtHeOperation = 36;
constexpr uint16_t kCapPrivacy = 1u << 4;

uint32_t le16(const uint8_t *p) noexcept {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8;
}
bool rsn_oui(const uint8_t *p) noexcept {
    return p[0] == 0x00 && p[1] == 0x0f && p[2] == 0xac;
}
void copy(uint8_t *to, const uint8_t *from, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        to[i] = from[i];
}

/* A count and that many 4-byte suites at `at`: the known types as bits. */
bool suites(const uint8_t *body, uint32_t len, uint32_t &at, uint32_t &bits) noexcept {
    if (len - at < 2) return false;
    const uint32_t n = le16(body + at);
    at += 2;
    if (n > (len - at) / 4) return false;
    for (uint32_t i = 0; i < n; ++i, at += 4)
        if (rsn_oui(body + at) && body[at + 3] < 32) bits |= 1u << body[at + 3];
    return true;
}

Security classify(const Bss &b, bool wpa1) noexcept {
    if (b.rsn.present) {
        const bool psk = b.rsn.akm & (kAkmPsk | kAkmPskSha256 | kAkmFtPsk), sae = b.rsn.akm & (kAkmSae | kAkmSaeExt);
        if (psk && sae) return Security::kWpa2Wpa3;
        if (sae) return Security::kWpa3Sae;
        if (psk) return Security::kWpa2Psk;
        if (b.rsn.akm & kAkm8021x) return Security::k8021x;
        if (b.rsn.akm & kAkmOwe) return Security::kOwe;
        return Security::kOther;
    }
    if (wpa1) return Security::kWpa;
    return b.capability & kCapPrivacy ? Security::kWep : Security::kOpen;
}

} // namespace

const char *security_name(Security s) noexcept {
    switch (s) {
    case Security::kOpen: return "open";
    case Security::kWep: return "WEP";
    case Security::kWpa: return "WPA";
    case Security::kWpa2Psk: return "WPA2-PSK";
    case Security::kWpa3Sae: return "WPA3-SAE";
    case Security::kWpa2Wpa3: return "WPA2/WPA3";
    case Security::k8021x: return "802.1X";
    case Security::kOwe: return "OWE";
    case Security::kOther: break;
    }
    return "other";
}

const uint8_t *find_element(const uint8_t *ies, uint32_t size, uint8_t id, uint32_t &len) noexcept {
    for (uint32_t at = 0; size - at >= 2;) {
        const uint32_t n = ies[at + 1];
        if (n > size - at - 2) break;
        if (ies[at] == id) {
            len = n;
            return ies + at + 2;
        }
        at += 2 + n;
    }
    len = 0;
    return nullptr;
}

bool parse_rsn(const uint8_t *body, uint32_t len, Rsn &rsn) noexcept {
    rsn = {};
    /* everything after the version is optional; the defaults are CCMP and 802.1X */
    if (len < 2 || le16(body) != 1) return false;
    rsn.present = true;
    rsn.group = kCipherCcmp;
    rsn.pairwise = 1u << kCipherCcmp;
    rsn.akm = kAkm8021x;
    uint32_t at = 2;
    if (at == len) return true;
    if (len - at < 4) return false;
    rsn.group = rsn_oui(body + at) ? body[at + 3] : 0;
    at += 4;
    if (at == len) return true;
    rsn.pairwise = 0;
    if (!suites(body, len, at, rsn.pairwise)) return false;
    if (at == len) return true;
    rsn.akm = 0;
    if (!suites(body, len, at, rsn.akm)) return false;
    if (len - at >= 2) rsn.capabilities = static_cast<uint16_t>(le16(body + at));
    return true;
}

bool parse_beacon(const uint8_t *frame, uint32_t len, Bss &bss) noexcept {
    bss = {};
    if (len < kMacHeader + kBeaconFixed || (frame[0] != 0x80 && frame[0] != 0x50)) return false;
    copy(bss.bssid, frame + 16, 6);
    bss.interval = static_cast<uint16_t>(le16(frame + kMacHeader + 8));
    bss.capability = static_cast<uint16_t>(le16(frame + kMacHeader + 10));
    const uint8_t *ies = frame + kMacHeader + kBeaconFixed;
    const uint32_t size = len - kMacHeader - kBeaconFixed;
    uint32_t n = 0;

    const uint8_t *e = find_element(ies, size, kIeSsid, n);
    if (e && n <= sizeof(bss.ssid)) {
        copy(bss.ssid, e, n);
        bss.ssid_len = static_cast<uint8_t>(n);
    }
    if ((e = find_element(ies, size, kIeDsParams, n)) && n >= 1)
        bss.channel = e[0];
    else if ((e = find_element(ies, size, kIeHtOperation, n)) && n >= 1)
        bss.channel = e[0];

    bool wpa1 = false, bad_rsn = false;
    for (uint32_t at = 0; size - at >= 2;) {
        const uint32_t id = ies[at], bytes = ies[at + 1];
        if (bytes > size - at - 2) break;
        const uint8_t *body = ies + at + 2;
        if (id == kIeRsn && !bss.rsn.present && !parse_rsn(body, bytes, bss.rsn)) bad_rsn = true;
        if (id == kIeVendor && bytes >= 4 && body[0] == 0x00 && body[1] == 0x50 && body[2] == 0xf2 && body[3] == 1)
            wpa1 = true;
        /* HE operation: id, parameters(3), color(1), MCS(2), then VHT info(3), co-hosted(1), 6 GHz info, by flags */
        if (id == kIeExtension && bytes >= 7 && body[0] == kExtHeOperation && !bss.channel) {
            const uint32_t params = uint32_t(body[1]) | uint32_t(body[2]) << 8 | uint32_t(body[3]) << 16;
            const uint32_t skip = 7u + (params & (1u << 14) ? 3u : 0u) + (params & (1u << 15) ? 1u : 0u);
            if ((params & (1u << 17)) && bytes > skip) bss.channel = body[skip];
        }
        at += 2 + bytes;
    }
    bss.security = bad_rsn && !bss.rsn.present ? Security::kOther : classify(bss, wpa1);
    if (bad_rsn) bss.rsn = {};
    return true;
}

void scan_add(ScanTable &t, const Bss &bss) noexcept {
    ScanEntry *e = nullptr;
    for (uint32_t i = 0; i < t.count && !e; ++i) {
        bool same = true;
        for (int k = 0; k < 6; ++k)
            same = same && t.entry[i].bssid[k] == bss.bssid[k];
        if (same) e = &t.entry[i];
    }
    if (e && bss.signal <= e->signal) return;
    if (!e) {
        if (t.count >= kScanEntries) {
            ++t.dropped;
            return;
        }
        e = &t.entry[t.count++];
        copy(e->bssid, bss.bssid, 6);
    }
    e->band = bss.band;
    e->channel = bss.channel;
    e->signal = bss.signal;
    e->security = bss.security;
}

} // namespace malum::wlan
