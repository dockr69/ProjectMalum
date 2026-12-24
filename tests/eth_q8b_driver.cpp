// Host scenarios for malum-kext/eth_port.cpp: the port logic against a fake backend and a fake family.
#include "eth_port.hpp"
#include "usb_mac.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

using namespace malum::eth;

#define CHECK(expr)                                                                                          \
    do {                                                                                                     \
        if (!(expr)) {                                                                                       \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                          \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

struct FakeHw {
    bool present[2] = {true, true}, init_ok[2] = {true, true}, has_mac[2] = {false, false};
    uint8_t stored_mac[2][6]{};
    uint8_t init_mac[2][6]{};
    std::vector<uint32_t> init_calls;
    Link link[2]{};
    uint32_t link_reads = 0, ring = 4, in_flight[2]{}, done[2]{};
    std::vector<std::vector<uint8_t>> sent[2];
    std::deque<std::vector<uint8_t>> rx_q[2];
    std::string filter;
} g_hw;

struct FakeFamily {
    std::deque<std::vector<uint8_t>> out_q[2];
    uint32_t freed = 0, signals = 0, flushes = 0, input_fail_at = ~0u, inputs = 0;
    std::vector<std::string> links, logs;
    std::vector<std::vector<uint8_t>> received;
    int lock_depth = 0;
    bool lock_misuse = false;
    uint32_t tx_calls = 0, tx_packets = 0, tx_bytes = 0, tx_errors = 0; /* count_tx: the interface's Opkts */
} g_fam;

EthHw hw() {
    EthHw h{};
    h.ctx = &g_hw;
    h.ports = 2;
    h.present = [](void *, uint32_t p) { return g_hw.present[p]; };
    h.read_mac = [](void *, uint32_t p, uint8_t out[6]) {
        std::memcpy(out, g_hw.stored_mac[p], 6);
        return g_hw.has_mac[p];
    };
    h.init = [](void *, uint32_t p, const uint8_t mac[6]) {
        g_hw.init_calls.push_back(p);
        std::memcpy(g_hw.init_mac[p], mac, 6);
        return g_hw.init_ok[p];
    };
    h.link = [](void *, uint32_t p) {
        ++g_hw.link_reads;
        return g_hw.link[p];
    };
    h.tx_room = [](void *, uint32_t p) {
        if (!g_fam.lock_depth) g_fam.lock_misuse = true;
        return g_hw.ring - g_hw.in_flight[p];
    };
    h.tx = [](void *, uint32_t p, const uint8_t *f, uint32_t len) {
        if (!g_fam.lock_depth) g_fam.lock_misuse = true;
        if (g_hw.in_flight[p] == g_hw.ring) return -1;
        ++g_hw.in_flight[p];
        g_hw.sent[p].emplace_back(f, f + len);
        return 0;
    };
    h.reclaim = [](void *, uint32_t p) {
        if (!g_fam.lock_depth) g_fam.lock_misuse = true;
        const uint32_t n = g_hw.done[p] < g_hw.in_flight[p] ? g_hw.done[p] : g_hw.in_flight[p];
        g_hw.in_flight[p] -= n;
        g_hw.done[p] -= n;
        return n;
    };
    h.rx = [](void *, uint32_t p, void (*deliver)(void *, const uint8_t *, uint32_t), void *arg, uint32_t budget) {
        uint32_t n = 0;
        while (n < budget && !g_hw.rx_q[p].empty()) {
            auto f = g_hw.rx_q[p].front();
            g_hw.rx_q[p].pop_front();
            deliver(arg, f.data(), static_cast<uint32_t>(f.size()));
            ++n;
        }
        return n;
    };
    h.filter = [](void *, uint32_t p, bool pr, bool am, uint32_t mc) {
        char b[64];
        std::snprintf(b, sizeof b, "%u %d %d %u", p, pr, am, mc);
        g_hw.filter = b;
    };
    return h;
}

Family fam() {
    Family f{};
    f.ctx = &g_fam;
    f.set_link = [](void *, uint32_t p, const Link &l) {
        char b[64];
        std::snprintf(b, sizeof b, "%u %s %u %s", p, l.up ? "up" : "down", l.mbps, l.full_duplex ? "fd" : "hd");
        g_fam.links.push_back(b);
    };
    f.dequeue = [](void *, uint32_t p) -> void * {
        if (g_fam.out_q[p].empty()) return nullptr;
        auto *v = new std::vector<uint8_t>(g_fam.out_q[p].front());
        g_fam.out_q[p].pop_front();
        return v;
    };
    f.copy = [](void *, void *pkt, uint8_t *buf, uint32_t cap) {
        auto *v = static_cast<std::vector<uint8_t> *>(pkt);
        const uint32_t n = static_cast<uint32_t>(v->size());
        if (n <= cap) std::memcpy(buf, v->data(), n);
        return n;
    };
    f.free_pkt = [](void *, void *pkt) {
        delete static_cast<std::vector<uint8_t> *>(pkt);
        ++g_fam.freed;
    };
    f.input = [](void *, uint32_t, const uint8_t *frame, uint32_t len) {
        if (g_fam.inputs++ == g_fam.input_fail_at) return false;
        g_fam.received.emplace_back(frame, frame + len);
        return true;
    };
    f.flush = [](void *, uint32_t) { ++g_fam.flushes; };
    f.count_tx = [](void *, uint32_t, uint32_t packets, uint32_t bytes, uint32_t errors) {
        ++g_fam.tx_calls;
        g_fam.tx_packets += packets;
        g_fam.tx_bytes += bytes;
        g_fam.tx_errors += errors;
    };
    f.signal = [](void *, uint32_t) { ++g_fam.signals; };
    f.lock = [](void *, uint32_t) { ++g_fam.lock_depth; };
    f.unlock = [](void *, uint32_t) { --g_fam.lock_depth; };
    f.log = [](const char *fmt, uint32_t a, uint32_t b) {
        char buf[160];
        std::snprintf(buf, sizeof buf, fmt, a, b);
        g_fam.logs.push_back(buf);
    };
    return f;
}

void reset() {
    g_hw.~FakeHw();
    new (&g_hw) FakeHw();
    g_fam.~FakeFamily();
    new (&g_fam) FakeFamily();
}

const uint8_t kSerial[] = "S4EVNX0R123456";
constexpr size_t kSerialLen = sizeof kSerial - 1;

bool logged(const char *needle) {
    for (const auto &l : g_fam.logs)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

void ticks(Port &p, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) p.poll();
}

std::vector<uint8_t> frame(uint32_t len, uint8_t tag) {
    std::vector<uint8_t> f(len, 0);
    f[0] = tag;
    return f;
}

bool port1_needs_port0() {
    reset();
    Port ports[2];
    g_hw.present[0] = false;
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 0);
    CHECK(g_hw.init_calls.empty()); // the shared regmap is never touched without function 0
    CHECK(logged("eMAC0 absent"));
    CHECK(logged("eMAC1 stays down"));
    reset();
    g_hw.init_ok[0] = false;
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 0);
    CHECK(g_hw.init_calls == std::vector<uint32_t>{0});
    CHECK(logged("eMAC0 bring-up failed"));
    reset();
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    CHECK((g_hw.init_calls == std::vector<uint32_t>{0, 1})); // port 0 first
    return true;
}

