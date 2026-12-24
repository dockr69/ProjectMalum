/* Pictures that have been on the screen stay images from one job to the next (mvk_batch.c, "What stays") */
#include "checks.h"
#include "mvk_plugin.h"

enum { W = 64, H = 48 };
static struct mfrp_pipeline *quad, *copy;
static const uint32_t whole[4] = {0, 0, W, H}, left[4] = {0, 0, 32, H};

static bool draw(struct mfrp_pipeline *pl, uint32_t target, uint32_t vertices, uint32_t source, const uint32_t *scissor,
                 struct mfrp_ticket *t) {
    char why[300] = "";
    const struct mfrp_pass_desc d = {.width = W, .height = H, .color[0] = {.pixel_format = 80, .handle = target,
                                     .width = W, .height = H, .pitch = 4 * W, .load = 1, .store = 1}};
    struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
    struct mfrp_draw_state st = {.pipeline = pl, .viewport = {0, 0, W, H, 0, 1}, .depth_compare = 7, .has_scissor = 1};
    memcpy(st.scissor, scissor, sizeof st.scissor);
    st.vs.buffers[1].handle = vertices;
    if (source)
        st.fs.textures[0] = (struct mfcs_texture){.handle = source, .width = W, .height = H, .pitch = 4 * W, .pixel_format = 80};
    const struct mfrp_draw dr = {.primitive = source ? 3 : 4, .vertex_count = source ? 3 : 4, .instance_count = 1};
    const bool drawn = p && mfrp_draw(p, &st, &dr, why, sizeof why);
    if (!drawn) printf("  %s\n", why);
    if (p) mfrp_enqueue(p, t);
    return p && mfrp_pass_end(p, NULL, why, sizeof why) && drawn;
}
static bool all(const uint32_t *px, uint32_t l, uint32_t r) {
    for (unsigned i = 0; px && i < W * H; i++)
        if (px[i] != (i % W < 32 ? l : r)) return false;
    return px != NULL;
}
static bool show(uint32_t handle) {
    struct mvk_bo bo;
    if (!mvk_bo_get(handle, &bo)) return false;
    const struct mvk_screen_picture p = {.width = W, .height = H, .pitch = 4 * W, .handle = handle, .source = bo.address,
                                         .source_width = W, .source_height = H, .source_pitch = 4 * W, .format = 80,
                                         .rect = {0, 0, W, H}};
    return mvk_plugin_screen_present(&p);
}
void checks_stays(void) {
    if (!test_has_screen) return;
    const uint32_t RED = 0xffff0000u, BLUE = 0xff0000ffu;
    mvk_batch_force(1);
    mvk_stays_force(1);
    quad = plain_pipeline("v_plain", "f_color"), copy = plain_pipeline("v_full", "f_read");
    const uint32_t red = colour(1, 0, 0), blue = colour(0, 0, 1), surface = test_surface(W, H);
    const uint32_t a = mvk_bo_import(surface), other = filled(W * H * 4, 0);
    struct mvk_bo bo, seen;
    struct mfrp_ticket t = {0};
    if (!mvk_bo_get(a, &bo) || !mvk_bo_get(other, &seen)) return expect(false, "a surface");
    const uint32_t *px = bo.map;

    expect(draw(quad, a, red, 0, whole, &t) && mfrp_finish(&t) && all(px, RED, RED), "before it is shown, memory has it");
    expect(show(a) && all(test_screen_memory(), RED, RED), "shown");
    expect(draw(quad, a, blue, 0, left, &t) && mfrp_finish(&t) && all(px, RED, RED), "then memory stays behind");
    expect(show(a) && all(test_screen_memory(), BLUE, RED) && all(px, RED, RED), "the screen does not");
    const uint64_t in = mvk_stats.target_in;
    expect(draw(quad, a, red, 0, left, &t) && draw(quad, a, blue, 0, left, &t) && mfrp_finish(&t) &&
               mvk_stats.target_in == in, "nothing is loaded again");
    expect(draw(copy, other, 0, a, whole, &t) && mfrp_finish(&t) && all(seen.map, BLUE, RED), "a pass reads the image");
    struct mvk_screen_part part = {.handle = a, .source = bo.address, .width = W, .height = H, .pitch = 4 * W,
                                   .format = 80, .box = {4, 2, 8, 6}};
    mvk_plugin_screen_read(&part);
    expect(px[2 * W + 4] == BLUE && px[5 * W + 7] == BLUE && px[2 * W + 3] == RED && px[6 * W + 4] == RED,
           "the CPU reads a part: memory has that part");
    mfrp_wait_cpu(a, 1);
    expect(all(px, BLUE, RED), "the CPU reads: memory has it");

    expect(draw(quad, a, red, 0, left, &t) && mfrp_finish(&t) && all(px, BLUE, RED), "behind again");
    part.height = H / 2;
    mvk_plugin_screen_read(&part);
    expect(all(px, RED, RED), "a part of a picture of another size: memory has all of it");
    expect(draw(quad, a, blue, 0, left, &t) && mfrp_finish(&t) && all(px, RED, RED), "behind before a part too large");
    part.height = H, part.box[2] = W + 1;
    mvk_plugin_screen_read(&part);
    expect(all(px, BLUE, RED), "a part outside the picture: memory has all of it, and nothing else is written");
    expect(draw(quad, a, red, 0, left, &t) && mfrp_finish(&t) && all(px, BLUE, RED), "behind before the barrier");
    mfrp_desktop_barrier();
    expect(all(px, RED, RED), "a barrier brings memory up to date");
    expect(draw(quad, a, blue, 0, left, &t) && mfrp_finish(&t), "once more");
    mfrp_wait_cpu(a, 0);
    expect(all(px, BLUE, RED), "before the CPU writes too");
    for (unsigned i = 0; i < W * H; i++)
        ((uint32_t *)bo.map)[i] = RED;
    mvk_bo_sync(&bo);
    expect(show(a) && all(test_screen_memory(), RED, RED), "what the CPU wrote is shown");
    expect(draw(quad, a, blue, 0, left, &t) && mfrp_finish(&t) && show(a) && all(test_screen_memory(), BLUE, RED),
           "and is under what is drawn next");

    /* the same surface under another handle, as a texture and as a target */
    const uint32_t b = mvk_bo_import(surface);
    expect(draw(copy, other, 0, b, whole, &t) && mfrp_finish(&t) && all(seen.map, BLUE, RED), "read by another name");
    expect(draw(quad, b, red, 0, left, &t) && mfrp_finish(&t) && show(b) && all(test_screen_memory(), RED, RED),
           "drawn by another name");
    mfrp_wait_cpu(b, 1);
    expect(all(px, RED, RED), "and in memory");
    /* handed over: the picture in flight is what is shown */
    expect(draw(quad, b, blue, 0, whole, &t) && mvk_plugin_hand_over() && draw(quad, other, red, 0, whole, &t), "in flight");
    expect(show(b) && all(test_screen_memory(), BLUE, BLUE), "it is run, then shown");
    expect(mfrp_finish(&t), "the next one");
    /* the plug-in lets go while memory is behind */
    expect(draw(quad, b, red, 0, whole, &t) && mfrp_finish(&t), "drawn last");
    mvk_bo_release(a), mvk_bo_release(b);
    for (unsigned i = 0; i < 300; i++)
        if (!draw(quad, other, red, 0, whole, &t) || !mfrp_finish(&t)) return expect(false, "other pictures");
    expect(!mvk_stays_count(), "it goes when nobody has used it for long");
    mvk_stays_force(-1);
    mvk_batch_force(-1);
    mvk_bo_release(other), mvk_bo_release(red), mvk_bo_release(blue);
    mfrp_pipeline_destroy(quad), mfrp_pipeline_destroy(copy);
    mvk_screen_close();
}
