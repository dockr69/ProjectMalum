/* What the back end's work costs, and the switches to measure it on the board: words in /private/tmp/malum_vk.
 *   stats   every 5 s a line in the log: passes, draws, jobs, time waited for the GPU, memory copied and flushed
 *   whole   loaded targets are copied whole again, not only where the scissors reach (to compare) */
#include "mvk.h"
#include "../../malum-metal/switch_file.h"
#include <fcntl.h>
#include <os/log.h>
#include <time.h>
#include <unistd.h>

struct mvk_stats mvk_stats;
static struct {
    pthread_mutex_t lock;
    uint64_t looked, logged; /* ns */
    bool stats, whole;
    struct mvk_stats last;
} state = {.lock = PTHREAD_MUTEX_INITIALIZER};

uint64_t mvk_now(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}
static void look(uint64_t now) { /* with the lock */
    if (state.looked && now - state.looked < 1000000000ull) return;
    state.looked = now;
    char text[MALUM_SWITCH_BYTES] = "";
    const int fd = open("/private/tmp/malum_vk", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        const ssize_t n = read(fd, text, sizeof text - 1);
        text[n > 0 ? n : 0] = 0;
        close(fd);
    }
    const bool stats = malum_switch_word(text, "stats");
    if (stats && !state.stats) state.logged = now, state.last = mvk_stats;
    state.stats = stats;
    state.whole = malum_switch_word(text, "whole");
}
bool mvk_copies_whole(void) {
    pthread_mutex_lock(&state.lock);
    look(mvk_now());
    const bool whole = state.whole;
    pthread_mutex_unlock(&state.lock);
    return whole;
}
void mvk_stats_report(void) {
    const uint64_t now = mvk_now();
    pthread_mutex_lock(&state.lock);
    look(now);
    if (state.stats && now - state.logged >= 5000000000ull) {
        const struct mvk_stats s = mvk_stats, *l = &state.last;
        char line[320];
        snprintf(line, sizeof line,
                 "%s: in %.1f s: %llu passes, %llu draws, %llu jobs, %.0f ms submit to done, %.0f ms flushing "
                 "%.0f MB, copied %.0f MB into targets, %.0f MB out of them, %.0f MB of textures",
                 getprogname(), (double)(now - state.logged) / 1e9, (unsigned long long)(s.passes - l->passes),
                 (unsigned long long)(s.draws - l->draws), (unsigned long long)(s.jobs - l->jobs),
                 (double)(s.run_ns - l->run_ns) / 1e6, (double)(s.flush_ns - l->flush_ns) / 1e6,
                 (double)(s.flushed - l->flushed) / 1e6, (double)(s.target_in - l->target_in) / 1e6,
                 (double)(s.target_out - l->target_out) / 1e6, (double)(s.texture_in - l->texture_in) / 1e6);
        os_log(OS_LOG_DEFAULT, "[malum:vk] %{public}s", line);
        state.logged = now;
        state.last = s;
    }
    pthread_mutex_unlock(&state.lock);
}
