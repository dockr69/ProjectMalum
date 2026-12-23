/* Host scenarios for malum-kext/q8b_fan: the curve, and the PMIC takeover against a fake SPMI arbiter. */
#include "q8b_fan.hpp"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

using namespace malum::q8b_fan;

#define CHECK(c)                                                                                             \
    do {                                                                                                     \
        if (!(c)) {                                                                                          \
            std::printf("line %d: %s\n", __LINE__, #c);                                                      \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

constexpr uint32_t kLpgApid = 7, kGpioApid = 9;

struct Fake {
    uint32_t version = 0x50010000, owner = 0, table_count = 16;
    bool mapped_lpg = true, mapped_gpio = true, open_ok = true;
    std::map<uint32_t, uint8_t> pmic; /* register address (sid 2) -> value */
    uint32_t fail_status = 0;         /* status word for writes (0: success) */
    bool never_done = false;
    uint32_t opened = ~0u, rdata = 0, wdata = 0, wstatus = 0;
    std::vector<std::pair<uint32_t, uint32_t>> writes; /* PMIC address, byte */
    uint32_t mmio_writes_outside = 0;
} g;
std::string g_log;

uint32_t map_word(uint32_t sid, uint32_t base) {
    return ((sid << 8) | (base >> 8)) << 8;
}

uint32_t rd(void *, Win w, uint32_t off) {
    switch (w) {
    case Win::Core:
        if (off == 0) return g.version;
        if (off == 4) return g.table_count;
        if (off == 0x900 + 4 * 3) return map_word(0, 0xeb00); /* same peripheral on another PMIC */
        if (off == 0x900 + 4 * kLpgApid) return g.mapped_lpg ? map_word(kSid, kLpgBase) : 0;
        if (off == 0x900 + 4 * kGpioApid) return g.mapped_gpio ? map_word(kSid, kGpio8Base) : 0;
        return 0;
    case Win::Cnfg:
        return off == 0x700 + 4 * kLpgApid ? g.owner : 2;
    case Win::Obs:
        if ((off & 0x7f) == 0x08) return g.never_done ? 0 : 1;
        return (off & 0x7f) == 0x18 ? g.rdata : 0;
    case Win::Chnl:
        return off == 0x08 ? g.wstatus : 0;
    }
    return 0;
}

void wr(void *, Win w, uint32_t off, uint32_t val) {
    const uint32_t reg = (val >> 4) & 0xff, bytes = (val & 7) + 1;
    if (w == Win::Obs && (off & 0x7f) == 0) {
        const uint32_t apid = off / 0x80;
        const uint32_t base = apid == kLpgApid ? kLpgBase : kGpio8Base;
        if ((val >> 27) == 1) g.rdata = g.pmic[base + reg];
        return;
    }
    if (w == Win::Chnl && off == 0x10) {
        g.wdata = val;
        return;
    }
    if (w == Win::Chnl && off == 0 && g.opened == kLpgApid && (val >> 27) == 0) {
        g.wstatus = g.never_done ? 0 : g.fail_status ? g.fail_status : 1;
        if (g.wstatus == 1)
            for (uint32_t i = 0; i < bytes; ++i) {
                g.pmic[kLpgBase + reg + i] = uint8_t(g.wdata >> (8 * i));
                g.writes.push_back({kLpgBase + reg + i, (g.wdata >> (8 * i)) & 0xff});
            }
        return;
    }
    ++g.mmio_writes_outside;
}

bool open_channel(void *, uint32_t apid) {
    g.opened = apid;
    return g.open_ok;
}
void delay_us(void *, uint32_t) {}
void log(const char *fmt, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    char buf[256];
    std::snprintf(buf, sizeof buf, fmt, a, b, c, d);
    g_log += buf;
    std::printf("log: %s", buf);
}

const Bus kBus{nullptr, rd, wr, open_channel, delay_us, log};

/* a board as the firmware leaves it: PWM channel present and off, GPIO8 = output, source func1, enabled */
void reset(uint8_t subtype = 0x0b) {
    g = Fake{};
    g_log.clear();
    g.pmic[kLpgBase + 0x05] = subtype;
    g.pmic[kGpio8Base + 0x05] = 0x10;
    g.pmic[kGpio8Base + 0x40] = 0x01;
    g.pmic[kGpio8Base + 0x44] = 0x02;
    g.pmic[kGpio8Base + 0x46] = 0x80;
}

size_t lines() {
    size_t n = 0;
    for (char c : g_log)
        n += c == '\n';
    return n;
}

bool curve_has_minimum_and_hysteresis() {
    Policy p;
    p.start(1050, 0);
    for (uint32_t i = 0; i < kSpinUpPolls; ++i)
        CHECK(p.step(true, 300) == 100);
    CHECK(p.step(true, 300) == 30);
    CHECK(p.step(true, -200) == 30);
    CHECK(p.step(true, 499) == 30);
    CHECK(p.step(true, 500) == 45);
    CHECK(p.step(true, 451) == 45);
    CHECK(p.step(true, 449) == 30);
    CHECK(p.step(true, 720) == 80); /* several steps at once */
    CHECK(p.step(true, 660) == 80);
    CHECK(p.step(true, 560) == 60);
    CHECK(p.step(true, 800) == 100);
    CHECK(p.step(true, 300) == 30);
    return true;
}

bool full_speed_without_sensors_or_at_critical() {
    Policy p;
    p.start(450, 0);
    for (uint32_t i = 0; i < kSpinUpPolls; ++i)
        p.step(true, 300);
    CHECK(p.step(false, 300) == 100);
    CHECK(p.step(true, 300) == 30);
    CHECK(p.step(true, 450) == 100);
    p.start(1050, 50);
    for (uint32_t i = 0; i < kSpinUpPolls; ++i)
        p.step(true, 300);
    CHECK(p.step(true, 900) == 50);
    CHECK(p.step(false, 300) == 100);
    CHECK(p.step(true, 1050) == 100);
    p.start(1050, 1);
    for (uint32_t i = 0; i < kSpinUpPolls; ++i)
        p.step(true, 300);
    CHECK(p.step(true, 300) == kMinPct);
    p.start(1050, 4000);
    for (uint32_t i = 0; i < kSpinUpPolls; ++i)
        p.step(true, 300);
    CHECK(p.step(true, 300) == 100);
    return true;
}

bool pwm_is_inverted() {
    CHECK(pwm_value(100, 63) == 0);
    CHECK(pwm_value(0, 63) == 63);
    CHECK(pwm_value(30, 63) == 44);
    CHECK(pwm_value(30, 255) == 179);
    CHECK(pwm_value(200, 63) == 0);
    return true;
}

bool takes_over_at_full_speed() {
    reset();
    Channel c;
    CHECK(c.take_over(kBus, true));
    CHECK(c.active() && g.opened == kLpgApid && g.mmio_writes_outside == 0);
    CHECK(g.pmic[kLpgBase + 0x41] == 0x03); /* 19.2 MHz, 6 bit */
    CHECK(g.pmic[kLpgBase + 0x42] == 0x61); /* pre-divider 6, exponent 1: 39.4 us */
    CHECK(g.pmic[kLpgBase + 0x44] == 0 && g.pmic[kLpgBase + 0x45] == 0);
    CHECK(g.pmic[kLpgBase + 0x46] == 0xa4);
    CHECK(g.writes.back().first == kLpgBase + 0x47);
    for (auto &w : g.writes)
        CHECK((w.first >> 8) == (kLpgBase >> 8));
    const size_t n = g.writes.size();
    CHECK(c.set_speed(30));
    CHECK(g.pmic[kLpgBase + 0x44] == 44 && g.writes.size() == n + 3);
    CHECK(c.set_speed(30));
    CHECK(g.writes.size() == n + 3);
    c.release();
    CHECK(g.pmic[kLpgBase + 0x44] == 0 && !c.active());
    const size_t after = g.writes.size();
    CHECK(!c.set_speed(30) && g.writes.size() == after);
    return true;
}

bool hi_res_channel_uses_eight_bits() {
    reset(0x0c);
    Channel c;
    CHECK(c.take_over(kBus, true));
    CHECK(g.pmic[kLpgBase + 0x41] == 0x03 && g.pmic[kLpgBase + 0x42] == 0x20);
    CHECK(c.set_speed(30));
    CHECK(g.pmic[kLpgBase + 0x44] == 179);
    return true;
}

bool leaves_hardware_alone(const char *what, void (*spoil)(), bool adsp_off = true) {
    reset();
    spoil();
    Channel c;
    const bool taken = c.take_over(kBus, adsp_off);
    if (taken || c.active() || c.set_speed(50) || !g.writes.empty() || g.mmio_writes_outside ||
        lines() != 1) {
        std::printf("not left alone: %s\n", what);
        return false;
    }
    return true;
}

bool refuses_anything_unexpected() {
    CHECK(leaves_hardware_alone("adsp", [] {}, false));
    CHECK(leaves_hardware_alone("version", [] { g.version = 0x70000000; }));
    CHECK(leaves_hardware_alone("old version", [] { g.version = 0x30000000; }));
    CHECK(leaves_hardware_alone("table size", [] { g.table_count = 0; }));
    CHECK(leaves_hardware_alone("no lpg", [] { g.mapped_lpg = false; }));
    CHECK(leaves_hardware_alone("no gpio", [] { g.mapped_gpio = false; }));
    CHECK(leaves_hardware_alone("owner", [] { g.owner = 2; }));
    CHECK(leaves_hardware_alone("read timeout", [] { g.never_done = true; }));
    CHECK(leaves_hardware_alone("subtype", [] { g.pmic[kLpgBase + 0x05] = 0x02; }));
    CHECK(leaves_hardware_alone("gpio subtype", [] { g.pmic[kGpio8Base + 0x05] = 0; }));
    CHECK(leaves_hardware_alone("gpio input", [] { g.pmic[kGpio8Base + 0x40] = 0; }));
    CHECK(leaves_hardware_alone("gpio source", [] { g.pmic[kGpio8Base + 0x44] = 0; }));
    CHECK(leaves_hardware_alone("gpio inverted", [] { g.pmic[kGpio8Base + 0x44] = 0x82; }));
    CHECK(leaves_hardware_alone("gpio off", [] { g.pmic[kGpio8Base + 0x46] = 0; }));
    CHECK(leaves_hardware_alone("mapping", [] { g.open_ok = false; }));
    return true;
}

bool gives_up_on_a_failed_write() {
    reset();
    g.fail_status = 1 | 4; /* done, denied */
    Channel c;
    CHECK(!c.take_over(kBus, true));
    CHECK(!c.active() && g.writes.empty());
    reset();
    Channel d;
    CHECK(d.take_over(kBus, true));
    g.never_done = true;
    CHECK(!d.set_speed(30) && !d.active());
    return true;
}

} // namespace

int main() {
    struct {
        const char *name;
        bool (*fn)();
    } tests[] = {
        {"curve_has_minimum_and_hysteresis", curve_has_minimum_and_hysteresis},
        {"full_speed_without_sensors_or_at_critical", full_speed_without_sensors_or_at_critical},
        {"pwm_is_inverted", pwm_is_inverted},
        {"takes_over_at_full_speed", takes_over_at_full_speed},
        {"hi_res_channel_uses_eight_bits", hi_res_channel_uses_eight_bits},
        {"refuses_anything_unexpected", refuses_anything_unexpected},
        {"gives_up_on_a_failed_write", gives_up_on_a_failed_write},
    };
    for (auto &t : tests) {
        if (!t.fn()) {
            std::printf("FAIL %s\n", t.name);
            return 1;
        }
        std::printf("PASS %s\n", t.name);
    }
    std::printf("q8b_fan PASS\n");
    return 0;
}
