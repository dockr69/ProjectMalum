/* What the back end's work costs, and the switches to measure it on the board: words in /private/tmp/malum_vk.
 *   stats   every 5 s two lines in the log: passes, draws, jobs, time waited for the GPU, memory copied and flushed;
 *           the time to encode passes, and the plug-in's CPU clears and presents
 *   whole   loaded targets are copied whole again, not only where the scissors reach (to compare)
 *   batch   in WindowServer, queued passes share a submission and keep their images for it (mvk_batch.c)
 *   noappgpu   applications that start get no Metal device, as when the GPU refuses them: they draw on the CPU
 *   sysmem, gmem, automode   passes render straight to memory, in tiles, or as the driver chooses (to compare).
 *           Else straight to memory in WindowServer, whose passes touch little of a large target; the driver's choice
 *           in applications
 *   nostay   the pictures on the screen are drawn in their surfaces' memory, not in images that stay (mvk_batch.c)
 *   nooverlap   each picture is waited for before the next one is encoded (mvk_flight.c)
 *   passlog  the next 600 passes and batch submissions, one line each; set it anew for more
 *   drawtime  with passlog: the GPU's time for each draw of the batched passes (mvk_draw_times.c)
 *   flushwhole  the CPU's caches of all of a surface are flushed around each job, not only the bytes it uses */
#include "mvk.h"
#include "../../malum-metal/switch_file.h"
#include <fcntl.h>
#include <os/log.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { PASSLOG_LINES = 600 };
struct mvk_stats mvk_stats;
static struct {
    pthread_mutex_t lock;
    uint64_t looked, logged; /* ns */
    bool stats, passlog;
    unsigned left; /* lines of the pass log */
    char text[MALUM_SWITCH_BYTES];
    struct mvk_stats last;
} state = {.lock = PTHREAD_MUTEX_INITIALIZER};

