#include "q8b_ddr_vote.hpp"

namespace malum::q8b_ddr {

Layout layout(uint32_t major) noexcept {
    return major >= 3 ? Layout{672, 24, 0x24, 0x28, 0x2c, 0x34, 0x38, 0x3c, 0x40}
                      : Layout{672, 20, 0x14, 0x18, 0x1c, 0x30, 0x34, 0x38, 0x3c};
}

namespace {

constexpr uint32_t kBcms = 3;
constexpr uint32_t kIrqClear = 0x08;                  /* from kTcsBase */
constexpr uint32_t kCommit = 1u << 30, kValid = 1u << 29;
constexpr uint32_t kFullVote = 0x3fff;                /* the most: what another vote asked stays granted */
constexpr uint32_t kAcvOn = 1u << 3;
constexpr uint32_t kMsgId = 8u | 1u << 8 | 1u << 16;  /* 8 bytes, answer wanted, a write */
constexpr uint32_t kComplete = 1u << 16;
constexpr uint32_t kPollUs = 10, kPolls = 1000;       /* 10 ms */

struct Bcm {
    uint32_t name; /* up to four characters, the first in the low byte */
    uint32_t addr, unit, width, vcd;
    bool found;
};

constexpr uint32_t tag(const char *s) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4 && s[i]; ++i) v |= uint32_t(uint8_t(s[i])) << 8 * i;
    return v;
}

/* The database is reserved memory mapped as device memory: only aligned words are read. */
uint32_t word(const Env &e, uint32_t off) {
    const uint32_t low = e.db(e.ctx, off & ~3u), shift = 8 * (off & 3);
    return shift ? low >> shift | e.db(e.ctx, (off & ~3u) + 4) << (32 - shift) : low;
}
uint32_t half(const Env &e, uint32_t off) { return word(e, off) & 0xffffu; }

/* The database: version, magic, eight tables of 16 bytes {slave, entries at, aux data at, count, ...}, two words, then the
 * data both offsets count from. An entry: name[8], two priorities, address, aux length, aux offset. */
bool read_database(const Env &e, Bcm (&bcm)[kBcms]) {
    constexpr uint32_t kTable = 16, kData = 8 + 8 * kTable + 8, kEntry = 24;
    if (word(e, 4) != 0x0c0330dbu) return false;
    for (uint32_t t = 0; t < 8; ++t) {
        const uint32_t table = 8 + t * kTable;
        if (!half(e, table)) break;
        const uint32_t entries = kData + half(e, table + 2), aux = kData + half(e, table + 4);
        const uint32_t count = half(e, table + 6);
        for (uint32_t i = 0; i < count; ++i) {
            const uint32_t at = entries + i * kEntry;
            if (at > kDbSize - kEntry) break;
            const uint32_t name = word(e, at);
            if (word(e, at + 4)) continue; /* the names looked for end within four characters */
            for (Bcm &b : bcm) {
                if (b.found || b.name != name) continue;
                const uint32_t data = aux + half(e, at + 22);
                if (half(e, at + 20) < 8 || data > kDbSize - 12) continue;
                b.addr = word(e, at + 16);
                b.unit = word(e, data);
                b.width = half(e, data + 4);
                b.vcd = word(e, data + 4) >> 16 & 0xffu;
                b.found = true;
            }
        }
    }
    return true;
}

void say(const Env &e, const char *fmt, uint32_t a = 0, uint32_t b = 0) { e.log(fmt, a, b); }
uint32_t phys(uint32_t off) { return uint32_t(kRscPhys) + off; }

} // namespace

