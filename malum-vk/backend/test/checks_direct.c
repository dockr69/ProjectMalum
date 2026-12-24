/* Surfaces as linear images (the switch 'direct'): the same pixels as with copies, and no copies of targets. */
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

void checks_direct(void) {
    feedback();
}
