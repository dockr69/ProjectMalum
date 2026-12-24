/* See malum_wpa.hpp. */
#define __STDC_WANT_LIB_EXT1__ 1 /* memset_s */
#include <string.h>

#include "malum_wpa.hpp"

#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonKeyDerivation.h>
#include <CommonCrypto/CommonSymmetricKeywrap.h>
#include <stdlib.h>
#include <string.h>

namespace malum::wpa {

namespace {

constexpr size_t kEth = 14, kHeader = 4, kBody = 95, kMicLen = 16;
/* offsets in the EAPOL frame, from its version byte */
constexpr size_t kAtDesc = 4, kAtInfo = 5, kAtReplay = 9, kAtNonce = 17, kAtRsc = 65, kAtMic = 81,
                 kAtDataLen = 97, kAtData = 99;
constexpr uint16_t kVersion2 = 2, kVersionMask = 7, kPairwise = 1u << 3, kInstall = 1u << 6, kAck = 1u << 7,
                   kMic = 1u << 8, kSecure = 1u << 9, kError = 1u << 10, kRequest = 1u << 11, kEncrypted = 1u << 12;

uint16_t be16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] << 8 | p[1]);
}
void put_be16(uint8_t *p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 8);
    p[1] = static_cast<uint8_t>(v);
}
uint64_t be64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v = v << 8 | p[i];
    return v;
}
bool equal(const uint8_t *a, const uint8_t *b, size_t n) { /* in constant time */
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i)
        d |= a[i] ^ b[i];
    return d == 0;
}

void derive_ptk(const Handshake &h, const uint8_t anonce[kNonceLen], const uint8_t snonce[kNonceLen], uint8_t ptk[48]) {
    static const char kLabel[] = "Pairwise key expansion"; /* with its zero byte */
    uint8_t in[sizeof(kLabel) + 12 + 64 + 1], digest[CC_SHA1_DIGEST_LENGTH];
    memcpy(in, kLabel, sizeof(kLabel));
    uint8_t *p = in + sizeof(kLabel);
    const bool ap_first = memcmp(h.ap, h.own, 6) < 0;
    memcpy(p, ap_first ? h.ap : h.own, 6), memcpy(p + 6, ap_first ? h.own : h.ap, 6);
    const bool a_first = memcmp(anonce, snonce, kNonceLen) < 0;
    memcpy(p + 12, a_first ? anonce : snonce, kNonceLen), memcpy(p + 44, a_first ? snonce : anonce, kNonceLen);
    for (uint8_t i = 0; i < 3; ++i) { /* 3 * 20 >= 48 */
        in[sizeof(in) - 1] = i;
        CCHmac(kCCHmacAlgSHA1, h.pmk, kPmkLen, in, sizeof(in), digest);
        memcpy(ptk + i * 20u, digest, i == 2 ? 8 : 20);
    }
    wipe(digest, sizeof(digest));
}

/* HMAC-SHA1-128 over the EAPOL frame with its MIC field as zeros. */
void mic_of(const uint8_t kck[16], const uint8_t *eapol, size_t len, uint8_t mic[kMicLen]) {
    static const uint8_t kZero[kMicLen] = {};
    uint8_t digest[CC_SHA1_DIGEST_LENGTH];
    CCHmacContext c;
    CCHmacInit(&c, kCCHmacAlgSHA1, kck, 16);
    CCHmacUpdate(&c, eapol, kAtMic);
    CCHmacUpdate(&c, kZero, kMicLen);
    CCHmacUpdate(&c, eapol + kAtMic + kMicLen, len - kAtMic - kMicLen);
    CCHmacFinal(&c, digest);
    memcpy(mic, digest, kMicLen);
    wipe(&c, sizeof(c));
}

void reply(const Handshake &h, const uint8_t *request, uint16_t info, const uint8_t *nonce, const uint8_t *data,
           size_t n, const uint8_t kck[16], Action &out) {
    uint8_t *f = out.reply;
    memset(f, 0, sizeof(out.reply));
    memcpy(f, h.ap, 6);
    memcpy(f + 6, h.own, 6);
    put_be16(f + 12, 0x888e);
    uint8_t *e = f + kEth;
    e[0] = request[0]; /* the authenticator's version */
    e[1] = 3;          /* EAPOL-Key */
    put_be16(e + 2, kBody + n);
    e[kAtDesc] = 2; /* RSN */
    put_be16(e + kAtInfo, info);
    memcpy(e + kAtReplay, request + kAtReplay, 8);
    if (nonce) memcpy(e + kAtNonce, nonce, kNonceLen);
    put_be16(e + kAtDataLen, n);
    if (n) memcpy(e + kAtData, data, n);
    mic_of(kck, e, kAtData + n, e + kAtMic);
    out.reply_len = static_cast<uint32_t>(kEth + kAtData + n);
}

