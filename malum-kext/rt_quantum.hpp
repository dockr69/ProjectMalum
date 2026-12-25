#pragma once
/* CoreAudio asks the kernel for real-time threads in timer ticks and caps the computation at 1,200,000 of them: 50 ms at
 * the 24 MHz of Apple's machines, which is also XNU's limit (max_rt_quantum, 50 ms in ticks). At the SC8280XP's
 * 19.2 MHz the same number is 62.5 ms, thread_policy_set refuses it (KERN_INVALID_ARGUMENT), and no audio starts whose
 * buffer is longer than 50 ms: a video in Safari takes 4096 frames, 85 ms, and then does not play at all.
 * Measured on the board: 960,000 ticks are accepted, 960,001 are not. */
#include <stdint.h>

namespace malum::rt_quantum {

inline constexpr uint32_t kCoreAudioTicks = 1200000u;

/* What max_rt_quantum should be, given what it is and the timer's rate. A value that is not 50 ms is left alone. */
constexpr uint32_t limit(uint32_t now, uint64_t timer_hz) noexcept {
    const uint64_t expected = timer_hz / 20u;
    if (!timer_hz || now != expected || expected >= kCoreAudioTicks) return now;
    return kCoreAudioTicks;
}

} // namespace malum::rt_quantum
