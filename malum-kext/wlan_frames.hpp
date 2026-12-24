#pragma once
/* IEEE 802.11 as far as a station needs it to read what comes from the air. Every length is taken from the
 * buffer's size, never from the frame alone. Pure: host-tested and fuzzed (tests/wlan_driver.cpp). */
#include <stddef.h>
#include <stdint.h>

namespace malum::wlan {

inline constexpr uint32_t kMacHeader = 24, kBeaconFixed = 12; /* timestamp, interval, capability */
inline constexpr uint8_t kBand2g = 1, kBand5g = 2, kBand6g = 3; /* also the card's numbers */

/* RSN suite types under the 00-0F-AC OUI */
inline constexpr uint8_t kCipherTkip = 2, kCipherCcmp = 4;
inline constexpr uint32_t kAkm8021x = 1u << 1, kAkmPsk = 1u << 2, kAkmFtPsk = 1u << 4, kAkmPskSha256 = 1u << 6,
                          kAkmSae = 1u << 8, kAkmOwe = 1u << 18, kAkmSaeExt = 1u << 24;
inline constexpr uint16_t kMfpRequired = 1u << 6, kMfpCapable = 1u << 7;

struct Rsn {
    bool present;
    uint8_t group;    /* cipher type */
    uint32_t pairwise; /* bit per cipher type */
    uint32_t akm;      /* bit per AKM type */
    uint16_t capabilities;
};
/* The body of an RSN element (id 48). False if it is cut short where a count promises more. */
bool parse_rsn(const uint8_t *body, uint32_t len, Rsn &rsn) noexcept;

enum class Security : uint8_t { kOpen, kWep, kWpa, kWpa2Psk, kWpa3Sae, kWpa2Wpa3, k8021x, kOwe, kOther };
const char *security_name(Security s) noexcept;

struct Bss {
    uint8_t bssid[6];
    uint8_t ssid[32];
    uint8_t ssid_len;
    uint8_t channel; /* 0: the frame does not say */
    uint8_t band;    /* set by the caller */
    int8_t signal;   /* set by the caller, dBm */
    uint16_t capability, interval;
    Security security;
    Rsn rsn;
};
/* A beacon or probe response, from the frame control field on. */
bool parse_beacon(const uint8_t *frame, uint32_t len, Bss &bss) noexcept;

/* The element `id` in `ies`, null if absent; `len` its body's length. */
const uint8_t *find_element(const uint8_t *ies, uint32_t size, uint8_t id, uint32_t &len) noexcept;

/* What the scan keeps: nothing that names a network, the BSSID only to count each one once. */
struct ScanEntry {
    uint8_t bssid[6];
    uint8_t band, channel;
    int8_t signal;
    Security security;
};
inline constexpr uint32_t kScanEntries = 96;
struct ScanTable {
    ScanEntry entry[kScanEntries];
    uint32_t count, dropped; /* dropped: new ones that did not fit */
};
void scan_add(ScanTable &t, const Bss &bss) noexcept;

} // namespace malum::wlan
