#pragma once
/* Read-only DP2/DPU register dump for board evidence (boot-arg malum_disp_probe=1, needs the GOP). */
namespace malum::q8b_disp_probe {
void run_if_requested(bool gop_found) noexcept;
}
