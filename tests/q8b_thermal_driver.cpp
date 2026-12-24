/* Host scenarios for malum-kext/q8b_thermal: tsens decode and reads, the critical power-off guard, EPSS report. */
#include "q8b_thermal.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

using namespace malum::q8b_thermal;

#define CHECK(c)                                                                                                  \
    do {                                                                                                          \
        if (!(c)) {                                                                                               \
            std::printf("line %d: %s\n", __LINE__, #c);                                                           \
            return false;                                                                                         \
        }                                                                                                         \
    } while (0)

namespace {

constexpr uint32_t kValid = 1u << 21;

struct Fake {
    uint32_t ctrl[kNumBlocks]{};
    uint32_t status[kNumBlocks][16]{};
    /* optional scripted reads for one sensor: each read takes the next word */
    uint32_t script_block = ~0u, script_sensor = 0, script[3]{}, script_pos = 0;
    uint32_t epss[2][0x400]{};
    uint32_t reads = 0;
};
Fake g;
std::string g_log;

uint32_t rd(void *, Win w, uint32_t index, uint32_t off) {
    ++g.reads;
    switch (w) {
    case Win::Srot:
        return off == kSrotCtrl ? g.ctrl[index] : 0;
    case Win::Tm: {
        if (off < kTmStatus || (off - kTmStatus) / 4 >= 16) return 0;
        const uint32_t s = (off - kTmStatus) / 4;
        if (index == g.script_block && s == g.script_sensor) return g.script[g.script_pos++ % 3];
        return g.status[index][s];
    }
    case Win::Epss:
        return g.epss[index][off / 4];
    }
    return 0;
}

void log(const char *fmt, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    char buf[256];
    std::snprintf(buf, sizeof buf, fmt, a, b, c, d);
    g_log += buf;
    std::printf("log: %s", buf);
}

const Bus kBus{nullptr, rd, log};

uint32_t deg(int deci) { return (uint32_t(deci) & 0xfffu) | kValid; }

void reset_all_on(int deci) {
    g = Fake{};
    g_log.clear();
    for (uint32_t i = 0; i < kNumBlocks; ++i) {
        g.ctrl[i] = 1u | (0xffffu << 3) | (1u << 21);
        for (uint32_t s = 0; s < 16; ++s) g.status[i][s] = deg(deci);
    }
}

bool decoding() {
    CHECK(decode(0x000) == 0);
    CHECK(decode(0x1c2) == 450);
    CHECK(decode(0x1c2 | kValid) == 450);
    CHECK(decode(0xfff) == -1);
    CHECK(decode(0x800) == -2048);
    CHECK(decode(0x7ff) == 2047);
    CHECK(enabled_mask(0, 14) == 0);
    CHECK(enabled_mask(1u | (0xffffu << 3) | (1u << 21), 14) == 0x3fffu);
    CHECK(enabled_mask(1u | (0xffffu << 3), 14) == 0); /* raw ADC codes: not degrees */
    CHECK(enabled_mask((0xffffu << 3) | (1u << 21), 14) == 0); /* controller off */
    CHECK(enabled_mask(1u | (0x5u << 3) | (1u << 21), 16) == 0x5u);
    CHECK(crit_from_bootarg(0) == kCritDefault && crit_from_bootarg(-5) == kCritDefault);
    CHECK(crit_from_bootarg(50) == 500 && crit_from_bootarg(30) == kCritMin && crit_from_bootarg(120) == kCritMax);
    std::printf("PASS decoding\n");
    return true;
}

bool linux_read_rules() {
    reset_all_on(450);
    int t = 0;
    CHECK(read_sensor(kBus, 1, 3, t) && t == 450);
    g.script_block = 1, g.script_sensor = 3;
    g.script[0] = 300, g.script[1] = 300, g.script[2] = 310; /* none valid, first two agree */
    g.script_pos = 0;
    CHECK(read_sensor(kBus, 1, 3, t) && t == 300);
    g.script[0] = 290, g.script[1] = 300, g.script[2] = 300; /* last two agree */
    g.script_pos = 0;
    CHECK(read_sensor(kBus, 1, 3, t) && t == 300);
    g.script[0] = 1, g.script[1] = 2, g.script[2] = 3; /* nothing stable */
    g.script_pos = 0;
    CHECK(!read_sensor(kBus, 1, 3, t));
    g.script[0] = 5, g.script[1] = deg(-120), g.script[2] = 7; /* the valid one wins at once */
    g.script_pos = 0;
    CHECK(read_sensor(kBus, 1, 3, t) && t == -120 && g.script_pos == 2);
    std::printf("PASS linux_read_rules\n");
    return true;
}

bool cool_board_runs_on() {
    reset_all_on(450);
    Guard gd;
    CHECK(gd.start(kBus, kCritDefault) == 14 + 16 + 11 + 5);
    for (uint32_t i = 0; i < 2 * kReportEvery; ++i) CHECK(gd.poll() == Action::None);
    CHECK(gd.hottest() == 450);
    CHECK(g_log.find("hottest 45.0 C") != std::string::npos);
    std::printf("PASS cool_board_runs_on\n");
    return true;
}

bool critical_twice_powers_off() {
    reset_all_on(500);
    Guard gd;
    CHECK(gd.start(kBus, kCritDefault) > 0);
    g.status[2][3] = deg(1060);
    CHECK(gd.poll() == Action::None); /* one poll could be a glitch */
    g.status[2][3] = deg(1040);
    CHECK(gd.poll() == Action::None); /* back under: the count starts over */
    g.status[2][3] = deg(1050);
    CHECK(gd.poll() == Action::None);
    CHECK(gd.poll() == Action::PowerOff); /* exactly the limit counts */
    CHECK(g_log.find("tsens2 sensor 3 at 105.0 C") != std::string::npos);
    CHECK(g_log.find("powering off") != std::string::npos);
    std::printf("PASS critical_twice_powers_off\n");
    return true;
}

bool lowered_limit_from_bootarg() {
    reset_all_on(520);
    Guard gd;
    CHECK(gd.start(kBus, crit_from_bootarg(50)) > 0);
    CHECK(g_log.find("critical limit 50.0 C") != std::string::npos);
    CHECK(gd.poll() == Action::None && gd.poll() == Action::PowerOff);
    std::printf("PASS lowered_limit_from_bootarg\n");
    return true;
}

bool implausible_reads_never_shut_down() {
    reset_all_on(450);
    Guard gd;
    CHECK(gd.start(kBus, kCritDefault) > 0);
    g.status[0][5] = deg(1600);  /* beyond any real die temperature */
    g.status[1][2] = deg(-1000); /* and below */
    for (int i = 0; i < 5; ++i) CHECK(gd.poll() == Action::None);
    CHECK(gd.hottest() == 450);
    const size_t first = g_log.find("implausible");
    CHECK(first != std::string::npos && g_log.find("implausible", first + 1) == std::string::npos); /* once */
    std::printf("PASS implausible_reads_never_shut_down\n");
    return true;
}

bool warning_with_hysteresis() {
    reset_all_on(850);
    Guard gd;
    CHECK(gd.start(kBus, kCritDefault) > 0);
    g.status[3][1] = deg(960);
    CHECK(gd.poll() == Action::None && gd.poll() == Action::None);
    size_t n = 0;
    for (size_t p = g_log.find("hot:"); p != std::string::npos; p = g_log.find("hot:", p + 1)) ++n;
    CHECK(n == 1);
    g.status[3][1] = deg(920); /* under the warning, inside the hysteresis: no new line when it rises again */
    CHECK(gd.poll() == Action::None);
    g.status[3][1] = deg(955);
    CHECK(gd.poll() == Action::None);
    n = 0;
    for (size_t p = g_log.find("hot:"); p != std::string::npos; p = g_log.find("hot:", p + 1)) ++n;
    CHECK(n == 1);
    g.status[3][1] = deg(890); /* below warn - hysteresis: re-armed */
    CHECK(gd.poll() == Action::None);
    g.status[3][1] = deg(951);
    CHECK(gd.poll() == Action::None);
    n = 0;
    for (size_t p = g_log.find("hot:"); p != std::string::npos; p = g_log.find("hot:", p + 1)) ++n;
    CHECK(n == 2);
    std::printf("PASS warning_with_hysteresis\n");
    return true;
}

bool firmware_left_sensors_off() {
    reset_all_on(450);
    for (uint32_t i = 0; i < kNumBlocks; ++i) g.ctrl[i] = 0;
    g.ctrl[2] = 1u | (0xffffu << 3); /* on, but raw codes */
    Guard gd;
    CHECK(gd.start(kBus, kCritDefault) == 0);
    CHECK(g_log.find("NO thermal protection") != std::string::npos);
    CHECK(g_log.find("tsens2: ctrl 0x") != std::string::npos);
    const uint32_t reads = g.reads;
    CHECK(gd.poll() == Action::None && g.reads == reads); /* nothing to read */
    /* one controller on: only its sensors are read */
    reset_all_on(450);
    g.ctrl[0] = g.ctrl[1] = g.ctrl[3] = 0;
    g.status[0][0] = deg(1200); /* not watched */
    CHECK(gd.start(kBus, kCritDefault) == 11);
    CHECK(gd.poll() == Action::None && gd.poll() == Action::None);
    std::printf("PASS firmware_left_sensors_off\n");
    return true;
}

bool gpu_hot_flag() {
    reset_all_on(500);
    Guard gd;
    CHECK(gd.start(kBus, kCritDefault) > 0);
    g.status[0][2] = deg(900); /* a CPU sensor: not the GPU */
    CHECK(gd.poll() == Action::None && !gd.gpu_hot());
    g.status[3][4] = deg(850); /* gpuss-7 = tsens3 sensor 4 */
    CHECK(gd.poll() == Action::None && gd.gpu_hot());
    CHECK(g_log.find("GPU at 85.0 C (tsens3 sensor 4): submissions throttled") != std::string::npos);
    g.status[3][4] = deg(810); /* inside the hysteresis */
    CHECK(gd.poll() == Action::None && gd.gpu_hot());
    g.status[3][4] = deg(500);
    g.status[2][1] = deg(799); /* gpuss-0 = tsens2 sensor 1, the hottest GPU sensor now */
    CHECK(gd.poll() == Action::None && !gd.gpu_hot());
    CHECK(g_log.find("GPU at 79.9 C: throttle off") != std::string::npos);
    g.status[2][5] = deg(880); /* tsens2 sensor 5 is not a GPU zone */
    CHECK(gd.poll() == Action::None && !gd.gpu_hot());
    std::printf("PASS gpu_hot_flag\n");
    return true;
}

bool epss_report() {
    reset_all_on(450);
    /* domain 1: LUT 300 MHz (alternate), 403.2, 595.2, ..., 2496 MHz, then the end marker (a repeat) */
    const uint32_t lvals[] = {0, 21, 31, 50, 75, 100, 130, 130};
    for (uint32_t i = 0; i < 8; ++i) g.epss[1][kEpssLut / 4 + i] = (i == 0 ? 0u : (1u << 30)) | (1u << 16) | lvals[i];
    g.epss[1][kEpssEnable / 4] = 1;
    g.epss[1][kEpssDomainState / 4] = 130;
    g.epss[1][kEpssPerfState / 4] = 4;
    const Domain d = read_domain(kBus, 1);
    CHECK(d.enabled && d.running_khz == 130u * kXoKhz && d.perf_index == 4);
    CHECK(d.levels == 7 && d.max_khz == 130u * kXoKhz && d.index_khz == 75u * kXoKhz);
    const Domain z = read_domain(kBus, 0); /* nothing there */
    CHECK(!z.enabled && z.running_khz == 0);
    report_cpu(kBus);
    CHECK(g_log.find("[Q8B-CPU] domain 1 (X1C): enabled 1, running 2496 MHz, perf index 4 (1440 MHz), 7 levels "
                     "up to 2496 MHz") != std::string::npos);
    std::printf("PASS epss_report\n");
    return true;
}

bool complete_only_with_every_sensor() {
    g = Fake{};
    for (uint32_t i = 0; i < kNumBlocks; ++i) {
        g.ctrl[i] = 1u | (1u << 21) | (((1u << kBlocks[i].sensors) - 1u) << 3);
        for (uint32_t k = 0; k < 16; ++k) g.status[i][k] = deg(400);
    }
    Guard guard;
    CHECK(guard.start(kBus, kCritDefault) == 46);
    CHECK(!guard.complete()); /* nothing polled yet */
    guard.poll();
    CHECK(guard.complete());
    g.script_block = 1, g.script_sensor = 2, g.script_pos = 0;
    g.script[0] = 1, g.script[1] = 2, g.script[2] = 3; /* never valid, never stable */
    guard.poll();
    CHECK(!guard.complete());
    g.script_block = ~0u;
    g.status[0][0] = deg(1600); /* implausible */
    guard.poll();
    CHECK(!guard.complete());
    g.status[0][0] = deg(400);
    guard.poll();
    CHECK(guard.complete());
    g.ctrl[3] = 0; /* a controller the firmware left off */
    CHECK(guard.start(kBus, kCritDefault) == 41);
    guard.poll();
    CHECK(!guard.complete());
    std::printf("PASS complete_only_with_every_sensor\n");
    return true;
}

} // namespace

int main() {
    const bool ok = decoding() && linux_read_rules() && cool_board_runs_on() && critical_twice_powers_off() &&
                    lowered_limit_from_bootarg() && implausible_reads_never_shut_down() &&
                    warning_with_hysteresis() && firmware_left_sensors_off() && gpu_hot_flag() &&
                    epss_report() && complete_only_with_every_sensor();
    std::printf(ok ? "q8b_thermal PASS\n" : "q8b_thermal FAIL\n");
    return ok ? 0 : 1;
}
