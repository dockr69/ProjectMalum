/* One of WindowServer's pictures with a window moving, as the pass log of the board has it (sizes a quarter): passes
 * that sample each other, clears, the blur's kernels, and between the passes the cache maintenance of a vertex buffer
 * the next one draws from. Run without batching and with it: the same pixels, and with it at most three submissions
 * a picture and each target copied once each way. */
#include "checks.h"
#include "mvk_plugin.h"

enum { OUT, BLUR, BAR, SMALL, ICON, FOOT, LINE, TIP, HALF, QUARTER, EIGHTH, WALL, TEXTURES };
static const uint32_t size[TEXTURES][2] = {{480, 270}, {496, 272}, {480, 32}, {112, 64},
                                           {16, 16},   {480, 32},  {480, 16}, {32, 16},
                                           {240, 135}, {120, 68},  {60, 34},  {480, 270}};
struct frame {
    struct mfrp_pipeline *quad, *copy;
    struct mfcs_pipeline *half;
    struct mfrp_ticket ticket;
    uint32_t texture[TEXTURES], colour[4];
    bool ok;
    char why[300];
};
static uint64_t bytes(unsigned t) {
    return 4ull * size[t][0] * size[t][1];
}
static struct mfcs_texture texture(const struct frame *f, unsigned t) {
    return (struct mfcs_texture){.handle = f->texture[t],
                                 .width = size[t][0],
                                 .height = size[t][1],
                                 .pitch = 4 * size[t][0],
                                 .pixel_format = 80};
}
/* 'draws' draws into 'target', each in a part of the box; source: a texture to read there, -1: a colour */
static void pass(struct frame *f, unsigned target, int source, unsigned draws, const uint32_t box[4],
                 bool clear) {
    const uint32_t w = size[target][0], h = size[target][1];
    struct mfrp_pass_desc d = {.width = w, .height = h};
    d.color[0] = (struct mfrp_attachment){.pixel_format = 80,
                                          .handle = f->texture[target],
                                          .width = w,
                                          .height = h,
                                          .pitch = 4 * w,
                                          .load = 1,
                                          .store = 1,
                                          .clear = {0, 0.5, 0.25, 1}};
    if (clear) { /* as the plug-in queues it (rv_vk_clear) */
        d.color[0].load = 2;
        f->ok = f->ok && queued(&d, &f->ticket);
        d.color[0].load = 1;
    }
    struct mfrp_pass *p = mfrp_pass_begin(&d, f->why, sizeof f->why);
    f->ok = f->ok && p;
    for (unsigned i = 0; p && i < draws; i++) {
        struct mfrp_draw_state st = {.pipeline = source < 0 ? f->quad : f->copy,
                                     .viewport = {0, 0, w, h, 0, 1},
                                     .depth_compare = 7,
                                     .has_scissor = 1};
        /* the first the whole box, the others strips of it */
        const uint32_t part[4] = {box[0], box[1] + (i ? i * box[3] / (draws + 1) : 0), box[2],
                                  i ? box[3] / (draws + 1) : box[3]};
        memcpy(st.scissor, part, sizeof part);
        if (source < 0)
            st.vs.buffers[1].handle = f->colour[(target + i) % 4];
        else
            st.fs.textures[0] = texture(f, (unsigned)source);
        const struct mfrp_draw dr = {
            .primitive = source < 0 ? 4 : 3, .vertex_count = source < 0 ? 4 : 3, .instance_count = 1};
        f->ok = f->ok && mfrp_draw(p, &st, &dr, f->why, sizeof f->why);
    }
    if (p) mfrp_enqueue(p, &f->ticket);
    f->ok = p && mfrp_pass_end(p, NULL, f->why, sizeof f->why) && f->ok;
    for (unsigned i = 0; i < 4; i++)
        mvk_plugin_sync(f->colour[i]); /* written again for the next pass, the same bytes */
}
static void kernel(struct frame *f, unsigned from, unsigned to) {
    static struct mfcs_bindings b;
    memset(&b, 0, sizeof b);
    b.textures[0] = texture(f, from);
    b.textures[1] = texture(f, to);
    b.samplers[0] = (struct mfcs_sampler){.valid = 1, .min_linear = 1, .mag_linear = 1, .normalized = 1};
    b.queue_behind = 1;
    b.ticket = &f->ticket;
    const uint32_t groups[3] = {(size[to][0] + 7) / 8, (size[to][1] + 7) / 8, 1}, local[3] = {8, 8, 1};
    f->ok = f->ok && f->half && mfcs_dispatch(f->half, &b, groups, local, NULL, f->why, sizeof f->why);
}
static void picture(struct frame *f, unsigned n) {
#define BOX(t) ((uint32_t[4]){0, 0, size[t][0], size[t][1]})
    pass(f, OUT, WALL, 1, BOX(OUT), false);
    pass(f, BLUR, -1, 2, BOX(BLUR), true);
    pass(f, OUT, BLUR, 1, (uint32_t[4]){40, 30, 200, 100}, false);
    pass(f, BAR, OUT, 3, BOX(BAR), false);
    pass(f, SMALL, -1, 1, BOX(SMALL), true);
    pass(f, OUT, SMALL, 4, (uint32_t[4]){8 * n, 8, 100, 56}, false);
    pass(f, ICON, -1, 1, BOX(ICON), false);
    pass(f, OUT, -1, 6, (uint32_t[4]){300, 200, 100, 60}, false);
    pass(f, FOOT, -1, 2, BOX(FOOT), true);
    pass(f, LINE, OUT, 1, BOX(LINE), false);
    pass(f, OUT, FOOT, 6, (uint32_t[4]){0, 0, 480, 32}, false);
    pass(f, ICON, -1, 1, (uint32_t[4]){0, 0, 16, 14}, false);
    pass(f, OUT, -1, 12, (uint32_t[4]){10, 100, 400, 100}, false);
    pass(f, TIP, OUT, 2, BOX(TIP), false);
    kernel(f, OUT, HALF);
    kernel(f, HALF, QUARTER);
    kernel(f, QUARTER, EIGHTH);
    pass(f, SMALL, QUARTER, 5, (uint32_t[4]){0, 0, 112, 64}, false);
    pass(f, SMALL, -1, 1, (uint32_t[4]){4, 4, 40, 20}, false);
    pass(f, OUT, SMALL, 4, (uint32_t[4]){16, 4 * n, 96, 56}, false);
#undef BOX
    f->ok = mfrp_finish(&f->ticket) && f->ok; /* -commit */
}
/* A texture of the picture as the plug-in has it: an IOSurface. 0: the system does not make one of this size. */
static uint32_t made(unsigned t) {
    const uint32_t surface = test_surface(size[t][0], size[t][1]);
    return surface ? mvk_bo_import(surface) : 0;
}
void checks_frame(void) {
    static struct frame f;
    uint8_t *seen[4] = {0};
    uint64_t copied[2] = {0}; /* into textures, batched: without and with direct surfaces */
    uint64_t total = 0;
    for (unsigned i = 0; i < TEXTURES; i++)
        total += bytes(i);
    f.quad = plain_pipeline("v_plain", "f_color");
    f.copy = plain_pipeline("v_full", "f_read");
    size_t length;
    const void *code = metal_bitcode("pectin_generate_mip", &length);
    f.half = mfcs_pipeline_create(code, length, "pectin_generate_mip", NULL, f.why, sizeof f.why);
    const float colours[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}};
    for (unsigned i = 0; i < 4; i++)
        f.colour[i] = colour(colours[i][0], colours[i][1], colours[i][2]);
    for (unsigned config = 0; config < 4; config++) {
        const unsigned on = config & 1, direct = config >> 1;
        mvk_batch_force((int)on);
        mvk_direct_force((int)direct);
        f.ok = f.quad && f.copy && f.half;
        for (unsigned i = 0; i < TEXTURES; i++) {
            struct mvk_bo bo;
            f.texture[i] = made(i);
            const bool have = mvk_bo_get(f.texture[i], &bo);
            expect(have, "a surface for the picture");
            if (have)
                for (uint64_t k = 0; k < bytes(i); k++)
                    ((uint8_t *)bo.map)[k] = (uint8_t)(k * 13 + k / 997 + i * 31);
        }
        for (unsigned n = 0; n < 3; n++) {
            const struct mvk_stats before = mvk_stats;
            picture(&f, n);
            if (!f.ok) printf("  %s\n", f.why);
            expect(f.ok, "a picture");
            if (on) copied[direct] += mvk_stats.texture_in - before.texture_in;
            if (!on) continue;
            const uint64_t jobs = mvk_stats.jobs - before.jobs, in = mvk_stats.target_in - before.target_in,
                           out = mvk_stats.target_out - before.target_out;
            /* each of the targets (all but the last four) once; those that are cleared are not read */
            uint64_t all = 0;
            for (unsigned i = OUT; i <= TIP; i++)
                all += bytes(i);
            if (direct) { /* every target is a surface with rows the GPU can use as they are */
                if (in || out)
                    printf("  picture %u, direct: %llu KB in, %llu KB out\n", n, (unsigned long long)(in >> 10),
                           (unsigned long long)(out >> 10));
                expect(!in && !out, "a surface as a target is not copied");
            }
            if (jobs > 3 || out > all || in > all - bytes(BLUR) - bytes(SMALL) - bytes(FOOT))
                printf("  picture %u: %llu submissions, %llu KB in, %llu KB out of %llu\n", n,
                       (unsigned long long)jobs, (unsigned long long)(in >> 10),
                       (unsigned long long)(out >> 10), (unsigned long long)(all >> 10));
            expect(jobs <= 3, "a picture in at most three submissions");
            expect(out <= all, "no target stored twice");
            expect(in <= all - bytes(BLUR) - bytes(SMALL) - bytes(FOOT),
                   "no target loaded twice, or after a clear");
        }
        seen[config] = malloc(total);
        uint64_t at = 0;
        for (unsigned i = 0; i < TEXTURES; i++) {
            struct mvk_bo bo;
            if (seen[config] && mvk_bo_get(f.texture[i], &bo)) memcpy(seen[config] + at, bo.map, bytes(i));
            at += bytes(i);
            mvk_bo_release(f.texture[i]);
        }
    }
    mvk_batch_force(-1);
    mvk_direct_force(-1);
    for (unsigned config = 1; config < 4; config++) {
        uint64_t at = 0;
        for (unsigned i = 0; i < TEXTURES; i++) {
            const bool same = seen[0] && seen[config] && !memcmp(seen[0] + at, seen[config] + at, bytes(i));
            if (!same) printf("  texture %u differs (batched %u, direct %u)\n", i, config & 1, config >> 1);
            expect(same, "a picture is the same batched and not, direct and not");
            at += bytes(i);
        }
    }
    if (copied[1] >= copied[0])
        printf("  textures copied: %llu KB, direct %llu KB\n", (unsigned long long)(copied[0] >> 10),
               (unsigned long long)(copied[1] >> 10));
    expect(copied[1] < copied[0], "fewer textures are copied");
    for (unsigned config = 0; config < 4; config++)
        free(seen[config]);
    for (unsigned i = 0; i < 4; i++)
        mvk_bo_release(f.colour[i]);
    mfrp_pipeline_destroy(f.quad);
    mfrp_pipeline_destroy(f.copy);
    mfcs_pipeline_destroy(f.half);
}
