/* Surfaces as linear images (off: 'nodirect'): the same pixels as with copies, and no copies of targets. */
#include "checks.h"

/* Draws into a target that the same pass reads: what was there before the pass is read, as with copies. */
static void feedback(void) {
    uint8_t seen[2][64 * 64 * 4];
    struct mfrp_pipeline *copy = plain_pipeline("v_full", "f_read");
    for (unsigned on = 0; on < 2; on++) {
        mvk_direct_force((int)on);
        const uint32_t surface = test_surface(64, 64);
        const uint32_t handle = mvk_bo_import(surface);
        struct mvk_bo bo;
        const bool have = copy && mvk_bo_get(handle, &bo);
        expect(have, "a surface as a buffer");
        if (!have) break;
        for (unsigned i = 0; i < sizeof seen[0]; i++)
            ((uint8_t *)bo.map)[i] = (uint8_t)(i * 7 + i / 251);
        struct mfrp_pass_desc d = {.width = 64, .height = 64};
        d.color[0] = (struct mfrp_attachment){
            .pixel_format = 80, .handle = handle, .width = 64, .height = 64, .pitch = 256, .load = 1, .store = 1};
        char why[300] = "";
        struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
        struct mfrp_draw_state st = {.pipeline = copy, .viewport = {0, 0, 64, 32, 0, 1}, .depth_compare = 7};
        st.fs.textures[0] =
            (struct mfcs_texture){.handle = handle, .width = 64, .height = 64, .pitch = 256, .pixel_format = 80};
        const struct mfrp_draw dr = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
        const bool ran = p && mfrp_draw(p, &st, &dr, why, sizeof why) && mfrp_pass_end(p, NULL, why, sizeof why);
        if (!ran) printf("  %s\n", why);
        expect(ran, "a pass that reads its own target");
        memcpy(seen[on], bo.map, sizeof seen[on]);
        mvk_bo_release(handle);
    }
    mvk_direct_force(-1);
    expect(!memcmp(seen[0], seen[1], sizeof seen[0]), "a target that is read is read as with copies");
    mfrp_pipeline_destroy(copy);
}

/* A picture narrower than the surface's rows: read where it is, or copied, the same */
static void long_rows(void) {
    struct mfrp_pipeline *copy = plain_pipeline("v_full", "f_read");
    uint32_t seen[2][32 * 32];
    const uint32_t handle = mvk_bo_import(test_surface(112, 64)), target = filled(32 * 128, 0);
    struct mvk_bo bo, to;
    const bool have = copy && mvk_bo_get(handle, &bo) && mvk_bo_get(target, &to);
    expect(have, "a surface with long rows");
    for (unsigned i = 0; have && i < 112 * 64 * 4; i++)
        ((uint8_t *)bo.map)[i] = (uint8_t)(i * 5 + i / 449);
    if (have) mvk_bo_sync(&bo);
    for (unsigned on = 0; have && on < 2; on++) {
        mvk_direct_force((int)on);
        const uint64_t copied = mvk_stats.texture_in;
        const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(target, 80, 128, 1)};
        char why[300] = "";
        struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
        struct mfrp_draw_state st = {.pipeline = copy, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7};
        st.fs.textures[0] =
            (struct mfcs_texture){.handle = handle, .width = 50, .height = 64, .pitch = 448, .pixel_format = 80};
        const struct mfrp_draw dr = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
        const bool ran = p && mfrp_draw(p, &st, &dr, why, sizeof why) && mfrp_pass_end(p, NULL, why, sizeof why);
        expect(ran, "a pass that reads it");
        if (on && mvk_surface_pitch) expect(mvk_stats.texture_in == copied, "without a copy");
        memcpy(seen[on], to.map, sizeof seen[on]);
    }
    mvk_direct_force(-1);
    expect(have && !memcmp(seen[0], seen[1], sizeof seen[0]), "long rows are read as with a copy");
    mvk_bo_release(handle), mvk_bo_release(target);
    mfrp_pipeline_destroy(copy);
}

void checks_direct(void) {
    feedback();
    long_rows();
}