bool only_present_ports_get_instances() {
    reset();
    Port ports[2];
    g_hw.present[1] = false;
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 1);
    CHECK(ports[0].up() && !ports[1].up());
    CHECK(logged("eMAC1 absent"));
    ports[1].poll(); // a port that never came up does nothing
    CHECK(g_hw.link_reads == 0);
    return true;
}

bool link_changes_reach_family() {
    reset();
    Port ports[2];
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    Port &p = ports[0];
    ticks(p, kLinkPollTicks - 1);
    CHECK(g_hw.link_reads == 0); // the PHY is read every 500 ticks, not every tick
    ticks(p, 1);
    CHECK(g_hw.link_reads == 1 && g_fam.links.empty()); // still down: nothing reported
    const Link seq[] = {{true, 2500, true}, {true, 2500, true}, {true, 1000, true}, {false, 0, false},
                        {true, 2500, true}, {true, 100, false}};
    for (const Link &l : seq) {
        g_hw.link[0] = l;
        ticks(p, kLinkPollTicks);
    }
    const std::vector<std::string> want = {"0 up 2500 fd", "0 up 1000 fd", "0 down 0 hd", "0 up 2500 fd",
                                           "0 up 100 hd"};
    CHECK(g_fam.links == want);
    CHECK(p.link().up && p.link().mbps == 100);
    CHECK(logged("eMAC0 link up 2500 Mb/s") && logged("eMAC0 link down"));
    return true;
}

