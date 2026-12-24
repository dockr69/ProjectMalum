/* See mt7925_control.hpp. */
#include "mt7925_control.hpp"

namespace malum::mt7925 {

namespace {

static_assert(MWQ_RSN_MAX >= wlan::kRsnMax && MWQ_FRAME_MAX == wlan::kEthMax);

void copy(uint8_t *to, const uint8_t *from, uint32_t n) noexcept {
    for (uint32_t i = 0; i < n; ++i)
        to[i] = from[i];
}

ControlResult result(Err e) noexcept {
    if (e == Err::kOk) return ControlResult::kOk;
    if (e == Err::kTooLong) return ControlResult::kBadArgument;
    return e == Err::kNotReady || e == Err::kNoBuffer ? ControlResult::kNotReady : ControlResult::kFailed;
}

} // namespace

void control_eapol(Control &c, const uint8_t *frame, uint32_t len) noexcept {
    if (len > MWQ_FRAME_MAX) return;
    if (c.count == kEapolQueue) {
        c.head = (c.head + 1) % kEapolQueue;
        --c.count;
    }
    mwq_frame &f = c.eapol[(c.head + c.count++) % kEapolQueue];
    f.len = len;
    copy(f.data, frame, len);
}

ControlResult control(Control &c, uint32_t selector, const void *in, uint32_t in_size, void *out,
                      uint32_t out_size) noexcept {
    Link &l = *c.link;
    switch (selector) {
    case MWQ_STATE: {
        if (!out || out_size != sizeof(mwq_state)) return ControlResult::kBadArgument;
        auto *s = static_cast<mwq_state *>(out);
        for (uint32_t i = 0; i < sizeof(*s); ++i)
            static_cast<uint8_t *>(out)[i] = 0;
        s->abi = MWQ_ABI;
        s->state = static_cast<uint32_t>(l.state);
        s->fail = static_cast<uint32_t>(l.fail);
        s->reason = l.reason;
        s->status = l.status;
        s->generation = c.generation;
        copy(s->own, l.own, 6);
        if (l.state != LinkState::kDown) {
            copy(s->bssid, l.bss.bssid, 6);
            s->rsn_len = l.bss.rsn_len;
            copy(s->rsn, l.bss.rsn_element, l.bss.rsn_len);
        }
        return ControlResult::kOk;
    }
    case MWQ_JOIN: {
        mwq_join j;
        if (!in || in_size != sizeof(j)) return ControlResult::kBadArgument;
        copy(reinterpret_cast<uint8_t *>(&j), static_cast<const uint8_t *>(in), sizeof(j));
        if (!j.ssid_len || j.ssid_len > sizeof(j.ssid)) return ControlResult::kBadArgument;
        c.head = c.count = 0;
        ++c.generation;
        join(l, j.ssid, j.ssid_len, *c.table);
        return l.state == LinkState::kAssociated ? ControlResult::kOk : ControlResult::kFailed;
    }
    case MWQ_READ_EAPOL: {
        if (!out || out_size != sizeof(mwq_frame)) return ControlResult::kBadArgument;
        auto *f = static_cast<mwq_frame *>(out);
        f->len = 0;
        if (c.count) {
            const mwq_frame &from = c.eapol[c.head];
            f->len = from.len;
            copy(f->data, from.data, from.len);
            c.head = (c.head + 1) % kEapolQueue;
            --c.count;
        }
        return ControlResult::kOk;
    }
    case MWQ_SEND_EAPOL: {
        const auto *f = static_cast<const mwq_frame *>(in);
        if (!in || in_size != sizeof(mwq_frame) || f->len < wlan::kEthHeader || f->len > MWQ_FRAME_MAX ||
            f->data[12] != 0x88 || f->data[13] != 0x8e)
            return ControlResult::kBadArgument;
        return result(send(l, f->data, f->len));
    }
    case MWQ_SET_KEY: {
        const auto *k = static_cast<const mwq_key *>(in);
        if (!in || in_size != sizeof(mwq_key) || k->pairwise > 1 || k->index > 3) return ControlResult::kBadArgument;
        return result(install_key(l, k->pairwise != 0, static_cast<uint8_t>(k->index), k->key, k->rsc));
    }
    case MWQ_AUTHORIZE: return authorize(l) ? ControlResult::kOk : ControlResult::kNotReady;
    case MWQ_LEAVE:
        leave(l);
        c.head = c.count = 0;
        return ControlResult::kOk;
    default: return ControlResult::kBadArgument;
    }
}

} // namespace malum::mt7925
