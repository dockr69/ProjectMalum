#pragma once
/* The station's side of the WPA2-PSK 4-way and group handshakes (IEEE 802.11 12.7), for the root helper.
 * Cryptography from CommonCrypto. Takes Ethernet frames of type 0x888e from the air: every length is checked.
 * Host-tested and fuzzed (tests/wpa_driver.cpp). WPA3-SAE is not here yet: it yields a PMK by other means, the
 * handshakes below then differ only in the AKM's key derivation and MIC. */
#include <stddef.h>
#include <stdint.h>

namespace malum::wpa {

inline constexpr uint32_t kPmkLen = 32, kNonceLen = 32, kKeyLen = 16, kRsnMax = 64, kFrameMax = 512;

/* PBKDF2-HMAC-SHA1, 4096 rounds. False for a passphrase that is not 8 to 63 characters or a bad SSID. */
bool derive_pmk(const char *passphrase, size_t passphrase_len, const uint8_t *ssid, size_t ssid_len,
                uint8_t pmk[kPmkLen]) noexcept;

struct Handshake {
    uint8_t pmk[kPmkLen];
    uint8_t ap[6], own[6];
    uint8_t own_rsn[kRsnMax], ap_rsn[kRsnMax]; /* whole elements */
    uint32_t own_rsn_len, ap_rsn_len;
    uint8_t anonce[kNonceLen], snonce[kNonceLen];
    uint8_t next_ptk[48], ptk[48]; /* KCK, KEK, TK; `ptk` is the one in use */
    bool have_next, have_ptk, have_replay, have_gtk;
    uint64_t replay; /* of the last message whose MIC held */
    uint8_t gtk[kKeyLen];
    uint8_t gtk_index;
};

/* What to do after a frame: send `reply` first, then install the keys, then open the port. */
struct Action {
    uint8_t reply[kFrameMax]; /* an Ethernet frame */
    uint32_t reply_len;
    bool install_ptk, install_gtk, complete;
    uint8_t tk[kKeyLen], gtk[kKeyLen];
    uint8_t gtk_index;
    uint8_t rsc[6];
    const char *note; /* why a frame was dropped; names no key and no address */
};

void start(Handshake &h, const uint8_t pmk[kPmkLen], const uint8_t ap[6], const uint8_t own[6],
           const uint8_t *own_rsn, uint32_t own_rsn_len, const uint8_t *ap_rsn, uint32_t ap_rsn_len) noexcept;
/* False: the frame was dropped (see `note`), nothing to do. */
bool handle(Handshake &h, const uint8_t *frame, size_t len, Action &out) noexcept;
void wipe(void *p, size_t n) noexcept;

} // namespace malum::wpa
