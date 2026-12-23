/* DSP liveness probe (q8b_adsp_probe.hpp). Maps SMEM (reserved memory the loader keeps out of the managed range,
 * gate G5) and polls the SMP2P "ready" bit of the ADSP and CDSP for up to 10 s, logging every change. Read-only:
 * nothing in SMEM or any register is written. */
#include "q8b_adsp_probe.hpp"
#include "q8b_smem.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_adsp_probe {

namespace {

using namespace malum::q8b_smem;

MmioRegion g_smem;

uint32_t rd(void *, uint32_t off) { return g_smem.rd32(off); }

constexpr uint32_t kPollMs = 500, kPolls = 20;

void report(const DspSpec &d, const Dsp &s, uint32_t ms) {
    klog("[Q8B-ADSP] %s at %u ms: %s (slave-kernel 0x%08x%s%s)\n", d.name, ms, state_name(s.state), s.value,
         (s.value & kBitReady) ? " ready" : "", (s.value & kBitHandover) ? " handover" : "");
}

} // namespace

void run_if_requested() noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_adsp_probe", &on, sizeof(on)) || on != 1) return;
    if (!g_smem.map(kPhys, kSize)) {
        klog("[Q8B-ADSP] mapping SMEM failed: probe skipped\n");
        return;
    }
    const Mem m{nullptr, kSize, rd};
    Part p{};
    if (find_partition(m, kAdsp.host, p))
        klog("[Q8B-ADSP] SMEM partition for adsp at +0x%x size 0x%x%s\n", p.base, p.size, p.global ? " (global)" : "");
    const DspSpec dsps[] = {kAdsp, kCdsp};
    Dsp last[2] = {{State::kNoTable, 0xffffffffu, false}, {State::kNoTable, 0xffffffffu, false}};
    for (uint32_t i = 0; i <= kPolls; ++i) {
        bool all_done = true;
        for (uint32_t k = 0; k < 2; ++k) {
            const Dsp s = probe(m, dsps[k]);
            if (s.state != last[k].state || s.value != last[k].value) report(dsps[k], s, i * kPollMs);
            last[k] = s;
            all_done &= s.state == State::kReady || s.state == State::kFatal;
        }
        if (all_done) break;
        if (i < kPolls) kpi_IOSleep(kPollMs);
    }
    klog("[Q8B-ADSP] probe done: adsp %s, cdsp %s\n", last[0].state == State::kReady ? "alive" : "NOT up",
         last[1].state == State::kReady ? "alive" : "not up");
}

} // namespace malum::q8b_adsp_probe
