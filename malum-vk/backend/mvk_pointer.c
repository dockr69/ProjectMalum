/* mvk_pointer.h */
#include "mvk_pointer.h"
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { STALE_MS = 3000, FAST_MS = 8, IDLE_MS = 500 };

static bool hide(struct mvk_pointer *state) {
    const bool was = state->head.visible != 0;
    state->head.visible = 0;
    return was;
}
/* /private/tmp is everyone's, and the writer may be at work: nothing is mapped, so a file that shrinks cannot fault. */
static bool read_file(int fd, struct mvk_pointer *state, uint64_t now) {
    MalumPointer head, after;
    if (pread(fd, &head, sizeof head, 0) != sizeof head) return hide(state);
    if (head.seq & 1) return false; /* being written: the next look has it */
    if (!malum_pointer_valid(&head)) return hide(state);
    if (head.seq == state->seq)
        return now - state->alive > STALE_MS * 1000000ull && hide(state);
    static uint32_t image[MALUM_POINTER_SIDE * MALUM_POINTER_SIDE]; /* one caller at a time */
    const size_t bytes = 4ull * head.width * head.height;
    if (pread(fd, image, bytes, sizeof head) != (ssize_t)bytes) return hide(state);
    if (pread(fd, &after, sizeof after, 0) != sizeof after || after.seq != head.seq) return false;
    state->seq = head.seq;
    state->alive = now;
    head.seq = state->head.seq; /* a sign of life alone changes nothing */
    const bool changed = memcmp(&head, &state->head, sizeof head) || memcmp(image, state->image, bytes);
    state->head = head;
    memcpy(state->image, image, bytes);
    return changed;
}
bool mvk_pointer_read(const char *path, uint32_t owner, uint64_t now, struct mvk_pointer *state) {
    const int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return hide(state);
    struct stat st;
    const bool ours = !fstat(fd, &st) && S_ISREG(st.st_mode) &&
                      (st.st_uid == 0 || st.st_uid == owner || st.st_uid == geteuid());
    const bool changed = ours ? read_file(fd, state, now) : hide(state);
    close(fd);
    return changed;
}

static void (*tell)(const MalumPointer *, const uint32_t *);
static dispatch_source_t timer;
static void look(void *unused) {
    (void)unused;
    static struct mvk_pointer state;
    static uint64_t interval = IDLE_MS;
    struct stat console; /* the user at the screen runs the helper */
    const uint32_t owner = stat("/dev/console", &console) ? 0 : console.st_uid;
    if (mvk_pointer_read(MALUM_POINTER_PATH, owner, clock_gettime_nsec_np(CLOCK_UPTIME_RAW), &state))
        tell(&state.head, state.image);
    const uint64_t want = state.head.visible ? FAST_MS : IDLE_MS;
    if (want != interval) {
        interval = want;
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, want * NSEC_PER_MSEC, NSEC_PER_MSEC);
    }
}
static void start(void *changed) {
    tell = (void (*)(const MalumPointer *, const uint32_t *))changed;
    dispatch_queue_t q = dispatch_queue_create("com.malum.MalumV3DMetal.pointer",
                                               dispatch_queue_attr_make_with_qos_class(
                                                   DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    if (!timer) return;
    dispatch_source_set_event_handler_f(timer, look);
    dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, IDLE_MS * NSEC_PER_MSEC, NSEC_PER_MSEC);
    dispatch_resume(timer);
}
void mvk_plugin_pointer_watch(void (*changed)(const MalumPointer *, const uint32_t *)) {
    static dispatch_once_t once;
    dispatch_once_f(&once, (void *)changed, start);
}
