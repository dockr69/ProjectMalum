/* Samples every CPU's idle time and feeds the governor, on a thread of its own; see q8b_cpufreq.hpp. */
#include "q8b_cpufreq_kext.hpp"
#include "q8b_cpufreq.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_cpufreq_kext {

namespace {

using namespace malum::q8b_cpufreq;

constexpr int kProcessorCpuLoadInfo = 2;
constexpr uint32_t kCpuStateIdle = 2;
constexpr uint32_t kFirstReport = 10000u / kSampleMs, kReportEvery = 300000u / kSampleMs;

const MmioRegion *g_epss;
Governor g_gov;

uint32_t rd(void *, uint32_t domain, uint32_t off) { return g_epss[domain].rd32(off); }
void wr(void *, uint32_t domain, uint32_t off, uint32_t value) { g_epss[domain].wr32(off, value); }

uint64_t now_ns() noexcept {
    uint64_t t = 0, ns = 0;
    kpi_clock_get_uptime(&t);
    kpi_absolutetime_to_nanoseconds(t, &ns);
    return ns;
}

bool idle_ticks(uint32_t cpu, uint32_t &out) noexcept {
    void *proc = kpi_cpu_to_processor(static_cast<int>(cpu)), *host = nullptr;
    int info[4]{};
    uint32_t count = 4;
    if (!proc || kpi_processor_info(proc, kProcessorCpuLoadInfo, &host, info, &count) != 0 || count < 4u) return false;
    out = static_cast<uint32_t>(info[kCpuStateIdle]);
    return true;
}

void run(void *) noexcept {
    const uint64_t tick_ns = 1000000000ull / static_cast<uint64_t>(kpi_hz);
    uint32_t prev[kCpus]{};
    for (uint32_t c = 0; c < kCpus; ++c) (void)idle_ticks(c, prev[c]);
    uint64_t last = now_ns();
    for (uint32_t n = 1;; ++n) {
        kpi_IOSleep(kSampleMs);
        const uint64_t now = now_ns();
        uint32_t load[kCpus]{};
        for (uint32_t c = 0; c < kCpus; ++c) {
            uint32_t idle = 0;
            if (!idle_ticks(c, idle)) continue; /* a CPU that is not running has no load */
            load[c] = dvfs::load_permille(prev[c], idle, tick_ns, now - last);
            prev[c] = idle;
        }
        last = now;
        g_gov.sample(load);
        if (n == kFirstReport || n % kReportEvery == 0u)
            klog("[Q8B-CPU] clocks: A78C asked %u runs %u MHz, X1C asked %u runs %u MHz, %u changes\n",
                 g_gov.requested_mhz(0), g_gov.running_mhz(0), g_gov.requested_mhz(1), g_gov.running_mhz(1),
                 g_gov.changes());
    }
}

} // namespace

void start(const MmioRegion (&epss)[2]) noexcept {
    int on = 1;
    (void)kpi_PE_parse_boot_argn("malum_cpufreq", &on, sizeof(on));
    if (on == 0 || kpi_hz <= 0 || kpi_hz > 10000) {
        klog("[Q8B-CPU] clock governor off: the clocks stay as the firmware left them\n");
        return;
    }
    g_epss = epss;
    if (!g_gov.start({nullptr, rd, wr})) {
        klog("[Q8B-CPU] clock governor off: a frequency table is not usable\n");
        return;
    }
    if (kpi_IOCreateThread(run, nullptr) == nullptr) return; /* stays at the top */
    klog("[Q8B-CPU] clock governor on: from %u (A78C) and %u MHz (X1C) up to the top\n", g_gov.floor_mhz(0),
         g_gov.floor_mhz(1));
}

} // namespace malum::q8b_cpufreq_kext
