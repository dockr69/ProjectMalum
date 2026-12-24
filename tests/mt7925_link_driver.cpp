/* Scenarios for the join, the data path and the loss of the access point (mt7925_link.cpp), against the fake card
 * with a fake access point behind it. */
#include "mt7925_fake.hpp"

#include "../malum-kext/mt7925_control.hpp"
#include "wlan_frames_build.hpp"

namespace {

using malum::wlan::ScanTable;

const uint8_t kOwn[6] = {0x02, 0, 0, 0, 0, 0x55}, kAp[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 1};

Bytes mgmt(uint8_t fc, const Bytes &body, const uint8_t *to = kOwn) {
    Bytes v = {fc, 0, 0, 0};
    v.insert(v.end(), to, to + 6);
    v.insert(v.end(), kAp, kAp + 6);
    v.insert(v.end(), kAp, kAp + 6);
    v.insert(v.end(), {0, 0});
    v.insert(v.end(), body.begin(), body.end());
    return v;
}
/* a translated (Ethernet) frame */
Bytes eth(uint16_t type, const uint8_t *to = kOwn, uint8_t fill = 7) {
    Bytes v(to, to + 6);
    v.insert(v.end(), {2, 9, 9, 9, 9, 9, static_cast<uint8_t>(type >> 8), static_cast<uint8_t>(type)});
    v.insert(v.end(), 50, fill);
    return v;
}

struct World {
    Fake f;
    std::vector<std::pair<uint16_t, Bytes>> uni;
    std::vector<Bytes> sent; /* the frames the access point got, as the host queued them */
    std::vector<Bytes> txwi;
    std::vector<Bytes> eapol, data;
    uint16_t auth_status = 0, assoc_status = 0;
    bool silent = false, no_grant = false, no_tx_done = false;
    Bytes air;

    World() {
        f.on_uni = [this](const Bytes &m) { command(m); };
        f.on_tx = [this](uint32_t q, const Bytes &d) { frame(q, d); };
        air = rx_buffer(beacon(1, "net", 36, true, element(48, rsn_body({2}))), 36, -50);
    }
    void command(const Bytes &m) {
        const uint16_t cid = static_cast<uint16_t>(m[34] | m[35] << 8);
        const Bytes p(m.begin() + kUniHeader, m.end());
        uni.push_back({cid, p});
        f.event(m[39], {static_cast<uint8_t>(cid), 0, 0, 0, 0, 0, 0, 0});
        if (cid == kUniScan) {
            bool five = false;
            for (size_t at = 4; at + 4 <= p.size(); at += p[at + 2] | p[at + 3] << 8)
                if (p[at] == 12) five = p[at + 8] == 2;
            if (five) f.receive(kRxqData, air);
            Bytes done(kEventHeader + 4, 0);
            done[kEventEid] = kEventScanDone;
            f.receive(kRxqMcu, done);
        }
        if (cid == kUniRoc && p[4] == 0 && !no_grant) {
            Bytes e(kEventHeader + 28, 0);
            e[kEventEid] = kEventRoc;
            e[kEventHeader + 9] = kRocToken;
            f.receive(kRxqMcu, e);
        }
    }
    void frame(uint32_t q, const Bytes &d) {
        CHECK(q == kTxqBand0);
        const uint32_t pa = Fake::le32(&d[40]), len = (d[44] | d[45] << 8) & 0xfff;
        CHECK((d[45] & 0x80) && (d[33] & 0x80));
        const uint8_t *p = f.at(pa, len);
        sent.emplace_back(p, p + len);
        txwi.emplace_back(d.begin(), d.begin() + 32);
        CHECK((Fake::le32(&d[0]) & 0xffff) == len + 32);
        if (!no_tx_done) { /* "that one is done" */
            Bytes n;
            word(n, 12 | 1u << 16 | 6u << 27), word(n, 4u << 16);
            word(n, static_cast<uint32_t>(d[32] | (d[33] & 0x7f) << 8) | 0x7fffu << 15);
            CHECK(f.receive(kRxqMcu, n));
        }
        if (silent || len < 24) return;
        const Bytes &s = sent.back();
        if (s[0] == 0xb0) f.receive(kRxqData, rx_buffer(mgmt(0xb0, {0, 0, 2, 0, static_cast<uint8_t>(auth_status), 0}), 36, -50));
        if (s[0] == 0x00)
            f.receive(kRxqData, rx_buffer(mgmt(0x10, {0x11, 0, static_cast<uint8_t>(assoc_status), 0, 3, 0xc0}), 36, -50));
    }
    static void on_eapol(void *ctx, const uint8_t *p, uint32_t n) { static_cast<World *>(ctx)->eapol.emplace_back(p, p + n); }
    static void on_data(void *ctx, const uint8_t *p, uint32_t n) { static_cast<World *>(ctx)->data.emplace_back(p, p + n); }

