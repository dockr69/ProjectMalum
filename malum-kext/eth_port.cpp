/* Ethernet port logic (see eth_port.hpp). */
#include "eth_port.hpp"
#include "usb_mac.hpp"

namespace malum::eth {

void derive_mac(const uint8_t *serial, size_t n, uint32_t port, uint8_t out[6]) noexcept {
    uint8_t buf[64 + 5];
    size_t k = 0;
    for (; k < n && k < 64; ++k) buf[k] = serial[k];
    const uint8_t tag[5] = {'/', 'e', 't', 'h', static_cast<uint8_t>('0' + port)};
    for (uint8_t c : tag) buf[k++] = c;
    usb_mac::derive(buf, k, out); /* the tag also keeps an empty serial from USB's fixed fallback */
}

bool Port::bring_up(const EthHw &hw, const Family &fam, uint32_t port, const uint8_t *serial,
                    size_t n) noexcept {
    hw_ = hw;
    fam_ = fam;
    port_ = port;
    up_ = false;
    link_ = Link{false, 0, false};
    uint8_t m[6] = {};
    bool valid = hw.read_mac && hw.read_mac(hw.ctx, port, m) && !(m[0] & 1u);
    if (valid) {
        uint8_t any = 0;
        for (uint8_t b : m) any |= b;
        valid = any != 0;
    }
    if (!valid) derive_mac(serial, n, port, m);
    for (int i = 0; i < 6; ++i) mac_[i] = m[i];
    if (!hw.init(hw.ctx, port, mac_)) {
        fam.log("[Q8B-ETH] eMAC%u bring-up failed\n", port, 0);
        return false;
    }
    up_ = true;
    return true;
}

int Port::output() noexcept {
    stalled_ = false;
    uint32_t packets = 0, bytes = 0, errors = 0;
    int result = kOutputDone;
    for (;;) {
        fam_.lock(fam_.ctx, port_);
        const uint32_t room = hw_.tx_room(hw_.ctx, port_);
        fam_.unlock(fam_.ctx, port_);
        if (room == 0) { /* dequeue only what the ring takes: the family cannot take a packet back */
            stalled_ = true;
            result = kOutputNoResources;
            break;
        }
        void *pkt = fam_.dequeue(fam_.ctx, port_);
        if (!pkt) break;
        const uint32_t len = fam_.copy(fam_.ctx, pkt, frame_, kMaxFrame);
        fam_.free_pkt(fam_.ctx, pkt);
        if (len == 0 || len > kMaxFrame) {
            ++errors;
            continue;
        }
        fam_.lock(fam_.ctx, port_);
        const int r = hw_.tx(hw_.ctx, port_, frame_, len);
        fam_.unlock(fam_.ctx, port_);
        if (r < 0) {
            ++errors;
        } else {
            ++packets;
            bytes += len;
        }
    }
    tx_errors_ += errors;
    if (fam_.count_tx && (packets || errors)) fam_.count_tx(fam_.ctx, port_, packets, bytes, errors);
    return result;
}

void Port::deliver(void *self, const uint8_t *frame, uint32_t len) noexcept {
    auto *p = static_cast<Port *>(self);
    if (!p->fam_.input(p->fam_.ctx, p->port_, frame, len)) ++p->rx_dropped_;
}

void Port::poll() noexcept {
    if (!up_) return;
    fam_.lock(fam_.ctx, port_);
    hw_.reclaim(hw_.ctx, port_);
    const uint32_t room = hw_.tx_room(hw_.ctx, port_);
    fam_.unlock(fam_.ctx, port_);
    /* every tick while stalled: a signal before the family armed its wakeup would otherwise be lost */
    if (stalled_ && room) fam_.signal(fam_.ctx, port_);
    for (uint32_t i = 0; i < kRxRounds; ++i) {
        const uint32_t got = hw_.rx(hw_.ctx, port_, deliver, this, kRxBudget);
        if (got) fam_.flush(fam_.ctx, port_);
        if (got < kRxBudget) break;
    }
    if (++ticks_ < kLinkPollTicks) return;
    ticks_ = 0;
    const Link l = hw_.link(hw_.ctx, port_);
    if (l.up == link_.up && (!l.up || (l.mbps == link_.mbps && l.full_duplex == link_.full_duplex))) return;
    link_ = l;
    if (l.up)
        fam_.log("[Q8B-ETH] eMAC%u link up %u Mb/s\n", port_, l.mbps);
    else
        fam_.log("[Q8B-ETH] eMAC%u link down\n", port_, 0);
    fam_.set_link(fam_.ctx, port_, l);
}

void Port::set_filter(bool promisc, bool allmulti, uint32_t mc_count) noexcept {
    if (up_) hw_.filter(hw_.ctx, port_, promisc, allmulti, mc_count);
}

uint32_t bring_up_all(const EthHw &hw, const Family &fam, Port *ports, const uint8_t *serial, size_t n) noexcept {
    uint32_t mask = 0;
    for (uint32_t p = 0; p < hw.ports && p < 2; ++p) {
        if (!hw.present(hw.ctx, p)) {
            fam.log("[Q8B-ETH] eMAC%u absent (function %u not handed over)\n", p, p);
            continue;
        }
        if (p == 1 && !(mask & 1u)) {
            fam.log("[Q8B-ETH] eMAC1 stays down: function 0 did not do the common bring-up\n", 0, 0);
            continue;
        }
        if (ports[p].bring_up(hw, fam, p, serial, n)) mask |= 1u << p;
    }
    return mask;
}

} // namespace malum::eth
