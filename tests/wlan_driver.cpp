/* Scenarios and a fuzzer for the parsers of what comes from the air (wlan_frames.cpp, mt7925_rx.cpp). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../malum-kext/mt7925_rx.hpp"
#include "../malum-kext/wlan_frames.hpp"
#include "wlan_frames_build.hpp"

using namespace malum;

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #x);                                             \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

namespace {

wlan::Bss parse(const Bytes &f) {
    wlan::Bss b{};
    CHECK(wlan::parse_beacon(f.data(), static_cast<uint32_t>(f.size()), b));
    return b;
}
wlan::Security security(const Bytes &extra, bool privacy = true) {
    return parse(beacon(1, "x", 6, privacy, extra)).security;
}

void beacons() {
    using wlan::Security;
    const wlan::Bss b = parse(beacon(7, "home", 36, true, element(48, rsn_body({2}, wlan::kMfpCapable))));
    CHECK(b.bssid[5] == 7 && b.ssid_len == 4 && !memcmp(b.ssid, "home", 4) && b.channel == 36 && b.interval == 100);
    CHECK(b.security == Security::kWpa2Psk && b.rsn.group == 4 && b.rsn.pairwise == 1u << 4 &&
          b.rsn.akm == wlan::kAkmPsk && b.rsn.capabilities == wlan::kMfpCapable);
    CHECK(security({}, false) == Security::kOpen && security({}) == Security::kWep);
    CHECK(security(element(48, rsn_body({8}))) == Security::kWpa3Sae);
    CHECK(security(element(48, rsn_body({2, 8}))) == Security::kWpa2Wpa3);
    CHECK(security(element(48, rsn_body({1}))) == Security::k8021x);
    CHECK(security(element(48, rsn_body({18}))) == Security::kOwe);
    CHECK(security(element(48, rsn_body({99}))) == Security::kOther);
    CHECK(security(element(221, {0x00, 0x50, 0xf2, 1, 1, 0})) == Security::kWpa);
    CHECK(security(element(48, {1, 0})) == Security::k8021x); /* a version alone: the standard's defaults */
    CHECK(security(element(48, {1})) == Security::kOther);
    /* the channel: HT operation beats nothing, DS beats it; 6 GHz's HE operation */
    CHECK(parse(beacon(1, "x", 0, false, element(61, Bytes(22, 44)))).channel == 44);
    CHECK(parse(beacon(1, "x", 6, false, element(61, Bytes(22, 44)))).channel == 6);
    CHECK(parse(beacon(1, "x", 0, false, element(255, {36, 0, 0, 0x02, 0, 0, 0, 37, 0, 0, 0, 0}))).channel == 37);
    CHECK(parse(beacon(1, std::string(32, 'a'), 1, false)).ssid_len == 32);
    CHECK(parse(beacon(1, std::string(33, 'a'), 1, false)).ssid_len == 0); /* too long: no name */
    wlan::Bss none{};
    Bytes f = beacon(1, "x", 1, false);
    CHECK(!wlan::parse_beacon(f.data(), 35, none));
    f[0] = 0x08;
    CHECK(!wlan::parse_beacon(f.data(), static_cast<uint32_t>(f.size()), none));
    f[0] = 0x50;
    CHECK(wlan::parse_beacon(f.data(), static_cast<uint32_t>(f.size()), none));
    wlan::Rsn r{};
    Bytes body = rsn_body({2});
    body[6] = 200; /* a count beyond the element */
    CHECK(!wlan::parse_rsn(body.data(), static_cast<uint32_t>(body.size()), r));
}

void table() {
    static wlan::ScanTable t{};
    wlan::Bss b = parse(beacon(1, "a", 1, false));
    b.band = 1, b.signal = -70;
    wlan::scan_add(t, b);
    b.signal = -40, b.channel = 6;
    wlan::scan_add(t, b);
    b.signal = -90, b.channel = 11;
    wlan::scan_add(t, b);
    CHECK(t.count == 1 && t.entry[0].signal == -40 && t.entry[0].channel == 6);
    for (uint32_t i = 0; i < wlan::kScanEntries + 3; ++i) {
        b.bssid[4] = static_cast<uint8_t>(i), b.bssid[3] = 0x55;
        wlan::scan_add(t, b);
    }
    CHECK(t.count == wlan::kScanEntries && t.dropped == 4);
}