    /* a translated data frame from the access point, decrypted with key `key_id` and packet number `pn` */
    void from_ap(const Bytes &e, bool encrypted, uint64_t pn = 0, uint32_t key_id = 0, uint32_t groups = 0x5) {
        Bytes v = rx_buffer(e, 36, -50, groups, 2, kWlanPeer, encrypted ? 4 : 0, true, pn);
        v[6] |= static_cast<uint8_t>(key_id << 5);
        CHECK(f.receive(kRxqData, v));
    }
};

ScanTable g_table{};

void bring(World &w, Dev &d, Link &l) {
    CHECK(wfsys_reset(d.io) == Err::kOk && dma_start(d) == Err::kOk);
    l.dev = &d;
    l.host = {&w, World::on_eapol, World::on_data};
    memcpy(l.own, kOwn, 6);
    l.bands = 1u << 1 | 1u << 2 | 1u << 3;
}
void join_net(Link &l) {
    join(l, reinterpret_cast<const uint8_t *>("net"), 3, g_table);
}
const uint8_t kTk[16] = {1, 2, 3}, kGtk[16] = {4, 5, 6}, kRsc[6] = {10, 0, 0, 0, 0, 0};

} // namespace

int main(int argc, char **argv) {
    const std::string s = argc > 1 ? argv[1] : "";
    static World w;
    static Link l{};
    Dev d = make(w.f);
    bring(w, d, l);

    if (s == "join") {
        join_net(l);
        CHECK(l.state == LinkState::kAssociated && l.fail == LinkFail::kNone && l.bss.channel == 36);
        CHECK(w.sent.size() == 2 && w.sent[0][0] == 0xb0 && w.sent[1][0] == 0x00);
        /* management frames: 802.11 header, a fixed basic rate, the management queue */
        CHECK((w.txwi[0][3] >> 1) == 0x10 && (w.txwi[0][7] & 0x80) && w.txwi[0][26] == kRateOfdm6);
        std::vector<uint16_t> ids;
        for (const auto &u : w.uni)
            if (u.first != kUniScan) ids.push_back(u.first);
        CHECK((ids == std::vector<uint16_t>{kUniBssInfo, kUniStaRec, kUniRoc, kUniStaRec, kUniBssInfo, kUniRoc}));
        for (const auto &u : w.uni)
            if (u.first == kUniBssInfo || u.first == kUniStaRec) {
                const Bytes &p = u.second;
                size_t at = u.first == kUniBssInfo ? 4 : 8, n = 0;
                for (; at + 4 <= p.size(); at += p[at + 2] | p[at + 3] << 8, ++n)
                    CHECK((p[at + 2] | p[at + 3] << 8) >= 4);
                CHECK(at == p.size() && p[2] == n);
            }
    } else if (s == "failures") {
        join(l, reinterpret_cast<const uint8_t *>("other"), 5, g_table);
        CHECK(l.state == LinkState::kDown && l.fail == LinkFail::kNotFound && w.sent.empty());
        w.auth_status = 13;
        join_net(l);
        CHECK(l.state == LinkState::kDown && l.fail == LinkFail::kAuthRefused && l.status == 13);
        w.auth_status = 0, w.assoc_status = 17;
        join_net(l);
        CHECK(l.fail == LinkFail::kAssocRefused && l.status == 17);
        w.assoc_status = 0, w.silent = true;
        const size_t before = w.sent.size();
        join_net(l);
        CHECK(l.fail == LinkFail::kNoAuth && w.sent.size() == before + kJoinTries);
        w.silent = false, w.no_grant = true;
        join_net(l);
        CHECK(l.fail == LinkFail::kNoGrant && l.state == LinkState::kDown);
    } else if (s == "keys_and_data") {
        join_net(l);
        const Bytes eapol = eth(0x888e), ip = eth(0x0800);
        CHECK(send(l, ip.data(), ip.size()) == Err::kNotReady);
        CHECK(send(l, eapol.data(), eapol.size()) == Err::kOk && !(w.txwi.back()[12] & 2));
        w.from_ap(eapol, false), w.from_ap(ip, false);
        poll(l, 1);
        CHECK(w.eapol.size() == 1 && w.data.empty() && l.unprotected == 1);
        CHECK(!authorize(l));
        CHECK(install_key(l, true, 0, kTk, nullptr) == Err::kOk && !authorize(l));
        CHECK(install_key(l, false, 2, kGtk, kRsc) == Err::kOk && authorize(l) && l.state == LinkState::kUp);
        CHECK(send(l, ip.data(), ip.size()) == Err::kOk && (w.txwi.back()[12] & 2) && w.sent.back() == ip);
        w.from_ap(ip, true, 5), w.from_ap(ip, true, 5), w.from_ap(ip, true, 4), w.from_ap(ip, true, 6);
        poll(l, 1);
        CHECK(w.data.size() == 2 && l.replayed == 2);
        const uint8_t all[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
        const Bytes cast = eth(0x0806, all);
        w.from_ap(cast, true, 10, 2), w.from_ap(cast, true, 11, 2), w.from_ap(cast, true, 12, 1);
        poll(l, 1);
        CHECK(w.data.size() == 3 && l.replayed == 3 && l.bad == 1);
        /* the same key again must not start the numbers over */
        const size_t cmds = w.uni.size();
        CHECK(install_key(l, true, 0, kTk, nullptr) == Err::kOk && w.uni.size() == cmds);
        w.from_ap(ip, true, 6), w.from_ap(ip, true, 7, 0, 0x4); /* replayed, then without a number */
        poll(l, 1);
        CHECK(w.data.size() == 3 && l.no_pn == 1);
        CHECK(install_key(l, false, 0, kGtk, kRsc) != Err::kOk && install_key(l, true, 1, kTk, nullptr) != Err::kOk);
        leave(l);
        CHECK(l.state == LinkState::kDown && w.sent.back()[0] == 0xc0 && !l.pairwise_in && !l.pairwise_key[0]);
    } else if (s == "buffers") {
        join_net(l);
        CHECK(install_key(l, true, 0, kTk, nullptr) == Err::kOk && install_key(l, false, 1, kGtk, kRsc) == Err::kOk);
        CHECK(authorize(l));
        const Bytes ip = eth(0x0800);
        for (int i = 0; i < 200; ++i) { /* buffers come back with the card's notices */
            CHECK(send(l, ip.data(), ip.size()) == Err::kOk);
            poll(l, 1);
        }
        w.no_tx_done = true;
        for (uint32_t i = 0; i < kTxFrames; ++i) CHECK(send(l, ip.data(), ip.size()) == Err::kOk);
        CHECK(send(l, ip.data(), ip.size()) == Err::kNoBuffer && l.tx.full == 1);
        l.quiet_ms = 0;
        poll(l, kTxLimitMs);
        CHECK(l.tx.reclaimed == kTxFrames && send(l, ip.data(), ip.size()) == Err::kOk);
        Bytes big(1515, 0);
        CHECK(send(l, big.data(), big.size()) == Err::kTooLong);
    } else if (s == "loss") {
        join_net(l);
        for (int i = 0; i < 20; ++i) { /* the beacons keep it */
            CHECK(w.f.receive(kRxqData, w.air));
            CHECK(w.f.receive(kRxqData, rx_buffer(mgmt(0x80, Bytes(14, 0)), 36, -50)));
            poll(l, 1000);
        }
        CHECK(l.state == LinkState::kAssociated);
        /* with keys in, the card marks what is not encrypted as "not of this cipher": beacons still count */
        CHECK(install_key(l, true, 0, kTk, nullptr) == Err::kOk);
        Bytes marked = rx_buffer(mgmt(0x80, Bytes(14, 0)), 36, -50);
        marked[6] |= 0x80; /* bit 23 of the second word */
        for (int i = 0; i < 20; ++i) {
            CHECK(w.f.receive(kRxqMcu, marked));
            poll(l, 1000);
        }
        CHECK(l.state == LinkState::kAssociated && l.bad == 0);
        Bytes data = rx_buffer(mgmt(0x08, Bytes(40, 0)), 36, -50); /* data so marked never goes up */
        data[6] |= 0x80;
        CHECK(w.f.receive(kRxqData, data));
        poll(l, 1);
        CHECK(l.bad == 1 && l.first_bad[1] >> 23 == 1 && w.data.empty());
        poll(l, kLostMs);
        CHECK(l.state == LinkState::kDown && l.fail == LinkFail::kLost);
        join_net(l);
        CHECK(w.f.receive(kRxqData, rx_buffer(mgmt(0xc0, {15, 0}), 36, -50)));
        poll(l, 1);
        CHECK(l.state == LinkState::kDown && l.fail == LinkFail::kDeauthenticated && l.reason == 15);
        join_net(l);
        Bytes e(kEventHeader + 4, 0);
        e[kEventEid] = kEventBeaconLoss;
        /* the firmware's word counts for nothing without its beacon filter: silence decides */
        CHECK(w.f.receive(kRxqMcu, e));
        poll(l, 1);
        CHECK(l.state == LinkState::kAssociated);
        poll(l, kLostMs);
        CHECK(l.state == LinkState::kDown && l.fail == LinkFail::kLost);
    } else if (s == "control") {
        static Control c{};
        c.link = &l, c.table = &g_table;
        l.host = {&c, [](void *ctx, const uint8_t *p, uint32_t n) { control_eapol(*static_cast<Control *>(ctx), p, n); },
                  nullptr};
        mwq_state st{};
        mwq_join j{3, "net"};
        mwq_frame fr{};
        mwq_key k{1, 0, {1}, {0}, {0}};
        const auto call = [&](uint32_t sel, const void *in, uint32_t n, void *out, uint32_t m) {
            return control(c, sel, in, n, out, m);
        };
        CHECK(call(MWQ_SET_KEY, &k, sizeof(k), nullptr, 0) == ControlResult::kNotReady);
        CHECK(call(MWQ_JOIN, &j, sizeof(j) - 1, nullptr, 0) == ControlResult::kBadArgument);
        j.ssid_len = 33;
        CHECK(call(MWQ_JOIN, &j, sizeof(j), nullptr, 0) == ControlResult::kBadArgument && c.generation == 0);
        j.ssid_len = 3;
        CHECK(call(MWQ_JOIN, &j, sizeof(j), nullptr, 0) == ControlResult::kOk);
        CHECK(call(MWQ_STATE, nullptr, 0, &st, sizeof(st)) == ControlResult::kOk);
        CHECK(st.state == MWQ_ASSOCIATED && st.generation == 1 && !memcmp(st.bssid, kAp, 5) && st.rsn_len == 22 &&
              st.rsn[0] == 48 && !memcmp(st.own, kOwn, 6));
        CHECK(call(MWQ_STATE, nullptr, 0, &st, 4) == ControlResult::kBadArgument);
        for (int i = 0; i < 6; ++i) w.from_ap(eth(0x888e, kOwn, static_cast<uint8_t>(i)), false);
        poll(l, 1);
        for (int i = 2; i < 6; ++i) {
            CHECK(call(MWQ_READ_EAPOL, nullptr, 0, &fr, sizeof(fr)) == ControlResult::kOk);
            CHECK(fr.len == 64 && fr.data[14] == i);
        }
        CHECK(call(MWQ_READ_EAPOL, nullptr, 0, &fr, sizeof(fr)) == ControlResult::kOk && fr.len == 0);
        fr.len = 30, fr.data[12] = 8, fr.data[13] = 0;
        CHECK(call(MWQ_SEND_EAPOL, &fr, sizeof(fr), nullptr, 0) == ControlResult::kBadArgument);
        fr.data[12] = 0x88, fr.data[13] = 0x8e;
        CHECK(call(MWQ_SEND_EAPOL, &fr, sizeof(fr), nullptr, 0) == ControlResult::kOk);
        fr.len = 4000;
        CHECK(call(MWQ_SEND_EAPOL, &fr, sizeof(fr), nullptr, 0) == ControlResult::kBadArgument);
        CHECK(call(MWQ_AUTHORIZE, nullptr, 0, nullptr, 0) == ControlResult::kNotReady);
        CHECK(call(MWQ_SET_KEY, &k, sizeof(k), nullptr, 0) == ControlResult::kOk);
        k.pairwise = 0, k.index = 7;
        CHECK(call(MWQ_SET_KEY, &k, sizeof(k), nullptr, 0) == ControlResult::kBadArgument);
        k.index = 1;
        CHECK(call(MWQ_SET_KEY, &k, sizeof(k), nullptr, 0) == ControlResult::kOk);
        CHECK(call(MWQ_AUTHORIZE, nullptr, 0, nullptr, 0) == ControlResult::kOk && l.state == LinkState::kUp);
        CHECK(call(MWQ_LEAVE, nullptr, 0, nullptr, 0) == ControlResult::kOk && l.state == LinkState::kDown);
        CHECK(call(MWQ_SELECTORS, nullptr, 0, nullptr, 0) == ControlResult::kBadArgument);
    } else {
        return 2;
    }
    puts("OK");
    return 0;
}
