/* Scenarios for the radio setup and the scan (mt7925_radio.cpp) on the fake card (mt7925_fake.hpp). */
#include "mt7925_fake.hpp"

#include "../malum-kext/mt7925_radio.hpp"
#include "wlan_frames_build.hpp"

namespace {

using malum::wlan::ScanTable;

struct Card {
    Fake f;
    std::vector<std::pair<uint16_t, Bytes>> uni; /* cid, payload */
    uint8_t encap = 1;
    uint16_t refuse = 0;
    bool no_scan_done = false;
    Bytes by_mcu; /* a frame the firmware hands over between its events */
    Bytes air[4][4]; /* per band: what a scan of it receives */

    Card() {
        f.on_uni = [this](const std::vector<uint8_t> &m) { command(m); };
    }
    void command(const Bytes &m) {
        const uint16_t cid = static_cast<uint16_t>(m[34] | m[35] << 8);
        const uint8_t seq = m[39], option = m[43];
        const Bytes p(m.begin() + kUniHeader, m.end());
        CHECK(p.size() >= 4 && option == (cid == kUniEfuse && p[4] == 1 ? 0x3 : 0x7));
        uni.push_back({cid, p});
        Bytes answer = {static_cast<uint8_t>(cid), 0, 0, 0, static_cast<uint8_t>(refuse == cid), 0, 0, 0};
        if (option == 0x3) { /* efuse read: 16 bytes at 48 of the answer's payload */
            answer.assign(64, 0);
            answer[48 + (0xa71 % 16)] = encap;
        }
        f.event(seq, answer);
        if (cid != kUniScan) return;
        const uint8_t band = scan_band(p);
        for (const Bytes &b : air[band])
            if (!b.empty()) CHECK(f.receive(kRxqData, b));
        if (!by_mcu.empty()) CHECK(f.receive(kRxqMcu, by_mcu));
        if (!no_scan_done) {
            Bytes done(kEventHeader + 4, 0);
            done[kEventEid] = kEventScanDone;
            CHECK(f.receive(kRxqMcu, done));
        }
    }
    static const uint8_t *tlv(const Bytes &p, uint16_t tag, uint32_t &len) {
        for (size_t at = 4; at + 4 <= p.size();) {
            const uint32_t t = p[at] | p[at + 1] << 8, n = p[at + 2] | p[at + 3] << 8;
            CHECK(n >= 4 && at + n <= p.size());
            if (t == tag) {
                len = n - 4;
                return p.data() + at + 4;
            }
            at += n;
        }
        return nullptr;
    }
    static uint8_t scan_band(const Bytes &p) {
        uint32_t n = 0;
        const uint8_t *c = tlv(p, 12, n);
        CHECK(c && n >= 6);
        return c[4];
    }
};

Bytes clc_record(uint8_t idx, uint8_t encap, const char *alpha2, uint32_t seg_len) {
    /* one segment, two rules (one for another country), the segment's data */
    Bytes body = {1, 0, 0, 0};
    const uint32_t offset = 16 + 2 * 8;
    word(body, offset), word(body, seg_len);
    body.insert(body.end(), 4, 0);
    body.insert(body.end(), {'D', 'E', 'x', 'y', 1, 0, 0, 0});
    body.insert(body.end(), {static_cast<uint8_t>(alpha2[0]), static_cast<uint8_t>(alpha2[1]), '2', 'D', 1, 9, 0, 0});
    for (uint32_t i = 0; i < seg_len; ++i) body.push_back(static_cast<uint8_t>(0xa0 + idx));
    Bytes v;
    word(v, static_cast<uint32_t>(16 + body.size()));
    v.insert(v.end(), {idx, 2, 1, encap, 1, 0, 0, 0, 0, 0, 0, 0});
    v.insert(v.end(), body.begin(), body.end());
    return v;
}
Bytes ram_with_clc(const Bytes &clc) { /* one downloaded region, then the CLC region */
    Bytes v(100, 0);
    v.insert(v.end(), clc.begin(), clc.end());
    const size_t table = v.size();
    v.resize(table + 2 * 40 + 36, 0);
    le(v, table + 20, 100), le(v, table + 40 + 20, static_cast<uint32_t>(clc.size()));
    v[table + 40 + 24] = 0x40, v[table + 40 + 25] = kRegionClc;
    v[v.size() - 36 + 2] = 2;
    return v;
}

void up(Dev &d) {
    CHECK(wfsys_reset(d.io) == Err::kOk && dma_start(d) == Err::kOk);
}

} // namespace

