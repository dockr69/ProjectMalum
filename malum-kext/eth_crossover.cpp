/* Crossover test backend (see eth_crossover.hpp). Each port has a receive queue that the other port's tx fills;
 * one producer (the peer's output, serialised by its lock) and one consumer (the poll thread), so the indices
 * are published with release/acquire. */
#include "eth_crossover.hpp"
#include "dhcp_responder.hpp"
#include "vma2_kpi.hpp"

namespace malum::eth_crossover {

namespace {

constexpr uint32_t kSlots = 64, kSlotBytes = 1520;
constexpr uint16_t kTestEtherType = 0x88b5; /* IEEE 802 local experimental */

struct Queue {
    uint8_t *buf;
    uint32_t len[kSlots];
    uint32_t head, tail; /* head: next to fill (peer), tail: next to drain (poll) */
};

Queue g_q[2]{};
/* DHCP: each port's cable end also has a server (dhcp_responder) with its own lease, 10.77.<port>.10 from
 * 10.77.<port>.1. Its replies go to a per-port queue whose only producer is that port's tx (under its lock). */
Queue g_reply[2]{};
bool g_acked[2]{}, g_used[2]{};
dhcp::Lease lease_of(uint32_t port) noexcept {
    return dhcp::Lease{0x0a4d000au | (port << 8), 0x0a4d0001u | (port << 8)};
}
uint32_t g_sent[2]{}, g_reclaimed[2]{}, g_rx[2]{}, g_test_rx[2]{};
bool g_stack_seen[2]{};

uint32_t load(const uint32_t &v) noexcept {
    return __atomic_load_n(&v, __ATOMIC_ACQUIRE);
}
void store(uint32_t &v, uint32_t x) noexcept {
    __atomic_store_n(&v, x, __ATOMIC_RELEASE);
}

bool present(void *, uint32_t port) noexcept {
    return port < 2;
}
bool read_mac(void *, uint32_t port, uint8_t out[6]) noexcept {
    const uint8_t m[6] = {0x02, 0x4d, 0x61, 0x6c, 0x00, static_cast<uint8_t>(port)};
    for (int i = 0; i < 6; ++i) out[i] = m[i];
    return true;
}
bool init(void *, uint32_t port, const uint8_t *) noexcept {
    klog("[Q8B-ETH] eMAC%u crossover port up\n", port);
    return true;
}
eth::Link link(void *, uint32_t) noexcept {
    return eth::Link{true, 2500, true};
}
void serve_dhcp(uint32_t port, const uint8_t *f, uint32_t len) noexcept {
    const dhcp::Lease l = lease_of(port);
    if (g_acked[port] && !g_used[port] && dhcp::uses_address(f, len, l.client_ip)) {
        g_used[port] = true;
        klog("[Q8B-ETH] dhcp: eMAC%u network stack sends from 10.77.%u.10 (ethertype 0x%02x%02x): lease in use\n",
             port, port, f[12], f[13]);
    }
    Queue &q = g_reply[port];
    if (kSlots - 1u - (q.head - load(q.tail)) % kSlots == 0) return;
    const uint32_t slot = q.head % kSlots;
    const uint32_t n = dhcp::reply(f, len, l, q.buf + slot * kSlotBytes, kSlotBytes);
    if (!n) return;
    const bool ack = q.buf[slot * kSlotBytes + dhcp::kReplyTypeOffset] == 5;
    q.len[slot] = n;
    store(q.head, q.head + 1u);
    if (ack) g_acked[port] = true;
    klog("[Q8B-ETH] dhcp: eMAC%u %s -> %s 10.77.%u.10\n", port, ack ? "REQUEST" : "DISCOVER", ack ? "ACK" : "OFFER",
         port);
}

uint32_t tx_room(void *, uint32_t port) noexcept {
    const Queue &q = g_q[port ^ 1u];
    return kSlots - 1u - (q.head - load(q.tail)) % kSlots;
}
int tx(void *, uint32_t port, const uint8_t *f, uint32_t len) noexcept {
    Queue &q = g_q[port ^ 1u];
    if (len > kSlotBytes || tx_room(nullptr, port) == 0) return -1;
    const uint32_t slot = q.head % kSlots;
    for (uint32_t i = 0; i < len; ++i) q.buf[slot * kSlotBytes + i] = f[i];
    q.len[slot] = len;
    store(q.head, q.head + 1u);
    const bool test = len >= 14 && f[12] == (kTestEtherType >> 8) && f[13] == (kTestEtherType & 0xff);
    if (!test && !g_stack_seen[port]) {
        g_stack_seen[port] = true;
        klog("[Q8B-ETH] crossover: first frame from the network stack on eMAC%u (%u bytes, ethertype 0x%02x%02x)\n",
             port, len, len >= 14 ? f[12] : 0u, len >= 14 ? f[13] : 0u);
    }
    ++g_sent[port];
    serve_dhcp(port, f, len);
    return 0;
}
uint32_t reclaim(void *, uint32_t port) noexcept {
    const uint32_t n = g_sent[port] - g_reclaimed[port]; /* the cable takes a frame at once */
    g_reclaimed[port] = g_sent[port];
    return n;
}
uint32_t rx(void *, uint32_t port, void (*deliver)(void *, const uint8_t *, uint32_t), void *arg,
            uint32_t budget) noexcept {
    uint32_t n = 0;
    Queue &r = g_reply[port];
    while (n < budget && r.tail != load(r.head)) { /* the DHCP server's answers first */
        const uint32_t slot = r.tail % kSlots;
        deliver(arg, r.buf + slot * kSlotBytes, r.len[slot]);
        store(r.tail, r.tail + 1u);
        ++n;
    }
    Queue &q = g_q[port];
    while (n < budget && q.tail != load(q.head)) {
        const uint32_t slot = q.tail % kSlots;
        const uint8_t *f = q.buf + slot * kSlotBytes;
        if (q.len[slot] >= 14 && f[12] == (kTestEtherType >> 8) && f[13] == (kTestEtherType & 0xff))
            ++g_test_rx[port];
        deliver(arg, f, q.len[slot]);
        store(q.tail, q.tail + 1u);
        ++n;
    }
    g_rx[port] += n;
    return n;
}
void filter(void *, uint32_t, bool, bool, uint32_t) noexcept {}

} // namespace

bool backend(eth::EthHw &out) noexcept {
    Queue *const sets[2] = {g_q, g_reply};
    for (Queue *set : sets)
        for (uint32_t i = 0; i < 2; ++i) {
            set[i].buf = static_cast<uint8_t *>(kpi_IOMallocData(kSlots * kSlotBytes));
            if (!set[i].buf) return false;
        }
    klog("[Q8B-ETH] crossover test backend (QEMU): eMAC0 <-> eMAC1\n");
    out = eth::EthHw{nullptr, 2, present, read_mac, init, link, tx_room, tx, reclaim, rx, filter, nullptr}; /* no DMA */
    return true;
}

bool self_test(const eth::EthHw &hw, eth::Port *ports) noexcept {
    bool ok = true;
    for (uint32_t from = 0; from < 2; ++from) {
        const uint32_t to = from ^ 1u;
        uint8_t f[60] = {};
        for (int i = 0; i < 6; ++i) f[i] = ports[to].mac()[i], f[6 + i] = ports[from].mac()[i];
        f[12] = kTestEtherType >> 8;
        f[13] = kTestEtherType & 0xff;
        const uint32_t before = g_test_rx[to], dropped = ports[to].rx_dropped();
        const bool sent = hw.tx(hw.ctx, from, f, sizeof f) == 0;
        ports[to].poll(); /* the family's input path: an mbuf, inputPacket, flushInputQueue */
        const bool got = sent && g_test_rx[to] == before + 1u && ports[to].rx_dropped() == dropped;
        if (got)
            klog("[Q8B-ETH] crossover self-test: frame %u->%u received\n", from, to);
        else
            klog("[Q8B-ETH] crossover self-test: frame %u->%u lost (sent=%u dropped=%u)\n", from, to, sent ? 1u : 0u,
                 ports[to].rx_dropped() - dropped);
        ok = ok && got;
    }
    return ok;
}

} // namespace malum::eth_crossover
