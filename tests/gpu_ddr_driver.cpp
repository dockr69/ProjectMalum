/* q8b_ddr_vote against a fake command database and a fake RPMh controller. */
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "q8b_ddr_vote.hpp"

using namespace malum::q8b_ddr;

namespace {

struct Fake {
    std::vector<uint8_t> db = std::vector<uint8_t>(kDbSize, 0);
    std::map<uint32_t, uint32_t> reg;
    std::vector<std::pair<uint32_t, uint32_t>> writes;
    std::string log;
    bool complete = true; /* the controller answers a trigger */
    uint32_t major = 2;

    void put16(uint32_t at, uint16_t v) { std::memcpy(&db[at], &v, 2); }
    void put32(uint32_t at, uint32_t v) { std::memcpy(&db[at], &v, 4); }
    /* a database with one slave table holding the three BCMs */
    void fill(bool with_acv = true) {
        const uint8_t magic[4] = {0xdb, 0x30, 0x03, 0x0c};
        std::memcpy(&db[4], magic, 4);
        const uint32_t data = 8 + 8 * 16 + 8; /* the header: version, magic, eight tables, checksum, reserved */
        put16(8, 5);                          /* slave id */
        put16(10, 0);                         /* entry headers at data + 0 */
        put16(12, 0x200);                     /* aux data at data + 0x200 */
        put16(14, with_acv ? 3 : 2);
        const struct { const char *id; uint32_t addr; uint32_t unit; uint16_t width; uint8_t vcd; } bcm[3] = {
            {"SH0", 0x50000, 1000000, 16, 1}, {"MC0", 0x50004, 1000000, 4, 0}, {"ACV", 0x500ac, 1, 0, 0}};
        for (int i = 0; i < 3; ++i) {
            const uint32_t e = data + uint32_t(i) * 24;
            std::memset(&db[e], 0, 8);
            std::memcpy(&db[e], bcm[i].id, std::strlen(bcm[i].id));
            put32(e + 16, bcm[i].addr);
            put16(e + 20, 8);
            put16(e + 22, uint16_t(i * 10)); /* not on word boundaries */
            const uint32_t a = data + 0x200 + uint32_t(i) * 10;
            put32(a, bcm[i].unit);
            put16(a + 4, bcm[i].width);
            db[a + 6] = bcm[i].vcd;
        }
        reg[0x00] = major << 16 | 7 << 8;
        reg[0x0c] = 8u << 12; /* DRV 2 has 8 TCS */
    }
};

int unaligned;
uint32_t db_rd(void *c, uint32_t off) {
    uint32_t v;
    unaligned += (off & 3) != 0;
    std::memcpy(&v, &static_cast<Fake *>(c)->db[off], 4);
    return v;
}
uint32_t rd(void *c, uint32_t off) { return static_cast<Fake *>(c)->reg[off]; }
void wr(void *c, uint32_t off, uint32_t v) {
    Fake &f = *static_cast<Fake *>(c);
    f.writes.push_back({off, v});
    f.reg[off] = v;
    const Layout l = layout(f.major);
    for (uint32_t t = 0; t < 8; ++t)
        if (off == kTcsBase + t * l.tcs_stride + l.control && (v & kTrigger) && f.complete)
            for (uint32_t n = 0; n < 3; ++n) f.reg[kTcsBase + t * l.tcs_stride + l.cmd_status + n * l.cmd_stride] = 0x10100;
}
void delay(void *, uint32_t) {}
std::string *g_log;
void logger(const char *fmt, uint32_t a, uint32_t b) {
    char line[256];
    std::snprintf(line, sizeof line, fmt, a, b);
    *g_log += line;
}
Env env(Fake &f) {
    g_log = &f.log;
    return Env{&f, db_rd, rd, wr, delay, logger};
}

int failures;
#define EXPECT(x) \
    do { if (!(x)) { std::printf("FAIL %s:%d %s\n", __func__, __LINE__, #x); ++failures; return; } } while (0)

void off_touches_nothing() {
    Fake f; /* an empty database: any read would be reported */
    Env e = env(f);
    e.db = nullptr, e.rd = nullptr, e.wr = nullptr;
    EXPECT(run(e, 0) == kOff && f.log.empty());
    std::printf("PASS off\n");
}
void looking_writes_nothing() {
    Fake f;
    f.fill();
    EXPECT(run(env(f), 1) == kOk && f.writes.empty());
    EXPECT(f.log.find("MC0 at 0x50004") != std::string::npos && f.log.find("TCS 1") != std::string::npos);
    std::printf("PASS look\n");
}
void the_vote(uint32_t major) {
    Fake f;
    f.major = major;
    f.fill();
    EXPECT(run(env(f), 2) == kOk);
    const Layout l = layout(major);
    const uint32_t t = kTcsBase; /* TCS 0 */
    std::map<uint32_t, uint32_t> addr_data;
    std::vector<uint32_t> order;
    for (uint32_t n = 0; n < 3; ++n) {
        const uint32_t a = f.reg[t + l.cmd_addr + n * l.cmd_stride];
        order.push_back(a);
        addr_data[a] = f.reg[t + l.cmd_data + n * l.cmd_stride];
        EXPECT(f.reg[t + l.cmd_msgid + n * l.cmd_stride] == 0x10108); /* write, answer wanted, 8 bytes */
    }
    /* VCD 0 first (MC0, ACV), the commit bit on the last of each domain; full votes so that nothing is lowered */
    EXPECT((order == std::vector<uint32_t>{0x50004, 0x500ac, 0x50000}));
    EXPECT(addr_data[0x50004] == 0x20003fff && addr_data[0x500ac] == 0x60000008 && addr_data[0x50000] == 0x60003fff);
    EXPECT(f.reg[t + l.control] == 0 && f.reg[t + l.cmd_enable] == 0); /* given back */
    /* the plan is in the log before the first write */
    EXPECT(f.log.find("write 0x18220d") != std::string::npos);
    bool triggered = false;
    for (auto &w : f.writes) triggered |= w.first == t + l.control && (w.second & kTrigger);
    EXPECT(triggered);
    std::printf("PASS vote_v%u\n", major);
}
void a_busy_tcs_is_left_alone() {
    Fake f;
    f.fill();
    const Layout l = layout(2);
    f.reg[kTcsBase + l.cmd_enable] = 1; /* TCS 0 in use */
    EXPECT(run(env(f), 2) == kOk);
    for (auto &w : f.writes) EXPECT(w.first == kTcsBase + 0x08 || (w.first >= kTcsBase + l.tcs_stride && w.first < kTcsBase + 2 * l.tcs_stride));
    Fake g;
    g.fill();
    g.reg[kTcsBase + l.cmd_enable] = 1, g.reg[kTcsBase + l.tcs_stride + l.control] = kTrigger;
    EXPECT(run(env(g), 2) == kBusy && g.writes.empty());
    std::printf("PASS busy\n");
}
void refusals() {
    Fake none;
    EXPECT(run(env(none), 2) == kNoDb && none.writes.empty());
    Fake two;
    two.fill(false);
    EXPECT(run(env(two), 2) == kNoBcm && two.writes.empty());
    Fake silent;
    silent.fill();
    silent.complete = false;
    EXPECT(run(env(silent), 2) == kTimeout);
    Fake strange;
    strange.fill();
    strange.reg[0x0c] = 0;
    EXPECT(run(env(strange), 2) == kBusy && strange.writes.empty());
    std::printf("PASS refusals\n");
}

} // namespace

int main() {
    off_touches_nothing();
    looking_writes_nothing();
    the_vote(2);
    the_vote(3);
    a_busy_tcs_is_left_alone();
    refusals();
    if (unaligned) std::printf("FAIL %d unaligned reads\n", unaligned), ++failures;
    return failures != 0;
}