int main(int argc, char **argv) {
    const std::string s = argc > 1 ? argv[1] : "";
    static Card c;
    Dev d = make(c.f);
    const uint8_t mac[6] = {0x00, 0x0c, 0x43, 1, 2, 3};

    if (s == "setup") {
        up(d);
        CHECK(radio_setup(d) == Err::kOk);
        CHECK(c.uni.size() == 1 && c.uni[0].first == kUniEfuse && c.uni[0].second[4] == 2 /* buffer mode */);
        CHECK(add_interface(d, mac) == Err::kOk);
        CHECK(c.uni.size() == 3 && c.uni[1].first == kUniDevInfo && c.uni[2].first == kUniBssInfo);
        const Bytes &dev = c.uni[1].second, &bss = c.uni[2].second;
        CHECK(dev.size() == 16 && dev[8] == 1 && !memcmp(&dev[10], mac, 6));
        CHECK(bss.size() == 36 && bss[8] == 1 && bss[12] == 1 && bss[14] == 1 /* INFRA_STA 0x10001 */);
        CHECK(rx_filter(d) == Err::kOk && c.uni.size() == 4 && c.uni[3].first == kUniBandConfig);
        const Bytes &filter = c.uni[3].second;
        CHECK(filter.size() == 72 && filter[4] == 0x0c && filter[6] == 68 && filter[8] == 0 /* the flags count */);
        CHECK(filter[12] == 0 && filter[15] == 0x80 /* on; nothing for other stations */ && filter[20] == 0);
        c.refuse = kUniBssInfo;
        CHECK(add_interface(d, mac) == Err::kMcuRefused);
    } else if (s == "clc") {
        up(d);
        Bytes clc = clc_record(0, 1, "00", 300);
        const Bytes other = clc_record(1, 2, "00", 50), third = clc_record(2, 1, "00", 50),
                    abroad = clc_record(1, 1, "US", 50);
        clc.insert(clc.end(), other.begin(), other.end()); /* another hardware type */
        clc.insert(clc.end(), abroad.begin(), abroad.end()); /* no world rule */
        clc.insert(clc.end(), third.begin(), third.end()); /* idx 2 is not a power table */
        const Bytes ram = ram_with_clc(clc);
        uint32_t sent = 0;
        CHECK(load_clc(d, ram.data(), ram.size(), sent) == Err::kOk && sent == 1);
        CHECK(c.uni.size() == 2 && c.uni[0].first == kUniEfuse && c.uni[1].first == kUniPowerLimit);
        const Bytes &p = c.uni[1].second;
        CHECK(p.size() == 84 + 300 && p[4] == 3 && p[8] == 2 /* ver */ && p[10] == (300 & 0xff) && p[12] == 0 &&
              p[16] == '0' && p[18] == '2' && p[84] == 0xa0 && p.back() == 0xa0);
        /* broken tables: a length past the region, a segment outside its record, a rule's segment number */
        for (int broken = 0; broken < 3; ++broken) {
            Bytes b = clc_record(0, 1, "00", 40);
            if (broken == 0) b[1] = 0x10;
            if (broken == 1) b[16 + 8] = 0xff;
            if (broken == 2) b[16 + 16 + 8 + 4] = 9;
            const Bytes r = ram_with_clc(b);
            CHECK(load_clc(d, r.data(), r.size(), sent) == Err::kBadClc && sent == 0);
        }
    } else if (s == "domain") {
        up(d);
        CHECK(set_domain(d, 1u << 1 | 1u << 2 | 1u << 3) == Err::kOk);
        const Bytes &p = c.uni.at(0).second;
        CHECK(c.uni[0].first == kUniSetDomain && p[0] == '0' && p[1] == '0');
        uint32_t len = 0;
        const uint8_t *t = Card::tlv(Bytes(p.begin() + 4, p.end()), 2, len) ? p.data() + 12 : nullptr;
        CHECK(t && t[0] == 13 && t[1] == 25 && t[2] == 59 && p.size() == 16 + 97 * 8);
        Channel ch[kMaxBandChannels];
        CHECK(band_channels(1, ch) == 13 && ch[0].flags == 0 && ch[11].flags == kNoTransmit);
        CHECK(band_channels(2, ch) == 25 && ch[0].flags == kNoTransmit && ch[4].flags == (kNoTransmit | kRadar));
        CHECK(band_channels(3, ch) == 59 && ch[0].number == 1 && ch[58].number == 233 && band_channels(4, ch) == 0);
    } else if (s == "scan") {
        up(d);
        const Bytes a = beacon(1, "secret-name", 6, true, element(48, rsn_body({2})));
        const Bytes b = beacon(2, "other-name", 0, false);
        c.air[1][0] = rx_buffer(a, 6, -45);
        c.air[1][1] = rx_buffer(a, 1, -80); /* the same network again, weaker */
        c.air[1][2] = rx_buffer(b, 11, -71);
        c.air[1][3] = rx_buffer(Bytes(40, 0x08), 11, -71); /* not a beacon */
        c.air[2][0] = rx_buffer(beacon(3, "five", 36, true, element(48, rsn_body({8}))), 36, -60);
        static ScanTable t{};
        ScanStats st{};
        CHECK(scan(d, 1, t, st) == Err::kOk);
        CHECK(st.frames == 4 && st.beacons == 3 && st.other == 1);
        CHECK(t.count == 2 && t.entry[0].signal == -45 && t.entry[0].channel == 6 && t.entry[0].band == 1);
        CHECK(t.entry[1].channel == 11 && t.entry[1].security == malum::wlan::Security::kOpen);
        CHECK(scan(d, 2, t, st) == Err::kOk && t.count == 3 && t.entry[2].band == 2 && t.entry[2].channel == 36);
        const Bytes &p = c.uni.at(0).second;
        uint32_t len = 0;
        const uint8_t *req = Card::tlv(p, 1, len);
        CHECK(req && len == 16 && req[0] == 0 /* passive */ && req[1] == 0 /* no probe requests */);
        const uint8_t *ssid = Card::tlv(p, 10, len);
        CHECK(ssid && len == 364 && ssid[1] == 0);
        const uint8_t *chan = Card::tlv(p, 12, len);
        CHECK(chan && len == 132 && chan[0] == 4 && chan[1] == 13 && chan[4] == 1 && chan[5] == 1);
        CHECK(st.unreadable == 0);
        CHECK((req[4] | req[5] << 8) == 120 && (req[6] | req[7] << 8) == 120 && (req[8] | req[9] << 8) == 13 * 120);
        c.by_mcu = rx_buffer(beacon(4, "by-mcu", 9, false), 9, -50);
        c.by_mcu[2] = 1, c.by_mcu[3] = 7 << 3; /* event, flag 1 */
        const uint32_t known = t.count;
        CHECK(scan(d, 1, t, st) == Err::kOk && st.by_mcu == 1 && st.unreadable == 0 && t.count == known + 1);
        c.by_mcu.clear();
        c.air[1][3] = Bytes(40, 0); /* no frame of any kind */
        CHECK(scan(d, 1, t, st) == Err::kOk && st.unreadable == 1);
        /* the rings keep going over many scans: descriptors are handed back */
        for (int i = 0; i < 40; ++i) CHECK(scan(d, 1, t, st) == Err::kOk);
        c.no_scan_done = true;
        const uint64_t before = c.f.slept;
        CHECK(scan(d, 1, t, st) == Err::kEventTimeout && c.f.slept - before >= 14000000u);
    } else {
        return 2;
    }
    puts("OK");
    return 0;
}
