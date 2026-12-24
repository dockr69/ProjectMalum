/* Q8B thermal guard in the kernel: maps the tsens and EPSS windows, logs the CPU clock state once, then polls the
 * temperatures every second on a thread of its own. At the critical limit it asks PSCI for SYSTEM_OFF (the EL2
 * stub passes 0x84000008 on to the firmware) and retries every poll if that returns.
 * While the GPU zones are hot (85 C, off under 80 C) gpu_hot() is true and the GPU service delays each submission.
 * Each poll also sets the fan speed (q8b_fan_kext.cpp).
 * Boot-args: malum_thermal=0 turns it off; malum_thermal_crit=<C> lowers the limit (40..105, to test the path).
 */
#include "q8b_cpufreq_kext.hpp"
#include "q8b_fan_kext.hpp"
#include "q8b_thermal.hpp"
#include "q8b_thermal_kext.hpp"
#include "shutdown_q8b.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_thermal_kext {

namespace {

using namespace malum::q8b_thermal;

struct Maps {
    MmioRegion tm[kNumBlocks], srot[kNumBlocks], epss[2];
};
Maps g_maps;
Guard g_guard;
int g_crit = kCritDefault;
bool g_started = false;
bool g_gpu_hot = false; /* written by the guard's thread, read by the GPU service */

uint32_t rd(void *, Win w, uint32_t index, uint32_t off) {
    const MmioRegion *r = nullptr;
    uint32_t size = 0;
    if (w == Win::Tm && index < kNumBlocks) r = &g_maps.tm[index], size = kTmSize;
    if (w == Win::Srot && index < kNumBlocks) r = &g_maps.srot[index], size = kSrotSize;
    if (w == Win::Epss && index < 2) r = &g_maps.epss[index], size = kEpssSize;
    if (!r || !r->valid() || off > size - 4 || (off & 3u)) return 0;
    return r->rd32(off);
}

void log(const char *fmt, uint32_t a, uint32_t b, uint32_t c, uint32_t d) { klog(fmt, a, b, c, d); }

const Bus kBus{nullptr, rd, log};

uint64_t psci_system_off() noexcept {
    register uint64_t x0 __asm__("x0") = 0x84000008ull;
    register uint64_t x1 __asm__("x1") = 0, x2 __asm__("x2") = 0, x3 __asm__("x3") = 0;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3) : : "memory");
    return x0; /* only on failure */
}

void run(void *) noexcept {
    q8b_fan_kext::start(g_crit); /* here, not in start(): boot does not wait for the SPMI arbiter */
    for (;;) {
        const Action a = g_guard.poll();
        q8b_fan_kext::poll(g_guard.complete(), g_guard.hottest());
        __atomic_store_n(&g_gpu_hot, g_guard.gpu_hot(), __ATOMIC_RELAXED);
        if (a == Action::PowerOff) {
            shutdown_q8b::quiesce_all("thermal power-off"); /* once: the NVMe write cache to flash first */
            const uint64_t rc = psci_system_off();
            klog("[Q8B-THERMAL] PSCI SYSTEM_OFF returned 0x%llx: still running, trying again\n",
                 static_cast<unsigned long long>(rc));
        }
        kpi_IOSleep(1000u);
    }
}

} // namespace

bool gpu_hot() noexcept { return __atomic_load_n(&g_gpu_hot, __ATOMIC_RELAXED); }

bool start() noexcept {
    if (g_started) return true;
    g_started = true;
    int on = 1, crit = 0;
    (void)kpi_PE_parse_boot_argn("malum_thermal", &on, sizeof(on));
    (void)kpi_PE_parse_boot_argn("malum_thermal_crit", &crit, sizeof(crit));
    if (on == 0) {
        klog("[Q8B-THERMAL] off (malum_thermal=0): no thermal protection from this driver\n");
        return false;
    }
    for (uint32_t i = 0; i < kNumBlocks; ++i)
        if (!g_maps.tm[i].map(kBlocks[i].tm, kTmSize) || !g_maps.srot[i].map(kBlocks[i].srot, kSrotSize))
            klog("[Q8B-THERMAL] mapping tsens%u failed: its sensors are not watched\n", i);
    for (uint32_t i = 0; i < 2; ++i)
        if (!g_maps.epss[i].map(kEpss[i], kEpssSize)) klog("[Q8B-CPU] mapping EPSS domain %u failed\n", i);
    report_cpu(kBus);
    g_crit = crit_from_bootarg(crit);
    if (g_guard.start(kBus, g_crit) == 0u) return false;
    if (kpi_IOCreateThread(run, nullptr) == nullptr) return false;
    if (g_maps.epss[0].valid() && g_maps.epss[1].valid()) q8b_cpufreq_kext::start(g_maps.epss);
    return true;
}

} // namespace malum::q8b_thermal_kext
