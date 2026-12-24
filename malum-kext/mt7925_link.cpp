/* See mt7925_link.hpp. */
#include "mt7925_link.hpp"

namespace malum::mt7925 {

namespace {

constexpr uint16_t kReasonLeaving = 3;

static_assert(kEthBytes == wlan::kEthMax);

void copy(uint8_t *to, const uint8_t *from, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        to[i] = from[i];
}
bool same(const uint8_t *a, const uint8_t *b, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        if (a[i] != b[i]) return false;
    return true;
}
uint64_t pn_of(const uint8_t pn[6]) noexcept {
    uint64_t v = 0;
    for (int i = 0; i < 6; ++i)
        v = v << 8 | pn[i];
    return v;
}

void forget(Link &l) noexcept {
    l.pairwise_in = false;
    for (int i = 0; i < 4; ++i)
        l.group_in[i] = false;
    for (int i = 0; i < 16; ++i) {
        l.pairwise_key[i] = 0;
        for (int k = 0; k < 4; ++k)
            l.group_key[k][i] = 0;
    }
}

void down(Link &l, LinkFail why) noexcept {
    if (l.state == LinkState::kDown) return;
    l.state = LinkState::kDown;
    l.fail = why;
    forget(l);
    (void)sta_remove(*l.dev);
    (void)bss_update(*l.dev, l.bss, l.own, false);
}

/* Whether a data frame may go up, and its packet number taken note of. */
bool fresh(Link &l, const RxFrame &rx, bool group, bool eapol) noexcept {
    if (rx.sec_mode == 0) {
        if (eapol && !group) return true; /* the handshake starts in the clear; the helper checks its MIC */
        ++l.unprotected;
        return false;
    }
    if (rx.sec_mode != kCipherCcmpMcu || rx.key_id > 3 || (group ? !l.group_in[rx.key_id] : !l.pairwise_in)) {
        ++l.bad;
        return false;
    }
    if (!rx.has_pn) {
        ++l.no_pn;
        return !kRequirePn;
    }
    uint64_t &last = group ? l.group_pn[rx.key_id] : l.pairwise_pn;
    const uint64_t pn = pn_of(rx.pn);
    if (pn <= last) {
        ++l.replayed;
        return false;
    }
    last = pn;
    return true;
}

void deliver(Link &l, const RxFrame &rx, const uint8_t *eth, uint32_t len) noexcept {
    const bool eapol = (uint32_t(eth[12]) << 8 | eth[13]) == wlan::kEtherEapol, group = eth[0] & 1u;
    if (!group && !same(eth, l.own, 6)) return;
    if (!fresh(l, rx, group, eapol)) return;
    if (eapol) {
        if (l.host.eapol) l.host.eapol(l.host.ctx, eth, len);
    } else if (l.state == LinkState::kUp && l.host.data) {
        ++l.delivered;
        l.host.data(l.host.ctx, eth, len);
    }
}

/* One received 802.11 or translated frame. `mgmt` receives what the join waits for. */
void take(Link &l, const uint8_t *buf, uint32_t len, wlan::MgmtInfo *mgmt) noexcept {
    if (tx_done(l.tx, buf, len)) return;
    RxFrame rx;
    if (!parse_rx(buf, len, rx) || l.state == LinkState::kDown) return;
    /* A mismatch only says that the card did not decrypt it: with keys in, it says so of every beacon. */
    const bool management = !rx.header_translated && !(rx.data[0] & 0x0cu);
    if (rx.fcs_error || rx.icv_error || rx.mic_error || (rx.cipher_mismatch && !management)) {
        for (uint32_t i = 0; !l.bad && i < 16; ++i)
            l.first_bad[i / 4] = l.first_bad[i / 4] >> 8 | uint32_t(buf[i]) << 24;
        ++l.bad;
        return;
    }
    if (rx.header_translated) {
        /* assumption: a translated unicast frame carries the access point's station index */
        if (rx.len < wlan::kEthHeader || rx.len > wlan::kEthMax || (!(rx.data[0] & 1u) && rx.wlan_idx != kWlanPeer))
            return;
        l.quiet_ms = 0;
        deliver(l, rx, rx.data, rx.len);
        return;
    }
    if (rx.len >= wlan::kMacHeader && same(rx.data + 10, l.bss.bssid, 6)) l.quiet_ms = 0;
    const wlan::MgmtInfo m = wlan::parse_mgmt(rx.data, rx.len, l.own, l.bss.bssid);
    if (m.kind == wlan::Mgmt::kDeauth || m.kind == wlan::Mgmt::kDisassoc) {
        l.reason = m.reason;
        down(l, LinkFail::kDeauthenticated);
        return;
    }
    if (m.kind != wlan::Mgmt::kNone) {
        if (mgmt) *mgmt = m;
        return;
    }
    if (const uint32_t n = wlan::to_ethernet(rx.data, rx.len, l.bss.bssid, l.dev->work->eth, kEthBytes))
        deliver(l, rx, l.dev->work->eth, n);
}

bool drain(Link &l, wlan::MgmtInfo *mgmt, bool *roc_granted) noexcept {
    bool any = false;
    uint8_t *const buf = l.dev->work->frame;
    Ring *const rings[] = {&l.dev->rx_mcu, &l.dev->rx_data};
    for (Ring *ring : rings)
        for (uint32_t i = 0; i < kRxEntries; ++i) {
            uint32_t len = 0;
            if (ring_receive(*l.dev, *ring, buf, kRxBufBytes, len, 0) != Err::kOk) break;
            any = true;
            if (len > kRxBufBytes) len = kRxBufBytes;
            /* events of the firmware carry packet type 7 without the frame flag, which parse_rx refuses */
            RxFrame probe;
            if (ring == &l.dev->rx_mcu && len >= kEventHeader && !parse_rx(buf, len, probe) && !(buf[3] >> 3 == 6)) {
                if (buf[37] != 0) continue; /* a late answer to a command */
                /* Not the end of the link: Linux heeds this only with the firmware's beacon filter on, which we do
                 * not use. On the board it came while traffic flowed. Silence decides (kLostMs). */
                if (buf[kEventEid] == kEventBeaconLoss) ++l.beacon_loss;
                /* the grant: a tag, a length, BSS, token, status 0 */
                if (buf[kEventEid] == kEventRoc && roc_granted && len >= kEventHeader + 11 &&
                    buf[kEventHeader + 9] == kRocToken && buf[kEventHeader + 10] == 0)
                    *roc_granted = true;
                continue;
            }
            take(l, buf, len, mgmt);
        }
    return any;
}

/* Sends `frame` and waits for the answer of kind `want`, a few times. */
bool exchange(Link &l, const uint8_t *frame, uint32_t len, wlan::Mgmt want, wlan::MgmtInfo &got) noexcept {
    const uint8_t rate = l.bss.band == wlan::kBand2g ? kRateCck1 : kRateOfdm6;
    for (uint32_t t = 0; t < kJoinTries && l.state != LinkState::kDown; ++t) {
        if (send_mgmt(*l.dev, l.tx, frame, len, rate) != Err::kOk) return false;
        for (uint32_t ms = 0; ms < kJoinWaitMs && l.state != LinkState::kDown; ++ms) {
            got = {};
            (void)drain(l, &got, nullptr);
            if (got.kind == want) return true;
            l.dev->io.sleep_us(l.dev->io.ctx, 1000);
        }
    }
    return false;
}

LinkFail associate(Link &l) noexcept {
    Dev &dev = *l.dev;
    bool granted = false;
    if (set_fixed_rates(dev.io) != Err::kOk || bss_update(dev, l.bss, l.own, false) != Err::kOk ||
        sta_update(dev, l.bss, false, 0) != Err::kOk || roc_acquire(dev, l.bss, kRocMs) != Err::kOk)
        return LinkFail::kCard;
    for (uint32_t ms = 0; !granted && ms < 1000; ++ms) {
        (void)drain(l, nullptr, &granted);
        if (!granted) dev.io.sleep_us(dev.io.ctx, 1000);
    }
    if (!granted) return LinkFail::kNoGrant;

    uint8_t frame[wlan::kMgmtMax];
    wlan::MgmtInfo got{};
    uint32_t n = wlan::build_auth(frame, l.own, l.bss.bssid);
    if (!exchange(l, frame, n, wlan::Mgmt::kAuth, got)) return LinkFail::kNoAuth;
    l.status = got.status;
    if (got.status || got.algorithm != 0 || got.sequence != 2) return LinkFail::kAuthRefused;
    n = wlan::build_assoc(frame, l.own, l.bss);
    if (!exchange(l, frame, n, wlan::Mgmt::kAssoc, got)) return LinkFail::kNoAssoc;
    l.status = got.status;
    if (got.status || !got.aid || got.aid > 2007) return LinkFail::kAssocRefused;
    if (sta_update(dev, l.bss, true, got.aid) != Err::kOk || bss_update(dev, l.bss, l.own, true) != Err::kOk)
        return LinkFail::kCard;
    return LinkFail::kNone;
}

} // namespace

const char *fail_name(LinkFail f) noexcept {
    switch (f) {
    case LinkFail::kNone: return "ok";
    case LinkFail::kNotFound: return "no joinable access point with that name";
    case LinkFail::kNoGrant: return "the card gave no channel";
    case LinkFail::kNoAuth: return "no authentication answer";
    case LinkFail::kAuthRefused: return "authentication refused";
    case LinkFail::kNoAssoc: return "no association answer";
    case LinkFail::kAssocRefused: return "association refused";
    case LinkFail::kDeauthenticated: return "deauthenticated";
    case LinkFail::kLost: return "access point lost";
    case LinkFail::kCard: return "the card refused a command";
    }
    return "unknown";
}

void join(Link &l, const uint8_t *ssid, uint32_t ssid_len, wlan::ScanTable &table) noexcept {
    leave(l);
    l.fail = LinkFail::kNone;
    l.reason = l.status = 0;
    static ScanTarget target;
    target = {};
    if (!ssid_len || ssid_len > sizeof(target.ssid)) {
        l.fail = LinkFail::kNotFound;
        return;
    }
    copy(target.ssid, ssid, ssid_len);
    target.ssid_len = static_cast<uint8_t>(ssid_len);
    table.count = table.dropped = 0;
    for (uint8_t band = wlan::kBand2g; band <= wlan::kBand5g; ++band) {
        ScanStats st{};
        if (l.bands & (1u << band)) (void)scan(*l.dev, band, table, st, &target);
    }
    if (!target.found) {
        l.fail = LinkFail::kNotFound;
        return;
    }
    l.bss = target.best;
    l.state = LinkState::kJoining;
    l.quiet_ms = 0;
    l.pairwise_pn = 0;
    const LinkFail why = associate(l);
    (void)roc_abort(*l.dev);
    if (why != LinkFail::kNone) {
        down(l, why);
        l.fail = why;
    } else if (l.state != LinkState::kDown) {
        l.state = LinkState::kAssociated;
    }
}

bool poll(Link &l, uint32_t elapsed_ms) noexcept {
    const bool any = drain(l, nullptr, nullptr);
    for (uint32_t i = 0; i < elapsed_ms && i < kTxLimitMs; ++i)
        tx_age(l.tx, kTxLimitMs);
    if (l.state == LinkState::kAssociated || l.state == LinkState::kUp) {
        l.quiet_ms += elapsed_ms;
        if (l.quiet_ms >= kLostMs) down(l, LinkFail::kLost);
    }
    return any;
}

Err send(Link &l, const uint8_t *frame, uint32_t len) noexcept {
    if (len < wlan::kEthHeader) return Err::kTooLong;
    const bool eapol = (uint32_t(frame[12]) << 8 | frame[13]) == wlan::kEtherEapol;
    if (l.state != LinkState::kUp && !(eapol && l.state == LinkState::kAssociated)) return Err::kNotReady;
    return send_data(*l.dev, l.tx, frame, len, l.pairwise_in);
}

Err install_key(Link &l, bool pairwise, uint8_t index, const uint8_t key[16], const uint8_t rsc[6]) noexcept {
    if (l.state != LinkState::kAssociated && l.state != LinkState::kUp) return Err::kNotReady;
    if (pairwise ? index != 0 : (index < 1 || index > 3)) return Err::kTooLong;
    uint8_t *have = pairwise ? l.pairwise_key : l.group_key[index];
    bool &in = pairwise ? l.pairwise_in : l.group_in[index];
    if (in && same(have, key, 16)) return Err::kOk;
    const Err e = set_key(*l.dev, l.bss.bssid, pairwise, index, key, rsc);
    if (e != Err::kOk) return e;
    copy(have, key, 16);
    in = true;
    if (pairwise)
        l.pairwise_pn = 0;
    else
        l.group_pn[index] = 0;
    if (!pairwise && rsc) /* the access point's next group number; least significant byte first on the air */
        for (int i = 5; i >= 0; --i)
            l.group_pn[index] = l.group_pn[index] << 8 | rsc[i];
    return Err::kOk;
}

bool authorize(Link &l) noexcept {
    const bool group = l.group_in[1] || l.group_in[2] || l.group_in[3];
    if (l.state != LinkState::kAssociated || !l.pairwise_in || !group) return false;
    l.state = LinkState::kUp;
    return true;
}

void leave(Link &l) noexcept {
    if (l.state == LinkState::kDown) return;
    uint8_t frame[wlan::kMgmtMax];
    const uint32_t n = wlan::build_deauth(frame, l.own, l.bss.bssid, kReasonLeaving);
    (void)send_mgmt(*l.dev, l.tx, frame, n, l.bss.band == wlan::kBand2g ? kRateCck1 : kRateOfdm6);
    down(l, LinkFail::kNone);
}

} // namespace malum::mt7925