void descriptor() {
    const Bytes frame = beacon(1, "x", 1, false);
    mt7925::RxFrame r{};
    for (uint32_t groups : {0u, 1u << 2, 0x1fu, 0x7u, 0xbu}) {
        const Bytes v = rx_buffer(frame, 6, -50, groups, 2, 3, 0, false, 0x010203040506ull, 1);
        CHECK(mt7925::parse_rx(v.data(), static_cast<uint32_t>(v.size()), r));
        CHECK(r.len == frame.size() && !memcmp(r.data, frame.data(), r.len) && r.wlan_idx == 3);
        CHECK(r.band == 1 && r.channel == 6 && r.has_signal == ((groups & 4) != 0));
        CHECK(!r.has_signal || r.signal == -50);
        CHECK(r.has_pn == ((groups & 1) != 0) && (!r.has_pn || (r.pn[0] == 1 && r.pn[5] == 6)));
    }
    Bytes v = rx_buffer(frame, 149, -50);
    CHECK(mt7925::parse_rx(v.data(), static_cast<uint32_t>(v.size()), r) && r.band == 2 && r.channel == 149);
    v = rx_buffer(frame, 181 + 9, -50);
    CHECK(mt7925::parse_rx(v.data(), static_cast<uint32_t>(v.size()), r) && r.band == 3 && r.channel == 37);
    v = rx_buffer(frame, 1, -50, 4, 7); /* an event is not a frame */
    CHECK(!mt7925::parse_rx(v.data(), static_cast<uint32_t>(v.size()), r));
    v = rx_buffer(frame, 1, -50);
    CHECK(!mt7925::parse_rx(v.data(), 31, r));
    CHECK(!mt7925::parse_rx(v.data(), static_cast<uint32_t>(v.size()) - 1, r)); /* shorter than its own length */
}

/* Mutated and random input; ASan sees any read past the end of the exactly sized copy. */
void fuzz() {
    uint64_t x = 0x9e3779b97f4a7c15ull;
    const auto next = [&x](uint32_t n) {
        x ^= x << 13, x ^= x >> 7, x ^= x << 17;
        return static_cast<uint32_t>(x % n);
    };
    const Bytes seeds[] = {beacon(1, "name", 6, true, element(48, rsn_body({2, 8}))),
                           rx_buffer(beacon(2, "n", 1, false), 6, -40, 0x1f, 2, 1, 4, false, 7, 3),
                           element(48, rsn_body({2}))};
    for (int i = 0; i < 300000; ++i) {
        Bytes v = seeds[next(3)];
        for (uint32_t k = next(8); k; --k) v[next(static_cast<uint32_t>(v.size()))] = static_cast<uint8_t>(next(256));
        if (next(3) == 0) v.resize(next(static_cast<uint32_t>(v.size()) + 1));
        if (next(20) == 0) {
            v.resize(next(300));
            for (auto &c : v) c = static_cast<uint8_t>(next(256));
        }
        uint8_t *p = static_cast<uint8_t *>(malloc(v.size() ? v.size() : 1));
        if (!v.empty()) memcpy(p, v.data(), v.size());
        const uint32_t n = static_cast<uint32_t>(v.size());
        wlan::Bss b{};
        wlan::Rsn r{};
        mt7925::RxFrame rx{};
        (void)wlan::parse_beacon(p, n, b);
        (void)wlan::parse_rsn(p, n, r);
        if (mt7925::parse_rx(p, n, rx)) {
            CHECK(rx.data >= p && rx.data + rx.len <= p + n);
            (void)wlan::parse_beacon(rx.data, rx.len, b);
        }
        free(p);
    }
}

} // namespace

int main(int argc, char **argv) {
    const std::string s = argc > 1 ? argv[1] : "";
    if (s == "beacons") beacons();
    else if (s == "table") table();
    else if (s == "descriptor") descriptor();
    else if (s == "fuzz") fuzz();
    else return 2;
    puts("OK");
    return 0;
}
