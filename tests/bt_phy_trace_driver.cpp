#include "bt_phy.hpp"
#include "bt_trace.hpp"
#include <cstdio>
#include <cstring>
#include <initializer_list>
using namespace malum::bt;
#define CHECK(...) do { if (!(__VA_ARGS__)) { std::printf("line %d: %s\n", __LINE__, #__VA_ARGS__); return 1; } } while (0)

static const uint8_t kFeatures[] = {0x3e, 0x0c, 0x04, 0, 0x00, 0x02, 0x05, 0x41, 0, 0, 0, 0, 0, 0};
static const uint8_t kSetPhy[] = {0x32, 0x20, 7, 0x00, 0x02, 0, 2, 2, 0, 0};

static int phy() {
    PhyStarter p;
    uint8_t c[10], d[8];
    bool fake;
    CHECK(!p.next(c));
    CHECK(p.event(kFeatures, sizeof kFeatures, d, fake) && !fake);
    CHECK(p.next(c) && !std::memcmp(c, kSetPhy, 10));
    CHECK(!p.next(c) && !p.host_command(0x2016)); /* one at a time */
    const uint8_t ok[] = {0x0f, 4, 0, 1, 0x32, 0x20};
    CHECK(!p.event(ok, 6, d, fake) && !fake);
    CHECK(p.host_command(0x2016));
    /* a second connection waits for the host's command */
    CHECK(p.event(kFeatures, sizeof kFeatures, d, fake) && !p.next(c));
    const uint8_t other[] = {0x0e, 4, 1, 0x11, 0x20, 0}, mine[] = {0x0f, 4, 0, 1, 0x16, 0x20};
    CHECK(p.event(other, 6, d, fake) && !p.next(c));
    CHECK(p.event(mine, 6, d, fake) && p.next(c));
    /* could not be sent, then refused: the host still hears that the change is over */
    p.not_sent();
    CHECK(p.next(c));
    const uint8_t no[] = {0x0f, 4, 0x11, 1, 0x32, 0x20}, done[] = {0x3e, 6, 0x0c, 0, 0x00, 0x02, 1, 1};
    CHECK(!p.event(no, 6, d, fake) && fake && !std::memcmp(d, done, 8));
    /* disconnected while waiting, and while the command is out */
    const uint8_t bye[] = {0x05, 4, 0, 0x00, 0x02, 0x13};
    CHECK(p.event(kFeatures, sizeof kFeatures, d, fake) && p.event(bye, 6, d, fake) && !p.next(c));
    CHECK(p.event(kFeatures, sizeof kFeatures, d, fake) && p.next(c) && p.event(bye, 6, d, fake));
    CHECK(!p.event(no, 6, d, fake) && !fake);
    /* the host's command that never went out, and the one without an answer, block nothing */
    CHECK(p.host_command(0x0c35) && p.host_command(0x2016));
    p.host_not_sent();
    CHECK(p.event(kFeatures, sizeof kFeatures, d, fake) && p.next(c));
    CHECK(!p.event(ok, 6, d, fake));
    uint8_t f[14]; /* no 2M, or an error: left alone */
    std::memcpy(f, kFeatures, 14);
    f[7] = 0x40;
    CHECK(p.event(f, 14, d, fake) && !p.next(c));
    std::memcpy(f, kFeatures, 14);
    f[3] = 0x3e;
    CHECK(p.event(f, 14, d, fake) && !p.next(c));
    for (int i = 0; i < 20; ++i) CHECK(p.event(kFeatures, sizeof kFeatures, d, fake)); /* more than fit */
    for (size_t n = 0; n < sizeof kFeatures; ++n) CHECK(p.event(kFeatures, n, d, fake));
    return 0;
}

static int trace() {
    uint8_t b[64] = {};
    auto len = [&](Packet t, std::initializer_list<uint8_t> v, size_t n) {
        std::memset(b, 0, sizeof b);
        std::memcpy(b, v.begin(), v.size());
        return trace_length(t, b, n);
    };
    CHECK(len(Packet::kEvent, {0x3e, 40, 0x02}, 42) == 0 && len(Packet::kEvent, {0x3e, 40, 0x0d}, 42) == 0);
    CHECK(len(Packet::kCommand, {0x42, 0x20, 6}, 9) == 0 && len(Packet::kEvent, {0x0e, 4, 1, 0x42, 0x20}, 6) == 0);
    CHECK(len(Packet::kEvent, {0x3e, 0x0c, 0x04}, 14) == 14);
    /* ACL: headers and the first byte above them, never what a keyboard types; a continuation has no such header */
    CHECK(len(Packet::kAcl, {0, 2, 60, 0, 56, 0, 4, 0}, 64) == 9);
    CHECK(len(Packet::kAcl, {0, 0x20, 14, 0, 10, 0, 0x41, 0, 0xa1, 1}, 18) == 9);
    CHECK(len(Packet::kAcl, {0, 0x12, 60, 0, 4, 5, 6, 7}, 64) == 4);
    CHECK(len(Packet::kAcl, {0, 2, 3, 0, 9, 0, 4}, 7) == 7);
    CHECK(len(Packet::kCommand, {0x2e, 0x04, 10}, 13) == 3 && len(Packet::kCommand, {0x30, 0x04, 38}, 41) == 3);
    CHECK(len(Packet::kEvent, {0x3b, 10, 1}, 12) == 2 && len(Packet::kEvent, {0x15, 23, 1}, 25) == 2);
    CHECK(len(Packet::kEvent, {0x0e, 36, 1, 0x57, 0x0c, 0}, 38) == 6);
    /* keys */
    CHECK(len(Packet::kCommand, {0x19, 0x20, 28}, 31) == 3 && len(Packet::kCommand, {0x0b, 0x04, 22}, 25) == 3);
    CHECK(len(Packet::kEvent, {0x18, 23}, 25) == 2 && len(Packet::kEvent, {0x3e, 34, 0x09}, 36) == 4);
    CHECK(len(Packet::kAcl, {0, 2, 21, 0, 17, 0, 6, 0, 6}, 25) == 9);
    return 0;
}

int main() { return phy() || trace(); }
