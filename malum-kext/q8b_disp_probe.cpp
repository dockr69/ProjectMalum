/* Display probe in the kernel (q8b_regdump.hpp): boot-arg malum_disp_probe=1, and only when UEFI's GOP
 * framebuffer was found (then the firmware is scanning out and the DP2 path is clocked). Read-only. */
#include "q8b_disp_probe.hpp"
#include "q8b_regdump.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_disp_probe {

namespace {

using namespace malum::q8b_regdump;

MmioRegion g_win[kNumDisplay];

uint32_t rd(void *, uint32_t window, uint32_t off) {
    if (window >= kNumDisplay || !g_win[window].valid() || off > kDisplay[window].size - 4 || (off & 3u)) return 0;
    return g_win[window].rd32(off);
}

void row(const char *name, uint32_t off, const uint32_t w[4]) {
    klog("[Q8B-DISP] %s +0x%03x: %08x %08x %08x %08x\n", name, off, w[0], w[1], w[2], w[3]);
}

} // namespace

void run_if_requested(bool gop_found) noexcept {
    int probe = 0;
    if (!kpi_PE_parse_boot_argn("malum_disp_probe", &probe, sizeof(probe)) || probe != 1) return;
    if (!gop_found) {
        klog("[Q8B-DISP] probe skipped: no GOP framebuffer, the display block may be unclocked\n");
        return;
    }
    for (uint32_t i = 0; i < kNumDisplay; ++i)
        if (!g_win[i].map(kDisplay[i].phys, kDisplay[i].size)) {
            klog("[Q8B-DISP] mapping %s failed: probe skipped\n", kDisplay[i].name);
            return;
        }
    klog("[Q8B-DISP] probe: DP2 controller, MDP top and INTF_6 as UEFI left them (non-zero rows)\n");
    const uint32_t rows = dump(Bus{nullptr, rd, row}, kDisplay, kNumDisplay);
    klog("[Q8B-DISP] probe done: %u rows\n", rows);
}

} // namespace malum::q8b_disp_probe
