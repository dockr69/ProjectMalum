/* The helper's handshake (malum_wpa.cpp) against an authenticator written here from the standard, and a fuzzer. */
#include <CommonCrypto/CommonCryptor.h>
#include <CommonCrypto/CommonHMAC.h>
#include <CommonCrypto/CommonSymmetricKeywrap.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

#include "../malum-kext/tools/malum_wifi_conf.hpp"
#include "../malum-kext/tools/malum_wpa.hpp"

using namespace malum;
using Bytes = std::vector<uint8_t>;

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #x);                                             \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

namespace {

const uint8_t kAp[6] = {2, 1, 1, 1, 1, 1}, kOwn[6] = {2, 2, 2, 2, 2, 2};
const Bytes kRsn = {48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 2, 0, 0};

struct Ap {
    uint8_t pmk[32], anonce[32], ptk[48];
    uint64_t replay = 0;
    uint8_t gtk[16] = {9, 8, 7};
    uint8_t gtk_index = 1;
    Bytes rsn = kRsn;

    Ap() {
        CHECK(wpa::derive_pmk("correct horse", 13, reinterpret_cast<const uint8_t *>("net"), 3, pmk));
        for (int i = 0; i < 32; ++i) anonce[i] = static_cast<uint8_t>(100 + i);
    }
    void derive(const uint8_t *snonce) { /* 802.11 12.7.1.3 with the parts sorted */
        Bytes in;
        const char *label = "Pairwise key expansion";
        in.insert(in.end(), label, label + 23);
        in.insert(in.end(), kAp, kAp + 6), in.insert(in.end(), kOwn, kOwn + 6);
        const bool a = memcmp(anonce, snonce, 32) < 0;
        in.insert(in.end(), a ? anonce : snonce, (a ? anonce : snonce) + 32);
        in.insert(in.end(), a ? snonce : anonce, (a ? snonce : anonce) + 32);
        in.push_back(0);
        for (uint8_t i = 0; i < 3; ++i) {
            uint8_t d[20];
            in.back() = i;
            CCHmac(kCCHmacAlgSHA1, pmk, 32, in.data(), in.size(), d);
            memcpy(ptk + 20 * i, d, i == 2 ? 8 : 20);
        }
    }
    Bytes message(uint16_t info, const Bytes &key_data, bool mic, bool nonce = true) {
        Bytes f(kOwn, kOwn + 6);
        f.insert(f.end(), kAp, kAp + 6);
        f.insert(f.end(), {0x88, 0x8e});
        Bytes e(99, 0);
        e[0] = 2, e[1] = 3, e[4] = 2;
        const size_t body = 95 + key_data.size();
        e[2] = static_cast<uint8_t>(body >> 8), e[3] = static_cast<uint8_t>(body);
        e[5] = static_cast<uint8_t>(info >> 8), e[6] = static_cast<uint8_t>(info);
        e[8] = 16;
        ++replay;
        for (int i = 0; i < 8; ++i) e[9 + i] = static_cast<uint8_t>(replay >> (56 - 8 * i));
        if (nonce) memcpy(&e[17], anonce, 32);
        e[65] = 33; /* group packet number */
        e[97] = static_cast<uint8_t>(key_data.size() >> 8), e[98] = static_cast<uint8_t>(key_data.size());
        e.insert(e.end(), key_data.begin(), key_data.end());
        if (mic) {
            uint8_t d[20];
            CCHmac(kCCHmacAlgSHA1, ptk, 16, e.data(), e.size(), d);
            memcpy(&e[81], d, 16);
        }
        f.insert(f.end(), e.begin(), e.end());
        return f;
    }
    Bytes wrapped(bool with_rsn) {
        Bytes p = with_rsn ? rsn : Bytes();
        p.insert(p.end(), {0xdd, 22, 0, 15, 172, 1, gtk_index, 0});
        p.insert(p.end(), gtk, gtk + 16);
        if (p.size() % 8) {
            p.push_back(0xdd);
            while (p.size() % 8) p.push_back(0);
        }
        Bytes c(p.size() + 8);
        size_t n = c.size();
        CHECK(CCSymmetricKeyWrap(kCCWRAPAES, CCrfc3394_iv, CCrfc3394_ivLen, ptk + 16, 16, p.data(), p.size(), c.data(),
                                 &n) == kCCSuccess);
        return c;
    }
    bool mic_ok(const uint8_t *f, uint32_t len) {
        Bytes e(f + 14, f + len);
        uint8_t got[16], d[20];
        memcpy(got, &e[81], 16);
        memset(&e[81], 0, 16);
        CCHmac(kCCHmacAlgSHA1, ptk, 16, e.data(), e.size(), d);
        return !memcmp(got, d, 16);
    }
    Bytes m1() { return message(0x008a, {}, false); }
    Bytes m3() { return message(0x13ca, wrapped(true), true); }
    Bytes g1() { return message(0x1382, wrapped(false), true, false); }
};

void begin(wpa::Handshake &h, const Ap &ap, const char *pass = "correct horse") {
    uint8_t pmk[32];
    CHECK(wpa::derive_pmk(pass, strlen(pass), reinterpret_cast<const uint8_t *>("net"), 3, pmk));
    wpa::start(h, pmk, kAp, kOwn, kRsn.data(), kRsn.size(), ap.rsn.data(), ap.rsn.size());
}
bool feed(wpa::Handshake &h, const Bytes &f, wpa::Action &a) {
    return wpa::handle(h, f.data(), f.size(), a);
}

void vectors() { /* IEEE 802.11 annex J: PSK from passphrase */
    uint8_t pmk[32];
    CHECK(wpa::derive_pmk("password", 8, reinterpret_cast<const uint8_t *>("IEEE"), 4, pmk));
    const uint8_t want[8] = {0xf4, 0x2c, 0x6f, 0xc5, 0x2d, 0xf0, 0xeb, 0xef};
    CHECK(!memcmp(pmk, want, 8) && pmk[31] == 0x2e);
    CHECK(!wpa::derive_pmk("short", 5, reinterpret_cast<const uint8_t *>("IEEE"), 4, pmk));
    CHECK(!wpa::derive_pmk("password", 8, reinterpret_cast<const uint8_t *>("IEEE"), 33, pmk));
}

void handshake() {
    Ap ap;
    static wpa::Handshake h;
    begin(h, ap);
    wpa::Action a;
    CHECK(feed(h, ap.m1(), a) && a.reply_len == 14 + 99 + 22 && !a.install_ptk);
    ap.derive(a.reply + 14 + 17);
    CHECK(ap.mic_ok(a.reply, a.reply_len) && !memcmp(a.reply + 14 + 99, kRsn.data(), 22));
    const Bytes m3 = ap.m3();
    CHECK(feed(h, m3, a) && a.install_ptk && a.install_gtk && a.complete && a.reply_len == 14 + 99);
    CHECK(ap.mic_ok(a.reply, a.reply_len) && !memcmp(a.tk, ap.ptk + 32, 16) && !memcmp(a.gtk, ap.gtk, 16));
    CHECK(a.gtk_index == 1 && a.rsc[0] == 33);
    CHECK(!feed(h, m3, a) && !a.reply_len); /* the same message again */
    CHECK(feed(h, ap.m3(), a) && a.reply_len && !a.install_ptk && !a.install_gtk); /* resent: answered, not re-keyed */
    ap.gtk_index = 2, ap.gtk[0] = 1;
    CHECK(feed(h, ap.g1(), a) && a.install_gtk && a.gtk_index == 2 && !a.install_ptk && ap.mic_ok(a.reply, a.reply_len));
    CHECK(feed(h, ap.g1(), a) && !a.install_gtk);
    ap.anonce[0] ^= 1; /* a new pairwise key */
    CHECK(feed(h, ap.m1(), a));
    uint8_t old[48];
    memcpy(old, ap.ptk, 48);
    ap.derive(a.reply + 14 + 17);
    CHECK(memcmp(old, ap.ptk, 48) && feed(h, ap.m3(), a) && a.install_ptk && !a.install_gtk);
}

void refusals() {
    Ap ap;
    static wpa::Handshake h;
    wpa::Action a;
    begin(h, ap, "wrong password");
    CHECK(feed(h, ap.m1(), a));
    ap.derive(a.reply + 14 + 17);
    CHECK(!ap.mic_ok(a.reply, a.reply_len));
    CHECK(!feed(h, ap.m3(), a) && !a.install_ptk && !a.reply_len);
    CHECK(!feed(h, ap.g1(), a));
    begin(h, ap);
    CHECK(!feed(h, ap.m3(), a)); /* message 3 before 1 */
    CHECK(feed(h, ap.m1(), a));
    ap.derive(a.reply + 14 + 17);
    Ap other = ap;
    other.rsn[20] = 8; /* the AP says something else than its beacon did */
    CHECK(!feed(h, other.m3(), a) && !a.install_ptk);
    Bytes m = ap.m3();
    m[14 + 81] ^= 1;
    CHECK(!feed(h, m, a));
    m = ap.m3();
    m[6] ^= 4;
    CHECK(!feed(h, m, a)); /* another sender */
    m = ap.m3();
    CHECK(!wpa::handle(h, m.data(), m.size() - 1, a));
    CHECK(feed(h, ap.m3(), a) && a.install_ptk);
}

void fuzz() {
    Ap ap;
    static wpa::Handshake h;
    wpa::Action a;
    begin(h, ap);
    CHECK(feed(h, ap.m1(), a));
    ap.derive(a.reply + 14 + 17);
    const Bytes seeds[] = {ap.m1(), ap.m3(), ap.g1()};
    uint32_t x = 1;
    const auto next = [&x](uint32_t n) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        return x % n;
    };
    for (int i = 0; i < 100000; ++i) {
        Bytes v = seeds[next(3)];
        for (uint32_t k = next(6) + 1; k; --k) v[next(static_cast<uint32_t>(v.size()))] = static_cast<uint8_t>(next(256));
        if (next(3) == 0) v.resize(next(static_cast<uint32_t>(v.size()) + 1));
        if (next(4) == 0 && v.size() > 113) { /* past the MIC check: recompute it, so the key data is reached */
            const size_t n = v.size() - 14;
            v[16] = static_cast<uint8_t>((n - 4) >> 8), v[17] = static_cast<uint8_t>(n - 4);
            memset(&v[14 + 81], 0, 16);
            uint8_t d[20];
            CCHmac(kCCHmacAlgSHA1, ap.ptk, 16, &v[14], n, d);
            memcpy(&v[14 + 81], d, 16);
            if (next(2)) h.have_replay = false;
        }
        uint8_t *p = static_cast<uint8_t *>(malloc(v.size() ? v.size() : 1));
        if (!v.empty()) memcpy(p, v.data(), v.size());
        (void)wpa::handle(h, p, v.size(), a);
        CHECK(a.reply_len <= sizeof(a.reply));
        free(p);
    }
}