/* The group key and the access point's RSN element out of the decrypted key data. */
struct KeyData {
    const uint8_t *gtk, *rsn;
    uint32_t rsn_len;
    uint8_t gtk_index;
};
bool key_data(const uint8_t *p, size_t n, KeyData &out) {
    out = {};
    for (size_t at = 0; n - at >= 2;) {
        const size_t len = p[at + 1];
        if (len > n - at - 2) break; /* the padding: dd 00 00 ... */
        const uint8_t *body = p + at + 2;
        if (p[at] == 48 && !out.rsn) out.rsn = p + at, out.rsn_len = static_cast<uint32_t>(len + 2);
        if (p[at] == 0xdd && len >= 6 && body[0] == 0x00 && body[1] == 0x0f && body[2] == 0xac && body[3] == 1) {
            if (len != 6 + kKeyLen) return false; /* a CCMP group key is 16 bytes */
            out.gtk_index = body[4] & 3u;
            out.gtk = body + 6;
        }
        at += 2 + len;
    }
    return true;
}

/* Verifies the MIC and decrypts the key data. */
bool open_message(const uint8_t ptk[48], const uint8_t *e, size_t len, uint8_t *plain, size_t cap, size_t &n,
                  Action &out) {
    uint8_t mic[kMicLen];
    mic_of(ptk, e, len, mic);
    if (!equal(mic, e + kAtMic, kMicLen)) return out.note = "wrong MIC (wrong password?)", false;
    const size_t wrapped = be16(e + kAtDataLen);
    if (wrapped < 24 || wrapped % 8 || wrapped - 8 > cap) return out.note = "bad key data length", false;
    n = cap;
    if (CCSymmetricKeyUnwrap(kCCWRAPAES, CCrfc3394_iv, CCrfc3394_ivLen, ptk + 16, 16, e + kAtData, wrapped, plain,
                             &n) != kCCSuccess)
        return out.note = "key data does not unwrap", false;
    return true;
}

void take_gtk(Handshake &h, const KeyData &k, const uint8_t *e, Action &out) {
    if (h.have_gtk && h.gtk_index == k.gtk_index && equal(h.gtk, k.gtk, kKeyLen)) return; /* never twice */
    h.have_gtk = true;
    h.gtk_index = k.gtk_index;
    memcpy(h.gtk, k.gtk, kKeyLen);
    out.install_gtk = true;
    out.gtk_index = k.gtk_index;
    memcpy(out.gtk, k.gtk, kKeyLen);
    memcpy(out.rsc, e + kAtRsc, 6);
}

} // namespace

void wipe(void *p, size_t n) noexcept {
    memset_s(p, n, 0, n);
}

bool derive_pmk(const char *passphrase, size_t passphrase_len, const uint8_t *ssid, size_t ssid_len,
                uint8_t pmk[kPmkLen]) noexcept {
    if (passphrase_len < 8 || passphrase_len > 63 || !ssid_len || ssid_len > 32) return false;
    return CCKeyDerivationPBKDF(kCCPBKDF2, passphrase, passphrase_len, ssid, ssid_len, kCCPRFHmacAlgSHA1, 4096, pmk,
                                kPmkLen) == kCCSuccess;
}

void start(Handshake &h, const uint8_t pmk[kPmkLen], const uint8_t ap[6], const uint8_t own[6], const uint8_t *own_rsn,
           uint32_t own_rsn_len, const uint8_t *ap_rsn, uint32_t ap_rsn_len) noexcept {
    wipe(&h, sizeof(h));
    memcpy(h.pmk, pmk, kPmkLen);
    memcpy(h.ap, ap, 6);
    memcpy(h.own, own, 6);
    h.own_rsn_len = own_rsn_len <= kRsnMax ? own_rsn_len : 0;
    h.ap_rsn_len = ap_rsn_len <= kRsnMax ? ap_rsn_len : 0;
    memcpy(h.own_rsn, own_rsn, h.own_rsn_len);
    memcpy(h.ap_rsn, ap_rsn, h.ap_rsn_len);
}

