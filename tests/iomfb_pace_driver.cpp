#include "iomfb_pace.hpp"

#include <cstdio>
#include <initializer_list>

using namespace malum::display::iomfb;

static int failed;
static void expect(bool ok, const char *what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    failed += !ok;
}

struct FakeOs {
    int held = 0, sleeps = 0, wakes = 0;
    uint64_t now = 1000, waited_to = 0;
    bool waited_locked = false;
    SwapTimer<FakeOs> *timer = nullptr;
    int swap_that_comes = 0;
    void lock() noexcept { ++held; }
    void unlock() noexcept { --held; }
    void sleep(const void *) noexcept { /* the gate's side arms while the thread sleeps */
        ++sleeps;
        --held;
        if (sleeps == 2) timer->arm(&swap_that_comes, 5000); /* the first wake-up is a stray one */
        ++held;
    }
    void wake(const void *) noexcept { ++wakes; }
    void wait_until(uint64_t us) noexcept {
        waited_locked |= held != 0;
        waited_to = us;
        now = us;
    }
};

int main() {
    expect(next_tick(0, 16667, 50) == 0, "the first swap is shown at once");
    expect(next_tick(1000, 16667, 5000) == 17667, "an early swap waits for the tick");
    expect(next_tick(1000, 16667, 17667) == 0 && next_tick(1000, 16667, 90000) == 0, "a late one does not");

    /* a picture a tick and a cursor movement in between, as WindowServer sends them while the mouse moves a window */
    expect(takes_tick(1) && takes_tick(3) && takes_tick(0), "a picture takes a tick, with or without the cursor");
    expect(!takes_tick(2), "the cursor alone does not");
    uint64_t last = 1000;
    unsigned pictures = 0;
    for (uint64_t now = 1000; now < 1000 + 60 * 16667ull;) {
        for (const uint8_t updates : {uint8_t{2}, uint8_t{1}}) {
            const uint64_t at = takes_tick(updates) ? next_tick(last, 16667, now) : 0;
            if (at) last = now = at;
            pictures += updates & 1;
        }
    }
    expect(pictures == 60, "a moving cursor leaves the pictures every tick");

    SwapTimer<FakeOs> t;
    t.os.timer = &t;
    expect(t.next() == &t.os.swap_that_comes && t.os.sleeps == 2, "the thread sleeps until a swap is there");
    expect(t.os.waited_to == 5000 && !t.os.waited_locked && !t.os.held, "and waits for its tick without the lock");
    int second = 0;
    t.arm(&second, 7000);
    expect(t.next() == &second && t.os.sleeps == 2 && t.os.waited_to == 7000, "one that is there is taken at once");
    expect(!t.swap, "and only once");
    return failed != 0;
}
