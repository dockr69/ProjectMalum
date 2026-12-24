/* A picture that another thread runs while the next one is encoded (mvk_flight.c) */
#include "checks.h"
#include "mvk_plugin.h"
#include <pthread.h>

static struct mfrp_pipeline *quad, *copy;
static const uint32_t all32[4] = {0, 0, 32, 32}, left[4] = {0, 0, 16, 32};
static unsigned marks;
static void mark(uint32_t sid, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    (void)sid, (void)w, (void)h, (void)x0, (void)y0, (void)x1, (void)y1;
    marks++;
}
static void *runs(void *unused) {
    mvk_plugin_run_picture();
    return unused;
}
static bool halves(uint32_t h, uint32_t l, uint32_t r) {
    struct mvk_bo bo;
    if (!mvk_bo_get(h, &bo)) return false;
    for (unsigned i = 0; i < 32 * 32; i++)
        if (((uint32_t *)bo.map)[i] != (i % 32 < 16 ? l : r)) return false;
    return true;
}
/* What waits for the picture in flight, and what does not */
static void who_waits(uint32_t red, uint32_t blue) {
    const uint32_t a = filled(32 * 128, 0), b = filled(32 * 128, 0), other = filled(32 * 128, 0);
    struct mfrp_ticket t = {0}, u = {0};
    uint64_t jobs = mvk_stats.jobs;
    expect(!mvk_plugin_hand_over(), "nothing pending: nothing to hand over");
    expect(step(quad, a, red, 0, all32, &t) && mvk_plugin_hand_over(), "a picture is handed over");
    expect(mvk_stats.jobs == jobs && pixels(a, 0), "and has not run");
    mfrp_wait_cpu(other, 0), mfrp_wait_cpu(red, 1), mfrp_wait_cpu(0, 1);
    expect(mvk_stats.jobs == jobs, "what it does not use, and reading what it reads, does not wait for it");
    expect(step(quad, b, blue, 0, all32, &u), "a pass of the next picture");
    expect(mfrp_finish(&(struct mfrp_ticket){0}) && mvk_stats.jobs == jobs, "nor does a ticket that has no pass");
    expect(mfrp_finish(&t) && mvk_stats.jobs == jobs + 1 && pixels(a, 0xffff0000u) && pixels(b, 0),
           "its ticket does, and leaves the next picture pending");
    mvk_plugin_run_picture();
    expect(mvk_stats.jobs == jobs + 1, "it runs once");
    expect(mfrp_finish(&u) && pixels(b, 0xff0000ffu), "then the next");

    jobs = mvk_stats.jobs;
    expect(step(quad, a, blue, 0, all32, &t) && mvk_plugin_hand_over(), "another");
    mfrp_wait_cpu(a, 1);
    expect(mvk_stats.jobs == jobs + 1 && pixels(a, 0xff0000ffu), "the CPU reads what it writes");
    expect(step(quad, a, red, 0, all32, &t) && mvk_plugin_hand_over(), "another");
    mfrp_wait_cpu(red, 0);
    expect(mvk_stats.jobs == jobs + 2, "the CPU writes what it reads");
    expect(step(quad, a, blue, 0, all32, &t) && mvk_plugin_hand_over(), "another");
    mfrp_desktop_barrier();
    expect(mvk_stats.jobs == jobs + 3 && pixels(a, 0xff0000ffu), "a barrier");
    expect(step(quad, a, red, 0, all32, &t) && mvk_plugin_hand_over(), "another");
    expect(step(quad, b, red, 0, all32, &u) && mvk_plugin_hand_over(), "one more");
    expect(mvk_stats.jobs == jobs + 4 && pixels(a, 0xffff0000u) && !pixels(b, 0xffff0000u), "there is one at a time");
    mvk_bo_release(b);
    mvk_plugin_run_picture();
    expect(mvk_stats.jobs == jobs + 5 && mfrp_finish(&u), "with a target that is gone meanwhile");
    mvk_bo_release(a), mvk_bo_release(other);
}
/* The next picture draws over, and reads, what the one in flight draws */
static void in_order(uint32_t red, uint32_t blue) {
    const uint32_t a = filled(32 * 128, 0), b = filled(32 * 128, 0);
    struct mfrp_ticket t = {0};
    expect(step(quad, a, red, 0, all32, &t) && mvk_plugin_hand_over(), "red all over");
    expect(step(quad, a, blue, 0, left, &t) && step(copy, b, 0, a, all32, &t), "blue on the left, and a copy");
    expect(mfrp_finish(&t) && halves(a, 0xff0000ffu, 0xffff0000u) && halves(b, 0xff0000ffu, 0xffff0000u),
           "both see the picture before");
    mvk_bo_release(a), mvk_bo_release(b);
}
static void reported(void) {
    const uint32_t a = filled(32 * 128, 0);
    struct mfrp_ticket t = {0};
    char why[300] = "";
    const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(a, 80, 128, 2)};
    struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
    if (!p) return expect(false, "a pass");
    expect(!mvk_plugin_hand_over(), "not while a pass is being encoded");
    mfrp_track_output(p, (struct mfrp_output){.sid = 1, .width = 32, .height = 32, .mark = mark});
    mfrp_enqueue(p, &t);
    expect(mfrp_pass_end(p, NULL, why, sizeof why) && mvk_plugin_hand_over() && !marks, "a tracked output");
    mvk_plugin_run_picture();
    expect(marks == 1 && pixels(a, 0xffffffffu), "is reported when the picture has run");
    mvk_bo_release(a);
}
/* The word 'drawtime': a line for each draw, once its job has run */
static char told[4][400];
static unsigned lines;
static void tell(const char *line) {
    if (lines < 4) snprintf(told[lines], sizeof told[lines], "%s", line);
    lines++;
}
static void draws_timed(uint32_t red, uint32_t blue) {
    const uint32_t a = filled(32 * 128, 0), b = filled(32 * 128, 0);
    struct mfrp_ticket t = {0};
    mvk_draw_times_force(tell);
    expect(step(quad, a, red, 0, left, &t) && step(copy, b, 0, a, all32, &t), "two timed passes");
    expect(!mvk_plugin_hand_over() && !lines, "are not handed over, and say nothing yet");
    expect(mfrp_finish(&t) && lines == 2, "then a line for each draw");
    expect(strstr(told[0], "pass 0 draw 0:") && strstr(told[0], " ms") && strstr(told[0], "0,0 16x32") &&
               strstr(told[1], "pass 1 draw 0:") && strstr(told[1], "t0 32x32 fmt 80"),
           "with its place, its time, its scissor and its textures");
    mvk_draw_times_force(NULL);
    expect(step(quad, a, blue, 0, all32, &t) && mfrp_finish(&t) && lines == 2 && pixels(a, 0xff0000ffu),
           "without the word none");
    mvk_bo_release(a), mvk_bo_release(b);
}
/* As WindowServer does it: every picture is run by a thread, and copies the one before */
static void many(uint32_t red, uint32_t blue) {
    uint32_t target[3];
    for (unsigned i = 0; i < 3; i++)
        target[i] = filled(32 * 128, 0);
    bool ok = true;
    struct mfrp_ticket t[2] = {{0}};
    pthread_t thread;
    for (unsigned i = 0; i < 300 && ok; i++) {
        const uint32_t now = target[i % 3], before = target[(i + 2) % 3], passing = filled(32 * 128, 0);
        ok = (!i || step(copy, now, 0, before, all32, &t[i % 2])) &&
             step(quad, passing, i % 2 ? red : blue, 0, all32, &t[i % 2]) &&
             step(copy, now, 0, passing, i % 3 ? left : all32, &t[i % 2]);
        mvk_bo_release(passing);
        if (i) ok = !pthread_join(thread, NULL) && mfrp_finish(&t[(i + 1) % 2]) && ok;
        ok = ok && mvk_plugin_hand_over() && !pthread_create(&thread, NULL, runs, NULL);
    }
    pthread_join(thread, NULL);
    /* 299 is red on the left, 297 was red all over */
    expect(ok && halves(target[299 % 3], 0xffff0000u, 0xffff0000u) && halves(target[298 % 3], 0xff0000ffu, 0xffff0000u),
           "300 pictures, each on the one before");
    for (unsigned i = 0; i < 3; i++)
        mvk_bo_release(target[i]);
}
void checks_flight(void) {
    mvk_batch_force(1);
    quad = plain_pipeline("v_plain", "f_color"), copy = plain_pipeline("v_full", "f_read");
    const uint32_t red = colour(1, 0, 0), blue = colour(0, 0, 1);
    who_waits(red, blue);
    in_order(red, blue);
    reported();
    draws_timed(red, blue);
    many(red, blue);
    mvk_bo_release(red), mvk_bo_release(blue);
    mfrp_pipeline_destroy(quad), mfrp_pipeline_destroy(copy);
    mvk_batch_force(-1);
}
