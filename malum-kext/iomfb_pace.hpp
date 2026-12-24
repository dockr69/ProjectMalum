/* A swap that is shown at the next tick without holding the display's command gate until then. The client's SwapEnd
 * returns at once, and the thread that runs next() reports the swap when its time has come, as AppleParavirtDisplay
 * does from its host's vsync interrupt. Os: lock, unlock, sleep(channel), wake(channel), now_us, wait_until(us). */
#pragma once

#include <stdint.h>

namespace malum::display::iomfb {

/* The tick after the last one; 0: it has passed, or there was none, and a swap is shown at once. */
constexpr uint64_t next_tick(uint64_t last_us, uint64_t period_us, uint64_t now_us) noexcept {
    const uint64_t next = last_us + period_us;
    return last_us != 0u && now_us < next ? next : 0u;
}

/* Whether a swap (its layer updates: bit 0 the picture, bit 1 the cursor) is shown at a tick of its own. A display
 * controller takes a new cursor position into the tick that comes anyway. */
constexpr bool takes_tick(uint8_t updates) noexcept {
    return (updates & 3u) != 2u;
}

template <typename Os> struct SwapTimer {
    Os os;
    void *swap = nullptr;
    uint64_t at_us = 0u;

    /* With the gate held; one at a time, the display has one current swap. */
    void arm(void *request, uint64_t at) noexcept {
        os.lock();
        swap = request;
        at_us = at;
        os.wake(this);
        os.unlock();
    }
    /* On the timer's thread, without the gate: the swap whose time has come. */
    void *next() noexcept {
        os.lock();
        while (!swap)
            os.sleep(this);
        void *const request = swap;
        const uint64_t at = at_us;
        swap = nullptr;
        os.unlock();
        os.wait_until(at);
        return request;
    }
};

} // namespace malum::display::iomfb
