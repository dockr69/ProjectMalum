/* Q8B fan in the kernel: MMIO glue for q8b_fan.hpp. Boot-args: malum_fan=0 leaves the PWM channel alone (the fan
 * keeps what the firmware set); malum_fan_pct=<30..100> holds that speed. An unreadable sensor and the critical
 * temperature mean full speed in both cases. Needs the thermal guard (malum_thermal=0 also leaves the fan alone).
 */
#include "q8b_fan_kext.hpp"
#include "q8b_fan.hpp"
#include "q8b_smem.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_fan_kext {

namespace {

using namespace malum::q8b_fan;

struct Maps {
    MmioRegion core, cnfg, obs, chnl, smem;
};
Maps g_maps;
Channel g_channel;
Policy g_policy;
uint32_t g_reported = 0;
bool g_lock = false; /* the thermal thread and the quiesce at halt both write the channel */

struct Lock {
    Lock() noexcept {
        while (__atomic_test_and_set(&g_lock, __ATOMIC_ACQUIRE))
            kpi_IODelay(10);
    }
    ~Lock() { __atomic_clear(&g_lock, __ATOMIC_RELEASE); }
};

const MmioRegion *region(Win w, uint32_t off) noexcept {
    const MmioRegion *r = nullptr;
    uint32_t size = 0;
    if (w == Win::Core) r = &g_maps.core, size = kCoreSize;
    if (w == Win::Cnfg) r = &g_maps.cnfg, size = kCnfgSize;
    if (w == Win::Obs) r = &g_maps.obs, size = kObsSize;
    if (w == Win::Chnl) r = &g_maps.chnl, size = kChnlSize;
    return r && r->valid() && off <= size - 4 && (off & 3u) == 0 ? r : nullptr;
}

uint32_t rd(void *, Win w, uint32_t off) {
    const MmioRegion *r = region(w, off);
    return r ? r->rd32(off) : 0;
}

void wr(void *, Win w, uint32_t off, uint32_t val) {
    /* core and cnfg are only read */
    if (w != Win::Obs && w != Win::Chnl) return;
    const MmioRegion *r = region(w, off);
    if (r) r->wr32(off, val);
}

bool open_channel(void *, uint32_t apid) {
    return apid < kMaxApid && g_maps.chnl.map(kChnlPhys + uint64_t(apid) * kChnlStride, kChnlSize);
}

void delay_us(void *, uint32_t us) {
    kpi_IODelay(us);
}

void log(const char *fmt, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    klog(fmt, a, b, c, d);
}

const Bus kBus{nullptr, rd, wr, open_channel, delay_us, log};

uint32_t rd_smem(void *, uint32_t off) {
    return g_maps.smem.rd32(off);
}

/* "no SMP2P item": the boot firmware made the ADSP's SMEM partition, and the ADSP never wrote into it. Any other
 * answer, including a failed lookup, counts as "the ADSP may be running". */
bool adsp_not_booted() noexcept {
    if (!g_maps.smem.valid()) return false;
    const q8b_smem::Mem m{nullptr, q8b_smem::kSize, rd_smem};
    return q8b_smem::probe(m, q8b_smem::kAdsp).state == q8b_smem::State::kNoItem;
}

} // namespace

void start(int crit_deci) noexcept {
    int on = 1, pct = 0;
    (void)kpi_PE_parse_boot_argn("malum_fan", &on, sizeof(on));
    (void)kpi_PE_parse_boot_argn("malum_fan_pct", &pct, sizeof(pct));
    if (on == 0) {
        klog("[Q8B-FAN] off (malum_fan=0): the fan keeps what the firmware set\n");
        return;
    }
    if (!g_maps.core.map(kCorePhys, kCoreSize) || !g_maps.cnfg.map(kCnfgPhys, kCnfgSize) ||
        !g_maps.obs.map(kObsPhys, kObsSize) || !g_maps.smem.map(q8b_smem::kPhys, q8b_smem::kSize)) {
        klog("[Q8B-FAN] mapping the SPMI arbiter or SMEM failed: left alone\n");
        return;
    }
    const Lock lock;
    g_policy.start(crit_deci, pct > 0 ? static_cast<uint32_t>(pct) : 0u);
    g_reported = kFullPct;
    (void)g_channel.take_over(kBus, adsp_not_booted());
}

void poll(bool sensors_ok, int hottest_deci) noexcept {
    const Lock lock;
    if (!g_channel.active()) return;
    if (!adsp_not_booted()) {
        klog("[Q8B-FAN] the ADSP came up: full speed, then the fan is its business\n");
        g_channel.release();
        return;
    }
    const uint32_t pct = g_policy.step(sensors_ok, hottest_deci);
    if (!g_channel.set_speed(pct) || pct == g_reported) return;
    g_reported = pct;
    if (sensors_ok)
        klog("[Q8B-FAN] %u%% at %d C\n", pct, hottest_deci / 10);
    else
        klog("[Q8B-FAN] %u%%: a temperature sensor cannot be read\n", pct);
}

void release() noexcept {
    const Lock lock;
    g_channel.release();
}

} // namespace malum::q8b_fan_kext