bool handle(Handshake &h, const uint8_t *frame, size_t len, Action &out) noexcept {
    wipe(&out, sizeof(out));
    if (len < kEth + kAtData || be16(frame + 12) != 0x888e) return out.note = "not an EAPOL-Key frame", false;
    if (!equal(frame + 6, h.ap, 6)) return out.note = "not from the access point", false;
    const uint8_t *e = frame + kEth;
    const size_t body = be16(e + 2);
    if (e[1] != 3 || body < kBody || body > len - kEth - kHeader || kHeader + body > kFrameMax - kEth ||
        e[kAtDesc] != 2)
        return out.note = "not an RSN key message", false;
    const size_t eapol = kHeader + body, data = be16(e + kAtDataLen);
    if (data > eapol - kAtData) return out.note = "key data longer than the frame", false;
    const uint16_t info = be16(e + kAtInfo);
    const uint64_t replay = be64(e + kAtReplay);
    if ((info & kVersionMask) != kVersion2 || (info & (kError | kRequest)) || !(info & kAck))
        return out.note = "unexpected key information", false;
    if (h.have_replay && replay <= h.replay) return out.note = "replayed", false;

    uint8_t plain[kFrameMax];
    size_t n = 0;
    KeyData k{};
    bool ok = false;
    if ((info & kPairwise) && !(info & kMic)) { /* message 1: not authenticated, so nothing is committed */
        if (!h.have_next || !equal(h.anonce, e + kAtNonce, kNonceLen)) {
            memcpy(h.anonce, e + kAtNonce, kNonceLen);
            arc4random_buf(h.snonce, kNonceLen);
            derive_ptk(h, h.anonce, h.snonce, h.next_ptk);
            h.have_next = true;
        }
        reply(h, e, kVersion2 | kPairwise | kMic, h.snonce, h.own_rsn, h.own_rsn_len, h.next_ptk, out);
        ok = true;
    } else if ((info & kPairwise) && (info & kMic)) { /* message 3 */
        const uint16_t need = kInstall | kSecure | kEncrypted;
        if ((info & need) != need) return out.note = "message 3 without its flags", false;
        if (!h.have_next || !equal(h.anonce, e + kAtNonce, kNonceLen)) return out.note = "message 3 out of turn", false;
        if (!open_message(h.next_ptk, e, eapol, plain, sizeof(plain), n, out)) return false;
        if (!key_data(plain, n, k) || !k.gtk || !k.gtk_index) {
            out.note = "message 3 without a group key";
        } else if (!k.rsn || k.rsn_len != h.ap_rsn_len || !equal(k.rsn, h.ap_rsn, k.rsn_len)) {
            out.note = "RSN element differs from the beacon's (downgrade?)";
        } else {
            h.replay = replay, h.have_replay = true;
            reply(h, e, kVersion2 | kPairwise | kMic | kSecure, nullptr, nullptr, 0, h.next_ptk, out);
            if (!h.have_ptk || !equal(h.ptk, h.next_ptk, sizeof(h.ptk))) { /* a key is installed once */
                memcpy(h.ptk, h.next_ptk, sizeof(h.ptk));
                h.have_ptk = true;
                out.install_ptk = true;
                memcpy(out.tk, h.ptk + 32, kKeyLen);
            }
            take_gtk(h, k, e, out);
            out.complete = true;
            ok = true;
        }
    } else if (!(info & kPairwise)) { /* group message 1 */
        const uint16_t need = kMic | kSecure | kEncrypted;
        if ((info & need) != need || !h.have_ptk) return out.note = "group message before the pairwise key", false;
        if (!open_message(h.ptk, e, eapol, plain, sizeof(plain), n, out)) return false;
        if (!key_data(plain, n, k) || !k.gtk || !k.gtk_index) {
            out.note = "group message without a key";
        } else {
            h.replay = replay, h.have_replay = true;
            reply(h, e, kVersion2 | kMic | kSecure, nullptr, nullptr, 0, h.ptk, out);
            take_gtk(h, k, e, out);
            ok = true;
        }
    }
    wipe(plain, sizeof(plain));
    return ok;
}

} // namespace malum::wpa