bool output_stalls_when_tx_full() {
    reset();
    Port ports[2];
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    Port &p = ports[0];
    for (uint8_t i = 0; i < 7; ++i) g_fam.out_q[0].push_back(frame(60, i));
    CHECK(p.output() == kOutputNoResources);
    CHECK(g_hw.sent[0].size() == 4 && g_fam.out_q[0].size() == 3); // nothing dequeued that did not fit
    CHECK(g_fam.freed == 4 && !g_fam.lock_misuse && g_fam.lock_depth == 0);
    p.poll(); // no completion yet: no signal
    CHECK(g_fam.signals == 0);
    g_hw.done[0] = 2;
    p.poll();
    p.poll(); // repeated until the output thread runs again
    CHECK(g_fam.signals == 2);
    CHECK(p.output() == kOutputNoResources); // two more fit
    CHECK(g_hw.sent[0].size() == 6);
    g_hw.done[0] = 4;
    p.poll();
    CHECK(p.output() == kOutputDone);
    CHECK(g_hw.sent[0].size() == 7 && g_fam.out_q[0].empty());
    const uint32_t s = g_fam.signals;
    p.poll();
    CHECK(g_fam.signals == s); // not stalled any more
    for (uint8_t i = 0; i < 7; ++i) CHECK(g_hw.sent[0][i][0] == i); // order kept, none lost
    CHECK(p.tx_errors() == 0);
    return true;
}

bool bad_output_lengths_counted() {
    reset();
    Port ports[2];
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    g_fam.out_q[0].push_back(frame(kMaxFrame + 1, 1));
    g_fam.out_q[0].push_back(std::vector<uint8_t>{});
    g_fam.out_q[0].push_back(frame(kMaxFrame, 3));
    CHECK(ports[0].output() == kOutputDone);
    CHECK(g_hw.sent[0].size() == 1 && g_hw.sent[0][0].size() == kMaxFrame);
    CHECK(ports[0].tx_errors() == 2 && g_fam.freed == 3);
    return true;
}

bool tx_counted_for_the_interface() {
    reset();
    Port ports[2];
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    CHECK(ports[0].output() == kOutputDone);
    CHECK(g_fam.tx_calls == 0); // nothing sent: nothing reported
    for (uint8_t i = 0; i < 3; ++i) g_fam.out_q[0].push_back(frame(60, i));
    g_fam.out_q[0].push_back(std::vector<uint8_t>{});
    CHECK(ports[0].output() == kOutputDone);
    CHECK(g_fam.tx_calls == 1); // once per output pass, not per frame
    CHECK(g_fam.tx_packets == 3 && g_fam.tx_bytes == 180 && g_fam.tx_errors == 1);
    for (uint8_t i = 0; i < 3; ++i) g_fam.out_q[0].push_back(frame(100, i)); // ring holds 4: one fits
    CHECK(ports[0].output() == kOutputNoResources);
    CHECK(g_fam.tx_calls == 2 && g_fam.tx_packets == 4 && g_fam.tx_bytes == 280); // reported on a stall too
    Family no_count = fam();
    no_count.count_tx = nullptr; // optional
    Port q;
    CHECK(q.bring_up(hw(), no_count, 1, kSerial, kSerialLen));
    g_fam.out_q[1].push_back(frame(60, 9));
    CHECK(q.output() == kOutputDone && g_hw.sent[1].size() == 1);
    return true;
}

