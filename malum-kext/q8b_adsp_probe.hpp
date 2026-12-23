#pragma once
/* Read-only check whether the DSPs qebspil started at ExitBootServices came up (boot-arg malum_adsp_probe=1):
 * reads their SMP2P "ready" bit in SMEM (q8b_smem.hpp). HDMI audio and the headphone jack need the ADSP (R11). */
namespace malum::q8b_adsp_link {
struct Link;
}
namespace malum::q8b_adsp_probe {
void run_if_requested() noexcept;
/* The link malum_adsp_link=1 opened, once the APM is ready, else nullptr. Whoever takes it runs it from then on. */
q8b_adsp_link::Link *ready_link() noexcept;
}
