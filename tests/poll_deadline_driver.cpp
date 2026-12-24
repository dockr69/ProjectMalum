// SPDX-License-Identifier: MIT
/* Host test: a bounded poll looks once more after its deadline. A thread that is off the CPU between its last
 * check and the deadline test must not report a timeout for something that has happened meanwhile. It compiles
 * the platform's own wait_us_until (cut out of malum_platform.hpp by test_poll_deadline.py). */

#include <cstdint>
#include <cstdio>

namespace {

uint64_t g_now;
uint64_t now_usec() {
    return g_now;
}
void kpi_IODelay(unsigned int us) {
    g_now += us;
}

#include "poll_deadline.inc"

int g_failures = 0;

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                             \
            ++g_failures;                                                                                    \
        }                                                                                                    \
    } while (0)

} // namespace

int main() {
    int checks = 0;
    /* Preempted for 6 s right after the first check; what it waits for happened in that time. */
    g_now = 0u;
    CHECK(wait_us_until(5000000u, 1u, [&] {
        if (++checks > 1) return true;
        g_now += 6000000u;
        return false;
    }));
    CHECK(checks == 2);

    /* Nothing happens: still a timeout, one check after the deadline. */
    checks = 0;
    g_now = 0u;
    CHECK(!wait_us_until(10u, 5u, [&] {
        ++checks;
        return false;
    }));
    CHECK(checks == 4 && g_now == 10u);

    checks = 0;
    CHECK(wait_us_until(10u, 1u, [&] { return ++checks > 0; }) && checks == 1);
    if (g_failures) return 1;
    std::puts("poll deadline: OK");
    return 0;
}