bool rx_delivered_and_flushed() {
    reset();
    Port ports[2];
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    Port &p = ports[1];
    p.poll();
    CHECK(g_fam.flushes == 0);
    for (uint8_t i = 0; i < 3; ++i) g_hw.rx_q[1].push_back(frame(64, i));
    g_fam.input_fail_at = 1;
    p.poll();
    CHECK(g_fam.flushes == 1 && g_fam.received.size() == 2 && p.rx_dropped() == 1);
    for (uint32_t i = 0; i < kRxBudget + 5; ++i) g_hw.rx_q[1].push_back(frame(64, 9));
    p.poll();
    CHECK(g_hw.rx_q[1].empty() && g_fam.flushes == 3); // a tick takes all that waits, in batches
    for (uint32_t i = 0; i < kRxBudget * kRxRounds + 5; ++i) g_hw.rx_q[1].push_back(frame(64, 9));
    p.poll();
    CHECK(g_hw.rx_q[1].size() == 5 && g_fam.flushes == 3 + kRxRounds); // but it ends
    return true;
}

bool mac_fallback_from_serial() {
    reset();
    Port ports[2];
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    const uint8_t *a = ports[0].mac(), *b = ports[1].mac();
    CHECK((a[0] & 3u) == 2u && (b[0] & 3u) == 2u); // locally administered unicast
    CHECK(std::memcmp(a, b, 6) != 0);
    CHECK(std::memcmp(a, g_hw.init_mac[0], 6) == 0 && std::memcmp(b, g_hw.init_mac[1], 6) == 0);
    uint8_t usb[6];
    malum::usb_mac::derive(kSerial, kSerialLen, usb);
    CHECK(std::memcmp(a, usb, 6) != 0);
    uint8_t again[6];
    derive_mac(kSerial, kSerialLen, 0, again);
    CHECK(std::memcmp(a, again, 6) == 0); // stable across boots
    derive_mac(nullptr, 0, 0, again);
    uint8_t other[6];
    derive_mac(nullptr, 0, 1, other);
    CHECK(std::memcmp(again, other, 6) != 0); // distinct without a serial too
    // a stored address wins unless it is zero or multicast
    reset();
    const uint8_t good[6] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55}, mc[6] = {0x01, 0, 0x5e, 0, 0, 1};
    g_hw.has_mac[0] = g_hw.has_mac[1] = true;
    std::memcpy(g_hw.stored_mac[0], good, 6);
    std::memcpy(g_hw.stored_mac[1], mc, 6);
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    CHECK(std::memcmp(ports[0].mac(), good, 6) == 0);
    CHECK((ports[1].mac()[0] & 3u) == 2u);
    reset();
    g_hw.has_mac[0] = true; // stored but all zero
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 3);
    CHECK((ports[0].mac()[0] & 3u) == 2u);
    return true;
}

bool filter_passthrough() {
    reset();
    Port ports[2];
    g_hw.init_ok[1] = false;
    CHECK(bring_up_all(hw(), fam(), ports, kSerial, kSerialLen) == 1);
    ports[0].set_filter(true, false, 3);
    CHECK(g_hw.filter == "0 1 0 3");
    g_hw.filter.clear();
    ports[1].set_filter(true, true, 0);
    CHECK(g_hw.filter.empty());
    return true;
}

struct Scenario {
    const char *name;
    bool (*fn)();
};
const Scenario kScenarios[] = {
    {"port1_needs_port0", port1_needs_port0},
    {"only_present_ports_get_instances", only_present_ports_get_instances},
    {"link_changes_reach_family", link_changes_reach_family},
    {"output_stalls_when_tx_full", output_stalls_when_tx_full},
    {"bad_output_lengths_counted", bad_output_lengths_counted},
    {"tx_counted_for_the_interface", tx_counted_for_the_interface},
    {"rx_delivered_and_flushed", rx_delivered_and_flushed},
    {"mac_fallback_from_serial", mac_fallback_from_serial},
    {"filter_passthrough", filter_passthrough},
};

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    for (const Scenario &s : kScenarios)
        if (!std::strcmp(argv[1], s.name)) {
            const bool ok = s.fn();
            std::printf("%s %s\n", s.name, ok ? "PASS" : "FAIL");
            return ok ? 0 : 1;
        }
    std::fprintf(stderr, "unknown scenario %s\n", argv[1]);
    return 2;
}