uint64_t mvk_now(void) {
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}
/* /private/tmp is everyone's: what stands at the path may be a FIFO, a link or another user's file. */
void mvk_switch_read(const char *path, char *text, size_t size) {
    text[0] = 0;
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return;
    struct stat st;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode) && (st.st_uid == 0 || st.st_uid == geteuid())) {
        const ssize_t n = read(fd, text, size - 1);
        text[n > 0 ? n : 0] = 0;
    }
    close(fd);
}
/* Reads the switches again when they are a second old. The file is read without the lock. */
static void look(uint64_t now) {
    pthread_mutex_lock(&state.lock);
    const bool due = !state.looked || now - state.looked >= 1000000000ull;
    if (due) state.looked = now;
    pthread_mutex_unlock(&state.lock);
    if (!due) return;
    char text[MALUM_SWITCH_BYTES];
    mvk_switch_read("/private/tmp/malum_vk", text, sizeof text);
    const bool stats = malum_switch_word(text, "stats");
    pthread_mutex_lock(&state.lock);
    if (stats && !state.stats) state.logged = now, state.last = mvk_stats;
    state.stats = stats;
    const bool passlog = malum_switch_word(text, "passlog");
    if (passlog && !state.passlog) state.left = PASSLOG_LINES;
    state.passlog = passlog;
    const int mode = malum_switch_word(text, "sysmem") ? 1 : malum_switch_word(text, "gmem") ? 2
                     : malum_switch_word(text, "automode") || !mvk_batch_wanted()        ? 0
                                                                                         : 1;
    air_vk_render_mode(mode); /* each time: the driver forgets it when it starts */
    memcpy(state.text, text, sizeof state.text);
    pthread_mutex_unlock(&state.lock);
}
bool mvk_stats_on(void) {
    look(mvk_now());
    pthread_mutex_lock(&state.lock);
    const bool stats = state.stats;
    pthread_mutex_unlock(&state.lock);
    return stats;
}
bool mvk_passlog(void) {
    look(mvk_now());
    pthread_mutex_lock(&state.lock);
    const bool log = state.passlog && state.left;
    if (log) state.left--;
    pthread_mutex_unlock(&state.lock);
    return log;
}
void mvk_log(const char *line) {
    os_log(OS_LOG_DEFAULT, "[malum:vk] %{public}s: %{public}s", getprogname(), line);
}
void mvk_stall(const char *what, uint64_t ns, bool gap) {
    if (mvk_stalled(ns, gap) && mvk_stats_on())
        os_log(OS_LOG_DEFAULT, "[malum:vk] %{public}s: stall: %{public}s %.0f ms", getprogname(), what,
               (double)ns / 1e6);
}
bool mvk_switched(const char *word) {
    look(mvk_now());
    pthread_mutex_lock(&state.lock);
    const bool on = malum_switch_word(state.text, word);
    pthread_mutex_unlock(&state.lock);
    return on;
}
bool mvk_copies_whole(void) {
    return mvk_switched("whole");
}
void mvk_stats_report(void) {
    const uint64_t now = mvk_now();
    look(now);
    pthread_mutex_lock(&state.lock);
    if (state.stats && now - state.logged >= 5000000000ull) {
        const struct mvk_stats s = mvk_stats, *l = &state.last;
        char line[560];
        snprintf(line, sizeof line,
                 "%s: in %.1f s: %llu passes, %llu draws, %llu jobs, %.0f ms submit to done, %.0f ms flushing "
                 "%.0f MB, copied %.0f MB into targets, %.0f MB out of them, %.0f MB of textures",
                 getprogname(), (double)(now - state.logged) / 1e9, (unsigned long long)(s.passes - l->passes),
                 (unsigned long long)(s.draws - l->draws), (unsigned long long)(s.jobs - l->jobs),
                 (double)(s.run_ns - l->run_ns) / 1e6, (double)(s.flush_ns - l->flush_ns) / 1e6,
                 (double)(s.flushed - l->flushed) / 1e6, (double)(s.target_in - l->target_in) / 1e6,
                 (double)(s.target_out - l->target_out) / 1e6, (double)(s.texture_in - l->texture_in) / 1e6);
        os_log(OS_LOG_DEFAULT, "[malum:vk] %{public}s", line);
        snprintf(line, sizeof line,
                 "%s: stages: %.0f ms encoding passes, %llu CPU clears %.0f ms %.0f MB, %llu presents %.0f ms "
                 "(%.0f reading, %.0f scaling and writing) %.1f MB to the screen, %llu pools, %llu imports and %llu memories made, %llu stale, %llu shown from images that stay, %llu of those written back",
                 getprogname(), (double)(s.encode_ns - l->encode_ns) / 1e6,
                 (unsigned long long)(s.clears - l->clears), (double)(s.clear_ns - l->clear_ns) / 1e6,
                 (double)(s.cleared - l->cleared) / 1e6, (unsigned long long)(s.presents - l->presents),
                 (double)(s.present_ns - l->present_ns) / 1e6, (double)(s.read_ns - l->read_ns) / 1e6,
                 (double)(s.write_ns - l->write_ns) / 1e6, (double)(s.written - l->written) / 1e6,
                 (unsigned long long)(s.pools - l->pools), (unsigned long long)(s.imports - l->imports),
                 (unsigned long long)(s.memories - l->memories),
                 (unsigned long long)(s.stale - l->stale), (unsigned long long)(s.stays_shown - l->stays_shown),
                 (unsigned long long)(s.stays_out - l->stays_out));
        os_log(OS_LOG_DEFAULT, "[malum:vk] %{public}s", line);
        const unsigned long long presents = s.presents - l->presents, jobs = s.jobs - l->jobs;
        uint64_t ended[4];
        for (unsigned i = 0; i < 4; i++)
            ended[i] = s.ended[i] - l->ended[i];
        snprintf(
            line, sizeof line,
            "%s: batches: %.1f passes and %.1f submissions (each waited for) a picture; %llu passes batched, "
            "ended by a barrier %llu, a buffer wait %llu, a pass not queued %llu, other %llu; copies saved: "
            "%.0f MB in, %.0f MB out, %.0f MB of textures; %llu handed over, waited for %llu times, %.0f ms",
            getprogname(), presents ? (double)(s.passes - l->passes) / presents : 0,
            presents ? (double)jobs / presents : 0, (unsigned long long)(s.batched - l->batched),
            (unsigned long long)ended[MVK_END_BARRIER], (unsigned long long)ended[MVK_END_WAIT],
            (unsigned long long)ended[MVK_END_NOT_QUEUED], (unsigned long long)ended[MVK_END_OTHER],
            (double)(int64_t)(s.kept_in - l->kept_in) / 1e6,
            (double)(int64_t)(s.kept_out - l->kept_out) / 1e6,
            (double)(s.kept_textures - l->kept_textures) / 1e6, (unsigned long long)(s.handed - l->handed),
            (unsigned long long)(s.joined - l->joined), (double)(s.joined_ns - l->joined_ns) / 1e6);
        os_log(OS_LOG_DEFAULT, "[malum:vk] %{public}s", line);
        state.logged = now;
        state.last = s;
    }
    pthread_mutex_unlock(&state.lock);
}