void config() {
    namespace conf = wifi_conf;
    static conf::Config c, d;
    const auto parse = [](const std::string &t, conf::Config &out) { return conf::parse(t.data(), t.size(), out); };
    CHECK(!parse("# home\nssid=IEEE\r\npassword=password\n", c) && c.ssid_len == 4 && c.pmk[0] == 0xf4);
    CHECK(!parse("ssid=IEEE\npsk=f42c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e", d));
    CHECK(!memcmp(c.pmk, d.pmk, 32));
    for (const char *bad : {"password=password", "ssid=x", "ssid=x\npassword=short", "ssid=x\npsk=12",
                            "ssid=x\npsk=zz2c6fc52df0ebef9ebb4b90b38a5f902e83fe1b135a70e23aed762e9710a12e",
                            "ssid=x\npassword=password\npsk=00", "ssid=x\nkey=secretsecret"}) {
        const char *why = parse(bad, c);
        CHECK(why && !strstr(why, "secret"));
    }
    CHECK(parse("ssid=" + std::string(33, 'a') + "\npassword=password", c));
    char path[] = "/tmp/malum-wifi-test.XXXXXX";
    const int fd = mkstemp(path);
    const char *text = "ssid=IEEE\npassword=password\n";
    CHECK(fd >= 0 && write(fd, text, strlen(text)) == static_cast<ssize_t>(strlen(text)));
    close(fd);
    CHECK(!conf::load(path, getuid(), c) && c.pmk[0] == 0xf4);
    CHECK(conf::load(path, getuid() + 1, c) && !c.ssid_len && !c.pmk[0]); /* somebody else's file */
    CHECK(chmod(path, 0640) == 0 && conf::load(path, getuid(), c));
    CHECK(chmod(path, 0600) == 0);
    const std::string link = std::string(path) + ".link";
    CHECK(symlink(path, link.c_str()) == 0 && conf::load(link.c_str(), getuid(), c));
    unlink(link.c_str());
    unlink(path);
    CHECK(conf::load(path, getuid(), c));
}

} // namespace

int main(int argc, char **argv) {
    const std::string s = argc > 1 ? argv[1] : "";
    if (s == "vectors") vectors();
    else if (s == "handshake") handshake();
    else if (s == "refusals") refusals();
    else if (s == "fuzz") fuzz();
    else if (s == "config") config();
    else return 2;
    puts("OK");
    return 0;
}
