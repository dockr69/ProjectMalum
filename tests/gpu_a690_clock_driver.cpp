/* Host scenarios for malum-kext/gpu_a690_clock.hpp. */
#include "gpu_a690_clock.hpp"

#include <cstdio>

#define CHECK(c)                                                                                                  \
    do {                                                                                                          \
        if (!(c)) {                                                                                               \
            std::printf("line %d: %s\n", __LINE__, #c);                                                           \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (0)

using malum::GpuClock;

/* polls until it asks for the idle clock; 0: it did not within 20 */
static uint32_t down_after(GpuClock &c, uint32_t fence) {
    for (uint32_t i = 1; i <= 20; ++i)
        if (c.poll(true, fence)) return i;
    return 0;
}

int main() {
    GpuClock c;
    CHECK(!c.need_full());
    CHECK(down_after(c, 7) == GpuClock::kIdlePolls + 1); /* the first poll sees a new fence */
    c.voted(true, true);
    CHECK(c.need_full() && down_after(c, 7) == 0); /* down once */
    c.voted(false, true);
    CHECK(!c.need_full());
    /* work between polls, or work still running, starts the count again */
    CHECK(!c.poll(true, 8) && !c.poll(true, 8) && !c.poll(true, 9) && !c.poll(true, 9) && !c.poll(false, 9));
    CHECK(down_after(c, 9) == GpuClock::kIdlePolls);
    /* a vote down that was not acknowledged: full clock before the next work, and never down again */
    c.voted(true, false);
    CHECK(c.need_full());
    c.voted(false, true);
    CHECK(!c.need_full() && down_after(c, 9) == 0);
    GpuClock d;
    CHECK(down_after(d, 0) == GpuClock::kIdlePolls);
    d.voted(true, true);
    d.restarted(); /* the reset voted for the full clock */
    CHECK(!d.need_full() && down_after(d, 0) == GpuClock::kIdlePolls);
    d.voted(true, true);
    d.voted(false, false); /* a failed vote up is not repeated for every submission */
    CHECK(!d.need_full());
    std::printf("gpu_a690_clock PASS\n");
    return 0;
}
