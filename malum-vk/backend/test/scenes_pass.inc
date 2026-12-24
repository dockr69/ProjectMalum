/* Scenes of what a pass does between and around its draws. Part of scenes.c. */
static void inside_a_pass(void) {
    simple("barrier", "v_plain", "f_color", BGRA8, 2);
    s.pipeline[1].vs_name = "v_full";
    s.pipeline[1].fs_name = "f_read";
    target(1, RGBA16F, 2);
    s.pipeline[0].fs_name = "f_two";
    quad(0);
    quad(1);
    s.pipeline[1].color[1].write_mask = 0;
    struct mfrp_draw_state *st = draw(3, 0, 3);
    s.draw[2].pipeline = 1;
    s.draw[2].barrier = true;
    st->fs.textures[0] = s.written[1];
    st->has_scissor = 1;
    st->scissor[2] = 16, st->scissor[3] = 32;
    scene_check();
    simple("texture write", "v_plain", "f_write", BGRA8, 2);
    st = quad(0);
    st->fs.textures[1] = s.written[s.textures++] = texture(RGBA16F, W, H, 0);
    scene_check();
    simple("texture write, then read", "v_plain", "f_write", BGRA8, 2);
    s.pipeline[1].vs_name = "v_full";
    s.pipeline[1].fs_name = "f_read";
    st = quad(0);
    const struct mfcs_texture t = texture(RGBA8, W, H, 0);
    st->fs.textures[1] = s.written[s.textures++] = t;
    st = draw(3, 0, 3);
    s.draw[1].pipeline = 1;
    s.draw[1].barrier = true;
    st->fs.textures[0] = t;
    scene_check();
}
static void counting(void) {
    /* Metal's side of a barrier is a new pass, which starts its counts again: entries are not shared across it */
    static const uint8_t entry[3][6] = {{1, 1, 0, 3, 2, 4}, {1, 1, 0, 1, 3, 1}, {2, 0, 2, 2, 8, 2}};
    for (unsigned i = 0; i < 3; i++) {
        simple(i == 0   ? "samples counted, barrier"
               : i == 1 ? "samples counted"
                        : "samples counted, last entry",
               "v_plain", "f_color", BGRA8, 2);
        depth(D32F, 1);
        for (unsigned k = 0; k < 6; k++) {
            quad(k & 1)->depth_compare = k < 3 ? 7 : 1;
            s.count[k] = entry[i][k];
        }
        s.draw[4].barrier = i == 0;
        const uint64_t zero[8] = {0};
        s.counts = memory(zero, sizeof zero);
        scene_check();
    }
}
/* A loaded target is copied only where the scissors reach: the rest of its memory must stay as it was. */
static struct mfrp_draw_state *scissored(unsigned which, uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    struct mfrp_draw_state *st = quad(which);
    st->has_scissor = 1;
    st->scissor[0] = x, st->scissor[1] = y, st->scissor[2] = w, st->scissor[3] = h;
    return st;
}
static void bounded_copies(void) {
    simple("scissored, loaded", "v_plain", "f_color", BGRA8, 1);
    scissored(0, 3, 5, 11, 14);
    scene_check();
    simple("scissored, two boxes apart", "v_plain", "f_color", RGBA16F, 1);
    scissored(0, 1, 2, 5, 3);
    scissored(1, 19, 21, 9, 7);
    scene_check();
    simple("scissored, one draw without", "v_plain", "f_color", BGRA8, 1);
    scissored(0, 1, 2, 5, 3);
    quad(1);
    scene_check();
    simple("scissored, an empty one", "v_plain", "f_color", BGRA8, 1);
    scissored(0, 17, 9, 0, 4);
    scissored(1, 20, 1, 40, 40);
    scene_check();
    simple("scissored, a loaded and a cleared target", "v_plain", "f_two", BGRA8, 1);
    target(1, RGBA16F, 2);
    scissored(0, 7, 9, 3, 2);
    scene_check();
    for (unsigned i = 0; i < 2; i++) {
        simple(i ? "scissored, depth and stencil loaded" : "scissored, depth loaded", "v_plain", "f_color",
               BGRA8, 1);
        depth(i ? D32FS8 : D32F, 1);
        struct mfrp_draw_state *st = scissored(0, 5, 3, 13, 22);
        st->depth_compare = 4;
        st->depth_write = 1;
        s.edge = 32;
        scene_check();
    }
    /* what the second draw reads after the barrier is memory: drawn inside the first box, loaded outside */
    simple("scissored, barrier, then read", "v_plain", "f_color", BGRA8, 1);
    target(1, RGBA16F, 1);
    s.pipeline[0].fs_name = "f_two";
    s.pipeline[1].vs_name = "v_full";
    s.pipeline[1].fs_name = "f_read";
    s.pipeline[1].color[1].write_mask = 0;
    scissored(0, 2, 2, 9, 9);
    struct mfrp_draw_state *st = draw(3, 0, 3);
    s.draw[1].pipeline = 1;
    s.draw[1].barrier = true;
    st->fs.textures[0] = s.written[1];
    st->has_scissor = 1;
    st->scissor[0] = 4, st->scissor[1] = 4, st->scissor[2] = 24, st->scissor[3] = 24;
    scene_check();
}