int run(const Env &e, int level) noexcept {
    if (level != 1 && level != 2) return kOff;
    Bcm bcm[kBcms] = {{tag("MC0"), 0, 0, 0, 0, false}, {tag("ACV"), 0, 0, 0, 0, false},
                      {tag("SH0"), 0, 0, 0, 0, false}};
    say(e, "[Q8B-DDR] reading the command database at 0x%08x, %u bytes\n", uint32_t(kDbPhys), kDbSize);
    if (!read_database(e, bcm)) {
        say(e, "[Q8B-DDR] no command database there: nothing done\n");
        return kNoDb;
    }
    static const char *const found[kBcms] = {"[Q8B-DDR] MC0 at 0x%x, VCD %u\n", "[Q8B-DDR] ACV at 0x%x, VCD %u\n",
                                             "[Q8B-DDR] SH0 at 0x%x, VCD %u\n"};
    for (uint32_t i = 0; i < kBcms; ++i) {
        if (!bcm[i].found || !bcm[i].addr) {
            say(e, "[Q8B-DDR] BCM %u of MC0, ACV, SH0 is not in the database: nothing done\n", i);
            return kNoBcm;
        }
        say(e, found[i], bcm[i].addr, bcm[i].vcd);
        say(e, "[Q8B-DDR]   unit %u, width %u\n", bcm[i].unit, bcm[i].width);
    }

    say(e, "[Q8B-DDR] reading RSC_DRV_ID 0x%08x and DRV_PRNT_CHLD_CONFIG 0x%08x\n", phys(0), phys(0x0c));
    const uint32_t id = e.rd(e.ctx, 0), config = e.rd(e.ctx, 0x0c);
    const Layout l = layout(id >> 16 & 0xffu);
    const uint32_t tcs_count = config >> 12 & 0x3fu; /* DRV 2's field */
    say(e, "[Q8B-DDR] controller version 0x%08x, %u TCS\n", id, tcs_count);
    if (tcs_count < kActiveTcs) return kBusy;
    int free_tcs = -1;
    for (uint32_t t = 0; t < tcs_count && t < 8; ++t) {
        const uint32_t base = kTcsBase + t * l.tcs_stride;
        say(e, "[Q8B-DDR] reading CONTROL 0x%08x, CMD_ENABLE 0x%08x\n", phys(base + l.control),
            phys(base + l.cmd_enable));
        const uint32_t control = e.rd(e.ctx, base + l.control), enable = e.rd(e.ctx, base + l.cmd_enable);
        say(e, "[Q8B-DDR] TCS %u: control 0x%08x", t, control);
        say(e, ", cmd enable 0x%08x\n", enable);
        if (free_tcs < 0 && t < kActiveTcs && !(control & (kTrigger | kAmcEnable)) && !enable) free_tcs = int(t);
    }
    if (level == 1) return kOk;
    if (free_tcs < 0) {
        say(e, "[Q8B-DDR] both active TCS are in use: nothing written\n");
        return kBusy;
    }

    /* by voltage and clock domain, the commit bit on the last of each */
    for (uint32_t i = 1; i < kBcms; ++i)
        for (uint32_t j = i; j && bcm[j].vcd < bcm[j - 1].vcd; --j) {
            const Bcm t = bcm[j];
            bcm[j] = bcm[j - 1], bcm[j - 1] = t;
        }
    uint32_t data[kBcms];
    for (uint32_t i = 0; i < kBcms; ++i) {
        const bool last = i + 1 == kBcms || bcm[i + 1].vcd != bcm[i].vcd;
        data[i] = (last ? kCommit : 0) | kValid | (bcm[i].name == tag("ACV") ? kAcvOn : kFullVote);
    }
    const uint32_t base = kTcsBase + uint32_t(free_tcs) * l.tcs_stride, control = base + l.control;
    for (uint32_t i = 0; i < kBcms; ++i) {
        const uint32_t at = base + i * l.cmd_stride;
        say(e, "[Q8B-DDR] will write 0x%08x = 0x%08x (CMD_MSGID)\n", phys(at + l.cmd_msgid), kMsgId);
        say(e, "[Q8B-DDR] will write 0x%08x = 0x%08x (CMD_ADDR)\n", phys(at + l.cmd_addr), bcm[i].addr);
        say(e, "[Q8B-DDR] will write 0x%08x = 0x%08x (CMD_DATA)\n", phys(at + l.cmd_data), data[i]);
    }
    say(e, "[Q8B-DDR] will write 0x%08x = 0x%x (CMD_ENABLE)\n", phys(base + l.cmd_enable), (1u << kBcms) - 1);
    say(e, "[Q8B-DDR] will write 0x%08x = 0x%08x, then with the trigger (CONTROL)\n", phys(control), kAmcEnable);
    say(e, "[Q8B-DDR] after completion 0 to CONTROL and CMD_ENABLE, 0x%x to IRQ_CLEAR 0x%08x\n",
        1u << free_tcs, phys(kTcsBase + kIrqClear));

    for (uint32_t i = 0; i < kBcms; ++i) {
        const uint32_t at = base + i * l.cmd_stride;
        e.wr(e.ctx, at + l.cmd_msgid, kMsgId);
        e.wr(e.ctx, at + l.cmd_addr, bcm[i].addr);
        e.wr(e.ctx, at + l.cmd_data, data[i]);
    }
    e.wr(e.ctx, base + l.cmd_enable, (1u << kBcms) - 1);
    e.wr(e.ctx, control, kAmcEnable);
    (void)e.rd(e.ctx, control);
    e.wr(e.ctx, control, kAmcEnable | kTrigger);

    const uint32_t last = base + l.cmd_status + (kBcms - 1) * l.cmd_stride;
    uint32_t polls = 0;
    while (!(e.rd(e.ctx, last) & kComplete)) {
        if (++polls == kPolls) { /* the request stays: taking it back half way is not known to be safe */
            say(e, "[Q8B-DDR] no completion within 10 ms, CMD_STATUS 0x%08x\n", e.rd(e.ctx, last));
            return kTimeout;
        }
        e.delay(e.ctx, kPollUs);
    }
    e.wr(e.ctx, control, kAmcEnable);
    e.wr(e.ctx, control, 0);
    e.wr(e.ctx, base + l.cmd_enable, 0);
    e.wr(e.ctx, kTcsBase + kIrqClear, 1u << free_tcs);
    say(e, "[Q8B-DDR] full vote for MC0, ACV and SH0 accepted on TCS %u\n", uint32_t(free_tcs));
    return kOk;
}

} // namespace malum::q8b_ddr
