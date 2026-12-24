#pragma once
/* When the A690's GX clock goes down and up (KPI-free, host test tests/gpu_a690_clock_driver.cpp). Down after
 * kIdlePolls polls without new or unfinished work, up before the next submission. A vote the GMU did not take is not
 * repeated downwards: the GPU then stays at the full clock for good. */

#include <stdint.h>

namespace malum {

class GpuClock {
public:
    static constexpr uint32_t kPollMs = 100, kIdlePolls = 3;

    bool need_full() const noexcept { return low_; }
    /* One poll; true: vote for the idle clock now. fence: the last one completed. */
    bool poll(bool idle, uint32_t fence) noexcept {
        const bool same = idle && fence == fence_;
        fence_ = fence;
        still_ = same ? still_ + 1u : 0u;
        if (low_ || refused_ || still_ < kIdlePolls) return false;
        still_ = 0;
        return true;
    }
    /* The answer to a vote. One that was not acknowledged may still have been taken: after a failed vote down the
     * next work asks for the full clock; after a failed vote up that is not tried again for every submission. */
    void voted(bool low, bool ok) noexcept {
        low_ = low;
        if (!ok) refused_ = true;
    }
    void restarted() noexcept { low_ = false, still_ = 0; } /* a GPU reset votes for the full clock itself */

private:
    uint32_t fence_ = 0, still_ = 0;
    bool low_ = false, refused_ = false;
};

} // namespace malum
