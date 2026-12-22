#pragma once
/* The A690 board spike's kext side: boot-arg gate, firmware pages from /chosen/malum-gpu-fw, the register
 * windows, then gpu_spike::run (the sequence itself, host-tested). Silent without malum_gpu_spike=N. */

namespace malum::gpu_a690_spike {

/* Runs the spike up to step N of boot-arg malum_gpu_spike=N (1..9); boot-arg malum_gpu_cooled=1 confirms
 * cooling, without it only the read-only steps run. With malum_gpu_accel=1 and a run to step 9 the started GPU
 * goes to the P3 accelerator (gpu_a690_accel). False when not requested (nothing logged or touched). */
bool run_if_requested() noexcept;

} // namespace malum::gpu_a690_spike
