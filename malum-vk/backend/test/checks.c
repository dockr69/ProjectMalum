/* What cannot be compared with Metal: memory the caller must not reach, or not lose while it is in use */
#include "../mvk.h"
#include "scene.h"

static unsigned failed;
static void expect(bool ok, const char *what) {
    if (ok) return;
    failed++;
    printf("  FAILED     %s\n", what);
}
static bool all(uint32_t handle, uint8_t value) {
    struct mvk_bo bo;
    if (!mvk_bo_get(handle, &bo)) return false;
    for (uint64_t i = 0; i < bo.size; i++)
        if (((uint8_t *)bo.map)[i] != value) return false;
    return true;
}
static uint32_t filled(uint64_t size, uint8_t value) {
    const uint32_t h = mvk_bo_create(size);
    struct mvk_bo bo;
    if (mvk_bo_get(h, &bo)) memset(bo.map, value, size);
    return h;
}
static struct mfrp_attachment attachment(uint32_t handle, uint32_t format, uint32_t pitch, uint8_t load) {
    return (struct mfrp_attachment){.pixel_format = format,
                                    .handle = handle,
                                    .width = 32,
                                    .height = 32,
                                    .pitch = pitch,
                                    .load = load,
                                    .store = 1,
                                    .clear = {1, 1, 1, 1}};
}
static bool runs(const struct mfrp_pass_desc *d) {
    char why[300];
    struct mfrp_pass *p = mfrp_pass_begin(d, why, sizeof why);
    return p && mfrp_pass_end(p, NULL, why, sizeof why);
}
/* The stencil plane begins after 32 whole rows of depth: with padding it ends later than the last row's pixels. */
static void padded_stencil(void) {
    const uint32_t pitch = 32 * 5 * 4, end = pitch / 5 * 4 * 32 + pitch / 5 * 31 + 32;
    for (unsigned missing = 0; missing < 2; missing++) {
        const uint32_t h = mvk_bo_create(end - missing);
        const struct mfrp_pass_desc d = {.width = 32,
                                         .height = 32,
                                         .depth = attachment(h, 260, pitch, 1),
                                         .stencil = attachment(h, 260, pitch, 1)};
        expect(runs(&d) == !missing, missing ? "a stencil plane past its buffer is refused"
                                             : "a stencil plane that just fits is accepted");
        mvk_bo_release(h);
    }
}
static void levels(void) {
    struct mvk_use u;
    struct mvk_images l = {NULL};
    char why[300];
    const uint32_t h = mvk_bo_create(65536);
    struct mfcs_texture t = {.handle = h, .width = 4, .height = 4, .pitch = 256, .pixel_format = 80};
    for (unsigned k = 1; k < MFCS_MAX_LEVELS; k++)
        t.level_pitch[k] = 256;
    for (t.levels = 3; t.levels < 5; t.levels++) {
        expect(mvk_use_begin(&u, why, sizeof why), "a mvk_use");
        const bool ok = mvk_image_get(&l, &u, mvk_use_commands(&u), &t, VK_IMAGE_USAGE_SAMPLED_BIT, true, why,
                                      sizeof why) != NULL;
        expect(ok == (t.levels == 3), "4 x 4 pixels have three levels");
        mvk_images_drop(&l);
        mvk_use_end(&u);
    }
    mvk_bo_release(h);
}
/* "Don't care" must not show what the GPU's memory held before. */
static void dont_care(void) {
    for (unsigned depth = 0; depth < 2; depth++) {
        const uint32_t a = mvk_bo_create(32 * 160), b = filled(32 * 160, 0x5a);
        struct mfrp_pass_desc d = {.width = 32, .height = 32};
        struct mfrp_attachment *at = depth ? &d.depth : &d.color[0];
        for (unsigned k = 0; k < 8; k++) {
            *at = attachment(a, depth ? 260 : 80, 160, 2);
            if (depth) d.stencil = d.depth;
            expect(runs(&d), "a clear");
            *at = attachment(b, depth ? 260 : 80, 160, 0);
            if (depth) d.stencil = d.depth;
            expect(runs(&d), "a pass that does not care");
            struct mvk_bo bo;
            bool zero = mvk_bo_get(b, &bo);
            for (unsigned i = 0; i < 32 * (depth ? 160 : 128); i++)
                zero &= !((uint8_t *)bo.map)[depth ? i : i / 128 * 160 + i % 128];
            expect(zero, depth ? "depth nobody cares for is 0" : "colour nobody cares for is 0");
        }
        mvk_bo_release(a);
        mvk_bo_release(b);
    }
}
/* The application may release a buffer as soon as it is encoded; its handle then names something else. */
static void released(void) {
    enum { SIZE = 32 * 128 };
    static const float corner[4][8] = {{-1, -1, 0, 1, 1, 1, 1, 1},
                                       {1, -1, 0, 1, 1, 1, 1, 1},
                                       {-1, 1, 0, 1, 1, 1, 1, 1},
                                       {1, 1, 0, 1, 1, 1, 1, 1}};
    char why[300] = "";
    struct mfrp_pipeline_desc pd = {.vs_name = "v_plain", .fs_name = "f_color", .rasterization_enabled = 1};
    pd.vs_bitcode = metal_bitcode(pd.vs_name, &pd.vs_size);
    pd.fs_bitcode = metal_bitcode(pd.fs_name, &pd.fs_size);
    pd.has_vertex_desc = 1;
    pd.attr[0] = (struct mfrp_vertex_attr){31, 1, 0};
    pd.attr[1] = (struct mfrp_vertex_attr){31, 1, 16};
    pd.layout[1] = (struct mfrp_vertex_layout){32, 1, 1};
    pd.color[0].pixel_format = 80;
    pd.color[0].write_mask = 15;
    pd.color[0].src_rgb = pd.color[0].src_a = 1;
    const uint32_t target = filled(SIZE, 0), vertices = filled(sizeof corner, 0);
    struct mvk_bo bo;
    if (mvk_bo_get(vertices, &bo)) memcpy(bo.map, corner, sizeof corner);
    const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(target, 80, 128, 2)};
    struct mfrp_pipeline *pl = mfrp_pipeline_create(&pd, why, sizeof why);
    struct mfrp_pass *p = pl ? mfrp_pass_begin(&d, why, sizeof why) : NULL;
    struct mfrp_draw_state st = {.pipeline = pl, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7};
    st.vs.buffers[1].handle = vertices;
    const struct mfrp_draw dr = {.primitive = 4, .vertex_count = 4, .instance_count = 1};
    expect(p && mfrp_draw(p, &st, &dr, why, sizeof why), "a draw");
    mvk_bo_release(vertices);
    mvk_bo_release(target);
    const uint32_t other[2] = {filled(SIZE, 0x33), filled(SIZE, 0x33)};
    expect(other[0] == target || other[1] == target, "the handle is used again");
    expect(p && mfrp_pass_end(p, NULL, why, sizeof why), "a pass whose buffers were released");
    expect(all(other[0], 0x33) && all(other[1], 0x33), "a pass writes to the memory it was given only");
    mvk_bo_release(other[0]);
    mvk_bo_release(other[1]);
    mfrp_pipeline_destroy(pl);
    if (why[0]) printf("  %s\n", why);
}
unsigned checks(void) {
    padded_stencil();
    levels();
    dont_care();
    released();
    return failed;
}
