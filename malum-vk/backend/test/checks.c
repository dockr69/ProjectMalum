/* What cannot be compared with Metal: memory the caller must not reach, or not lose while it is in use */
#include "../mvk.h"
#include "scene.h"
#include "mvk_plugin.h"
#include "../mvk_pointer.h"
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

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
/* The plug-in fills buffers after the draws that read them, until the pass ends. */
static void filled_late(void) {
    char why[300] = "";
    struct mfrp_pipeline_desc pd = {.vs_name = "v_full", .fs_name = "f_uniform", .rasterization_enabled = 1};
    pd.vs_bitcode = metal_bitcode(pd.vs_name, &pd.vs_size);
    pd.fs_bitcode = metal_bitcode(pd.fs_name, &pd.fs_size);
    pd.color[0].pixel_format = 80;
    pd.color[0].write_mask = 15;
    pd.color[0].src_rgb = pd.color[0].src_a = 1;
    struct mfrp_pipeline *pl = mfrp_pipeline_create(&pd, why, sizeof why);
    for (unsigned offset = 0; offset <= 20; offset += 20) { /* 20 is not aligned for the GPU */
        const uint32_t target = filled(32 * 128, 0), uniform = filled(256, 0);
        const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(target, 80, 128, 2)};
        struct mfrp_pass *p = pl ? mfrp_pass_begin(&d, why, sizeof why) : NULL;
        struct mfrp_draw_state st = {.pipeline = pl, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7};
        st.fs.buffers[0].handle = uniform;
        st.fs.buffers[0].offset = offset;
        const struct mfrp_draw dr = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
        const bool drawn = p && mfrp_draw(p, &st, &dr, why, sizeof why);
        struct mvk_bo bo;
        static const float value[8] = {0, 0, 0, 0, 1, 1, 1, 1};
        if (mvk_bo_get(uniform, &bo)) memcpy((char *)bo.map + offset, value, sizeof value);
        expect(drawn && mfrp_pass_end(p, NULL, why, sizeof why) && all(target, 0xff),
               offset ? "constants filled after the draw, unaligned" : "constants filled after the draw");
        mvk_bo_release(uniform);
        mvk_bo_release(target);
    }
    mfrp_pipeline_destroy(pl);
    if (why[0]) printf("  %s\n", why);
}
/* Sizes whose products do not fit in 32 or 64 bits */
static void huge_kernels(void) {
    static const struct {
        const char *what, *function;
        uint32_t local[3], groups[3], block[2], length;
    } k[] = {
        {"a threadgroup of 2^66 threads", "k_atomic", {1u << 22, 1u << 22, 1u << 22}, {1, 1, 1}, {0}, 128},
        {"a threadgroup of 2^64 threads", "k_atomic", {1u << 31, 1u << 31, 4}, {1, 1, 1}, {0}, 128},
        {"4 GiB of threadgroup buffer", "k_atomic", {8, 1, 1}, {1, 1, 1}, {0}, UINT32_MAX - 7},
        {"an imageblock of 2^32 pixels", "k_imageblock", {16, 16, 1}, {1, 1, 1}, {65536, 65536}, 0},
        {"an imageblock of 16 MiB", "k_imageblock", {16, 16, 1}, {1, 1, 1}, {1024, 1024}, 0},
        {"more threadgroups than the GPU counts", "k_atomic", {8, 1, 1}, {UINT32_MAX, 1, 1}, {0}, 128}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) {
        char why[300] = "";
        size_t size;
        const void *air = metal_bitcode(k[i].function, &size);
        struct mfcs_pipeline *p = mfcs_pipeline_create(air, size, k[i].function, NULL, why, sizeof why);
        struct mfcs_bindings b = {.imageblock_width = k[i].block[0], .imageblock_height = k[i].block[1]};
        b.threadgroup_length[0] = k[i].length;
        expect(p != NULL, k[i].function);
        expect(p && !mfcs_dispatch(p, &b, k[i].groups, k[i].local, NULL, why, sizeof why) && why[0],
               k[i].what);
        mfcs_pipeline_destroy(p);
    }
}
/* A buffer of a heap has the heap's handle, and only its address says where it is. */
static void heaps(void) {
    static const uint32_t p[4] = {0, 64, 0x77777777};
    char why[300] = "";
    size_t size;
    const void *air = metal_bitcode("pectin_fill_buffer", &size);
    struct mfcs_pipeline *k = mfcs_pipeline_create(air, size, "pectin_fill_buffer", NULL, why, sizeof why);
    const uint32_t h = filled(65536, 0), t = filled(65536, 0);
    struct mvk_bo bo, tb;
    if (!k || !mvk_bo_get(h, &bo) || !mvk_bo_get(t, &tb)) return expect(false, "a kernel and a heap");
    expect(bo.address >> 32 && tb.address >= bo.address + bo.size,
           "addresses are above 4 GB and do not overlap");
    struct mfcs_bindings b = {.buffers = {{.handle = h, .va = bo.address + 4096, .offset = 256},
                                          {.bytes = p, .bytes_len = sizeof p}}};
    expect(mfcs_dispatch(k, &b, (uint32_t[3]){1, 1, 1}, (uint32_t[3]){16, 1, 1}, NULL, why, sizeof why),
           "a fill");
    const uint8_t *m = bo.map;
    expect(!m[256] && !m[4351] && m[4352] == 0x77 && m[4415] == 0x77 && !m[4416],
           "it writes at the buffer's place");
    b.buffers[0].va = bo.address + 65536;
    expect(!mfcs_dispatch(k, &b, (uint32_t[3]){1, 1, 1}, (uint32_t[3]){16, 1, 1}, NULL, why, sizeof why),
           "an address behind the memory is refused");
    b.buffers[0].va = bo.address - 4;
    expect(!mfcs_dispatch(k, &b, (uint32_t[3]){1, 1, 1}, (uint32_t[3]){16, 1, 1}, NULL, why, sizeof why),
           "an address before the memory is refused");
    struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(t, 80, 128, 2)};
    d.color[0].va = tb.address + 8192;
    expect(runs(&d), "a pass on a texture of a heap");
    m = tb.map;
    expect(!m[0] && !m[8191] && m[8192] == 255 && m[12287] == 255 && !m[12288],
           "it draws at the texture's place");
    d.color[0].va = tb.address + 65536 - 4;
    expect(!runs(&d), "a texture that leaves the heap is refused");
    mfcs_pipeline_destroy(k);
    mvk_bo_release(h);
    mvk_bo_release(t);
}
/* Buffers and textures a pipeline reaches through argument buffers: the caller reads those and binds what they name.
 * The vertices come from the number the translator would give away first. */
static void argument_buffers(void) {
    static const float corner[4][8] = {{-1, -1, 0, 1}, {1, -1, 0, 1}, {-1, 1, 0, 1}, {1, 1, 0, 1}};
    static const float scale[2][4] = {{1, 1, 1, 1}, {1, 0.5f, 1, 1}}, shift[4] = {0.2f, 0, 0, 0};
    static const uint64_t table[3];
    char why[300] = "";
    struct mfrp_pipeline_desc pd = {.vs_name = "v_table", .fs_name = "f_table", .rasterization_enabled = 1};
    pd.vs_bitcode = metal_bitcode(pd.vs_name, &pd.vs_size);
    pd.fs_bitcode = metal_bitcode(pd.fs_name, &pd.fs_size);
    pd.has_vertex_desc = 1;
    pd.attr[0] = (struct mfrp_vertex_attr){31, 30, 0};
    pd.attr[1] = (struct mfrp_vertex_attr){31, 30, 16};
    pd.layout[30] = (struct mfrp_vertex_layout){32, 1, 1};
    pd.color[0].pixel_format = 80;
    pd.color[0].write_mask = 15;
    pd.color[0].src_rgb = pd.color[0].src_a = 1;
    const uint32_t target = filled(32 * 128, 0), image = filled(32 * 128, 0x66);
    const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(target, 80, 128, 2)};
    struct mfrp_pipeline *pl = mfrp_pipeline_create(&pd, why, sizeof why);
    struct mfrp_pass *p = pl ? mfrp_pass_begin(&d, why, sizeof why) : NULL;
    if (!p) return expect(false, why);
    struct mfrp_draw_state st = {.pipeline = pl, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7};
    const struct mfrp_draw dr = {.primitive = 4, .vertex_count = 4, .instance_count = 1};
    st.vs.buffers[30] = (struct mfcs_buffer){.bytes = corner, .bytes_len = sizeof corner};
    st.vs.buffers[3] = st.fs.buffers[0] = (struct mfcs_buffer){.bytes = table, .bytes_len = sizeof table};
    unsigned slot, buffer, id, found[2] = {0, 0}, images = 0;
    for (unsigned s = 0; s < 2; s++) {
        struct mfcs_buffer *b = s ? st.fs.buffers : st.vs.buffers;
        for (unsigned i = 0; mfrp_pipeline_indirect(pl, s, i, &slot, &buffer, &id); i++, found[s]++) {
            expect(buffer == (s ? 0 : 3) && !b[slot].bytes, "a buffer gets a number nothing else uses");
            b[slot] = id ? (struct mfcs_buffer){.bytes = shift, .bytes_len = sizeof shift}
                         : (struct mfcs_buffer){.bytes = scale, .bytes_len = sizeof scale};
        }
    }
    for (; mfrp_pipeline_indirect_texture(pl, 1, images, &slot, &buffer, &id); images++) {
        expect(!buffer && id == 1, "the texture's place in the argument buffer");
        st.fs.textures[slot] = (struct mfcs_texture){
            .handle = image, .width = 32, .height = 32, .pitch = 128, .pixel_format = 80};
    }
    expect(found[0] == 1 && found[1] == 2 && images == 1, "what the functions reach");
    expect(!mfrp_pipeline_indirect_texture(pl, 0, 0, &slot, &buffer, &id),
           "no texture in the vertex function");
    expect(!mfrp_draw(p, &st, &dr, why, sizeof why),
           "a draw without what the argument buffers name is refused");
    mfrp_pass_abort(p);
    p = mfrp_pass_begin(&d, why, sizeof why);
    st.indirect_bound = 1;
    why[0] = 0;
    expect(p && mfrp_draw(p, &st, &dr, why, sizeof why) && mfrp_pass_end(p, NULL, why, sizeof why), "a draw");
    struct mvk_bo bo;
    bool same = mvk_bo_get(target, &bo);
    for (unsigned i = 0; same && i < 32 * 32; i++) /* 0x66 is 0.4: b 0.4, g 0.2, r 0.4 + 0.2 */
        same = ((uint32_t *)bo.map)[i] == 0x66993366;
    expect(same, "what it draws");
    if (why[0]) printf("  %s\n", why);
    mfrp_pipeline_destroy(pl);
    mvk_bo_release(target);
    mvk_bo_release(image);
}
/* The plug-in's CPU copies of a stencil image */
static void stencil_rows(void) {
    uint8_t image[6 * 8], rows[2 * 5], back[2 * 5];
    memset(image, 0, sizeof image);
    memset(back, 0, sizeof back);
    for (unsigned i = 0; i < sizeof rows; i++)
        rows[i] = (uint8_t)(i + 1);
    const uint32_t pitch = mfrp_s8_pitch(7, 6);
    mfrp_s8_move(image, 7, 6, 2, 3, 4, 2, rows, 5, 0);
    expect(pitch == 8 && !image[3 * 8 + 1] && !memcmp(image + 3 * 8 + 2, rows, 4) && !image[3 * 8 + 6] &&
               !memcmp(image + 4 * 8 + 2, rows + 5, 4) && !image[5 * 8 + 2],
           "stencil rows written");
    mfrp_s8_move(image, 7, 6, 2, 3, 4, 2, back, 5, 1);
    expect(!memcmp(back, rows, 4) && !memcmp(back + 5, rows + 5, 4) && !back[4], "stencil rows read");
}
/* What the plug-in's device layer is made of: buffers, copies by address, an IOSurface's own memory */
static void device_layer(void) {
    uint32_t a, b, c;
    uint64_t at_a, at_b, at_c, size = 0;
    expect(mvk_plugin_open() && mvk_plugin_create(64 * 16, &a, &at_a) &&
               mvk_plugin_create(64 * 16, &b, &at_b),
           "buffers");
    uint32_t *pa = mvk_plugin_map(a, &size), *pb = mvk_plugin_map(b, &size);
    expect(pa && pb && size == 64 * 16 && !mvk_plugin_map(0, &size) && !mvk_plugin_map(9999, &size),
           "their memory");
    for (uint32_t i = 0; i < 256; i++)
        pa[i] = i + 1;
    /* 3 x 2 pixels from (1, 1) of rows of 16 to (2, 3) of rows of 8 */
    struct mvk_plugin_copy copy = {at_a + 4 * 17, at_b + 4 * 26, 16, 8, 3, 2};
    expect(mvk_plugin_copy(&copy), "a copy");
    unsigned wrong = 0;
    for (uint32_t i = 0; i < 256; i++) {
        const uint32_t x = i % 8, y = i / 8;
        wrong += pb[i] != (x >= 2 && x < 5 && y >= 3 && y < 5 ? 18 + (x - 2) + 16 * (y - 3) : 0);
    }
    expect(!wrong, "what it copies");
    copy = (struct mvk_plugin_copy){at_a, at_b, 16, 16, 16, 16};
    expect(mvk_plugin_copy(&copy) && !memcmp(pa, pb, 1024), "a copy of everything");
    copy.dst += 4;
    expect(!mvk_plugin_copy(&copy), "a copy past the end is refused");
    copy = (struct mvk_plugin_copy){at_a, at_b, 8, 16, 16, 1};
    expect(!mvk_plugin_copy(&copy), "a row shorter than the copy is refused");

    const uint32_t id = test_surface(16, 16);
    expect(id && mvk_plugin_import(id, &c, &at_c, &size) && size >= 1024, "a surface");
    uint32_t *seen = test_surface_memory(), *map = mvk_plugin_map(c, &size);
    copy = (struct mvk_plugin_copy){at_a, at_c, 16, 16, 16, 16};
    expect(map && mvk_plugin_copy(&copy) && !memcmp(seen, pa, 1024) && !memcmp(map, pa, 1024),
           "a copy arrives in the surface");
    seen[5] = 0x12345678;
    mvk_plugin_sync(c);
    copy = (struct mvk_plugin_copy){at_c, at_b, 16, 16, 16, 16};
    expect(mvk_plugin_copy(&copy) && pb[5] == 0x12345678, "the CPU's writes to a surface arrive");
    mvk_plugin_release(c);
    expect(!mvk_plugin_import(0, &c, &at_c, &size) && !mvk_plugin_import(0x7ffffff0, &c, &at_c, &size),
           "no such surface");
    copy = (struct mvk_plugin_copy){at_a, at_c, 16, 16, 16, 16};
    expect(!mvk_plugin_copy(&copy), "a released surface is gone");
    mvk_plugin_release(a);
    mvk_plugin_release(b);
}
/* WindowServer drops the measurements of a frame it does not log */
static void measurements(void) {
    struct mfcs_perf_frame frame;
    memset(&frame, 0xff, sizeof frame);
    mfcs_perf_take(&frame);
    unsigned set = 0;
    for (size_t i = 0; i < sizeof frame; i++)
        set += ((const unsigned char *)&frame)[i] != 0;
    expect(!set, "nothing is measured");
    mfcs_perf_take(NULL);
}
/* What the plug-in counts of its own work ends up beside the back end's counts. */
static void stages(void) {
    const struct mvk_stats before = mvk_stats;
    mvk_plugin_count(MVK_STAGE_CLEAR, 5, 100);
    mvk_plugin_count(MVK_STAGE_PRESENT, 7, 200);
    mvk_plugin_count(MVK_STAGE_READ, 3, 0);
    mvk_plugin_count(MVK_STAGE_WRITE, 4, 0);
    expect(mvk_stats.clears - before.clears == 1 && mvk_stats.clear_ns - before.clear_ns == 5 &&
               mvk_stats.cleared - before.cleared == 100,
           "a clear is counted");
    expect(mvk_stats.presents - before.presents == 1 && mvk_stats.present_ns - before.present_ns == 7 &&
               mvk_stats.written - before.written == 200 && mvk_stats.read_ns - before.read_ns == 3 &&
               mvk_stats.write_ns - before.write_ns == 4,
           "a present is counted");
    expect(mvk_stats.encode_ns, "passes were timed");
    expect(!mvk_plugin_clock(), "no clock while the counters are off");
}
/* What counts as a stall: a long stage, and a long but not idle wait for the next picture. */
static void stalls(void) {
    const uint64_t ms = 1000000;
    expect(!mvk_stalled(49 * ms, false) && mvk_stalled(110 * ms, false) && mvk_stalled(5000 * ms, false),
           "a stage of 50 ms or more is a stall");
    expect(!mvk_stalled(33 * ms, true) && mvk_stalled(110 * ms, true) && !mvk_stalled(500 * ms, true),
           "a gap between pictures is one unless the screen was just still");
}
/* The file of compiled pipelines: only what was written whole, by this program, and by its user comes back. */
static void pipeline_file(void) {
    char dir[] = "/tmp/mvk-cache-XXXXXX", path[64];
    if (!mkdtemp(dir)) return expect(false, "a directory for the pipeline file");
    snprintf(path, sizeof path, "%s/p", dir);
    uint8_t in[5000];
    for (unsigned i = 0; i < sizeof in; i++)
        in[i] = (uint8_t)(i * 7);
    size_t size = 0;
    expect(!mvk_cache_read(path, &size), "no pipeline file, no pipelines");
    expect(!mvk_cache_write(path, in, 0), "an empty pipeline file is not written");
    expect(mvk_cache_write(path, in, 100) && mvk_cache_write(path, in, sizeof in), "pipeline file replaced");
    uint8_t *out = mvk_cache_read(path, &size);
    expect(out && size == sizeof in && !memcmp(in, out, size), "pipeline file read back");
    free(out);
    struct stat st;
    expect(!stat(path, &st) && (st.st_mode & 0777) == 0600, "pipeline file is the user's alone");
    chmod(path, 0622);
    expect(!mvk_cache_read(path, &size), "pipeline file others can write is refused");
    chmod(path, 0600);
    const int fd = open(path, O_RDWR);
    for (off_t at = 0; at < st.st_size; at += 37) { /* magic, build, digest, size and content */
        uint8_t b, wrong;
        pread(fd, &b, 1, at);
        wrong = b ^ 0x10;
        pwrite(fd, &wrong, 1, at);
        void *bad = mvk_cache_read(path, &size);
        pwrite(fd, &b, 1, at);
        if (!bad) continue;
        free(bad);
        expect(false, "damaged pipeline file is refused");
        break;
    }
    out = mvk_cache_read(path, &size);
    expect(out != NULL, "repaired pipeline file is read");
    free(out);
    ftruncate(fd, st.st_size - 1);
    expect(!mvk_cache_read(path, &size), "cut off pipeline file is refused");
    close(fd);
    unlink(path);
    rmdir(dir);
}
/* Pipelines made in several threads at once: mfrp_draw_ready answers when it is, and one may be
 * destroyed while it is still being compiled. */
static struct mfrp_pipeline_desc thread_desc[4];
static void *make_pipelines(void *number) {
    const unsigned n = (unsigned)(uintptr_t)number;
    char why[300] = "";
    uintptr_t bad = 0;
    for (unsigned i = 0; i < 8; i++) {
        struct mfrp_pipeline_desc d = thread_desc[(n + i) % 4];
        d.color[0].blend = 1; /* a pipeline of its own for each */
        d.color[0].dst_rgb = (uint8_t)(1 + n);
        d.color[0].dst_a = (uint8_t)(1 + i);
        struct mfrp_pipeline *p = mfrp_pipeline_create(&d, why, sizeof why);
        struct mfrp_draw_state st = {.pipeline = p};
        bad += !p || (i % 3 && mfrp_draw_ready(&st, why, sizeof why) != 1);
        mfrp_pipeline_destroy(p);
    }
    return (void *)bad;
}
static void pipelines_in_threads(void) {
    static const char *const fs[4] = {"f_color", "f_uniform", "f_sample", "f_read"};
    for (unsigned i = 0; i < 4; i++) {
        struct mfrp_pipeline_desc *d = &thread_desc[i];
        *d = (struct mfrp_pipeline_desc){.vs_name = "v_full", .fs_name = fs[i], .rasterization_enabled = 1};
        d->vs_bitcode = metal_bitcode(d->vs_name, &d->vs_size);
        d->fs_bitcode = metal_bitcode(d->fs_name, &d->fs_size);
        d->color[0] = (struct mfrp_color_desc){.pixel_format = 80, .write_mask = 15, .src_rgb = 1, .src_a = 1};
    }
    pthread_t t[6];
    uintptr_t bad = 0;
    for (uintptr_t i = 0; i < 6; i++)
        pthread_create(&t[i], NULL, make_pipelines, (void *)i);
    for (unsigned i = 0; i < 6; i++) {
        void *r;
        pthread_join(t[i], &r);
        bad += (uintptr_t)r;
    }
    expect(!bad, "pipelines made in several threads");
}
/* What a loaded target costs in copies: the box around the scissors, in steps of 16 pixels across. */
static void copied(void) {
    char why[300] = "";
    struct mfrp_pipeline_desc pd = {.vs_name = "v_full", .fs_name = "f_uniform", .rasterization_enabled = 1};
    pd.vs_bitcode = metal_bitcode(pd.vs_name, &pd.vs_size);
    pd.fs_bitcode = metal_bitcode(pd.fs_name, &pd.fs_size);
    pd.color[0].pixel_format = 80;
    pd.color[0].write_mask = 15;
    pd.color[0].src_rgb = pd.color[0].src_a = 1;
    struct mfrp_pipeline *pl = mfrp_pipeline_create(&pd, why, sizeof why);
    static const struct {
        const char *what;
        uint8_t load, draws, scissored;
        uint32_t in, out;
    } k[] = {{"a scissored draw over a loaded target", 1, 1, 1, 16 * 14 * 4, 16 * 14 * 4},
             {"a draw without scissor", 1, 1, 0, 32 * 32 * 4, 32 * 32 * 4},
             {"a cleared target is stored whole", 2, 1, 1, 0, 32 * 32 * 4},
             {"a loaded target nobody draws to", 1, 0, 0, 0, 0}};
    const uint32_t target = filled(32 * 128, 0), uniform = filled(256, 0);
    for (unsigned i = 0; pl && i < sizeof k / sizeof *k; i++) {
        const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(target, 80, 128, k[i].load)};
        const struct mvk_stats before = mvk_stats;
        struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
        struct mfrp_draw_state st = {.pipeline = pl, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7,
                                     .has_scissor = k[i].scissored, .scissor = {3, 5, 11, 14}};
        st.fs.buffers[0].handle = uniform;
        const struct mfrp_draw dr = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
        expect(p && (!k[i].draws || mfrp_draw(p, &st, &dr, why, sizeof why)) &&
                   mfrp_pass_end(p, NULL, why, sizeof why), k[i].what);
        expect(mvk_stats.target_in - before.target_in == k[i].in &&
                   mvk_stats.target_out - before.target_out == k[i].out, k[i].what);
        expect(mvk_stats.passes - before.passes == 1 && mvk_stats.draws - before.draws == k[i].draws, "counted");
    }
    mvk_bo_release(uniform);
    mvk_bo_release(target);
    mfrp_pipeline_destroy(pl);
    if (why[0]) printf("  %s\n", why);
}
/* A desktop frame has dozens of passes: none after the first makes pools again (each is GPU memory of its own). */
static void pools_reused(void) {
    char why[300] = "";
    struct mfrp_pipeline_desc pd = {.vs_name = "v_full", .fs_name = "f_uniform", .rasterization_enabled = 1};
    pd.vs_bitcode = metal_bitcode(pd.vs_name, &pd.vs_size);
    pd.fs_bitcode = metal_bitcode(pd.fs_name, &pd.fs_size);
    pd.color[0].pixel_format = 80;
    pd.color[0].write_mask = 15;
    pd.color[0].src_rgb = pd.color[0].src_a = 1;
    struct mfrp_pipeline *pl = mfrp_pipeline_create(&pd, why, sizeof why);
    const uint32_t target = filled(32 * 128, 0), uniform = filled(256, 0x66);
    const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(target, 80, 128, 1)};
    uint64_t made = 0;
    for (unsigned i = 0; pl && i < 4; i++) {
        struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
        struct mfrp_draw_state st = {.pipeline = pl, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7};
        st.fs.buffers[0].handle = uniform;
        const struct mfrp_draw dr = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
        expect(p && mfrp_draw(p, &st, &dr, why, sizeof why) && mfrp_pass_end(p, NULL, why, sizeof why), "a pass");
        if (!i) made = mvk_stats.pools;
    }
    expect(made && mvk_stats.pools == made, "the later passes use the pools of the first");
    mvk_bo_release(uniform);
    mvk_bo_release(target);
    mfrp_pipeline_destroy(pl);
    if (why[0]) printf("  %s\n", why);
}
/* Anyone can put something at the switch file's place in /private/tmp: nothing there may block or mislead. */
static void switch_file(void) {
    char dir[] = "/tmp/mvk_switch.XXXXXX", file[64], fifo[64], link[64], text[64];
    if (!mkdtemp(dir)) return expect(false, "a directory");
    snprintf(file, sizeof file, "%s/file", dir);
    snprintf(fifo, sizeof fifo, "%s/fifo", dir);
    snprintf(link, sizeof link, "%s/link", dir);
    const int fd = open(file, O_WRONLY | O_CREAT, 0600);
    expect(fd >= 0 && write(fd, "stats", 5) == 5, "a switch file");
    close(fd);
    mvk_switch_read(file, text, sizeof text);
    expect(!strcmp(text, "stats"), "a regular file of ours is read");
    expect(!mkfifo(fifo, 0600), "a FIFO");
    alarm(5); /* an open that blocks ends the test */
    mvk_switch_read(fifo, text, sizeof text);
    alarm(0);
    expect(!text[0], "a FIFO is not read");
    expect(!symlink(file, link), "a link");
    mvk_switch_read(link, text, sizeof text);
    expect(!text[0], "a link is not followed");
    mvk_switch_read(dir, text, sizeof text);
    expect(!text[0], "a directory is not read");
    unlink(file), unlink(fifo), unlink(link), rmdir(dir);
}
/* Passes that may run later share a submission; a target they share is copied once each way. */
static bool queued(const struct mfrp_pass_desc *d, struct mfrp_ticket *ticket) {
    char why[300] = "";
    struct mfrp_pass *p = mfrp_pass_begin(d, why, sizeof why);
    if (!p) return false;
    if (ticket) mfrp_enqueue(p, ticket);
    return mfrp_pass_end(p, NULL, why, sizeof why);
}
static bool pixels(uint32_t handle, uint32_t value) {
    struct mvk_bo bo;
    if (!mvk_bo_get(handle, &bo)) return false;
    for (unsigned i = 0; i < 32 * 32; i++)
        if (((uint32_t *)bo.map)[i] != value) return false;
    return true;
}
static void batched(void) {
    mvk_batch_force(1);
    struct mfrp_ticket t = {0};
    const uint32_t h = filled(32 * 128, 0x5a), other = filled(32 * 128, 0);
    struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(h, 80, 128, 2)};
    const struct mvk_stats before = mvk_stats;
    expect(queued(&d, &t), "a queued clear");
    d.color[0].load = 1;
    expect(queued(&d, &t) && queued(&d, &t), "two queued passes on it");
    expect(mvk_stats.jobs == before.jobs && pixels(h, 0x5a5a5a5au), "nothing has run yet");
    mfrp_wait_cpu(other, 0);
    expect(mvk_stats.jobs == before.jobs, "a wait for another buffer runs nothing");
    mfrp_wait_cpu(h, 0);
    expect(mvk_stats.jobs - before.jobs == 1 && pixels(h, 0xffffffffu), "one submission for three passes");
    expect(mvk_stats.target_in == before.target_in && mvk_stats.target_out - before.target_out == 32 * 128,
           "no copy in after a clear, one copy out");
    expect(mfrp_finish(&t), "nothing failed");

    /* finish and the barriers run what is pending */
    d.color[0].load = 2;
    d.color[0].clear[0] = d.color[0].clear[1] = d.color[0].clear[2] = d.color[0].clear[3] = 0;
    expect(queued(&d, &t) && mfrp_finish(&t) && pixels(h, 0), "finish runs it");
    d.color[0].clear[3] = 1;
    expect(queued(&d, &t), "queued");
    mfrp_desktop_barrier();
    expect(pixels(h, 0xff000000u), "a barrier runs it");

    /* a pass that was not queued has run when it ends, after those before it */
    d.color[0] = attachment(h, 80, 128, 2);
    expect(queued(&d, &t), "queued");
    d.color[0] = attachment(other, 80, 128, 2);
    const uint64_t jobs = mvk_stats.jobs;
    expect(queued(&d, NULL) && pixels(h, 0xffffffffu) && pixels(other, 0xffffffffu) &&
               mvk_stats.jobs == jobs + 1,
           "a pass that was not queued takes the queued ones along");

    /* many passes: memory and pools stay bounded */
    for (unsigned i = 0; i < 100; i++)
        expect(queued(&d, &t), "one of many");
    expect(mfrp_finish(&t), "all of them ran");
    /* a NULL ticket: not queued */
    const uint64_t before_null = mvk_stats.jobs;
    struct mfrp_pass *now = mfrp_pass_begin(&d, (char[300]){0}, 300);
    if (now) mfrp_enqueue(now, NULL);
    expect(now && mfrp_pass_end(now, NULL, (char[300]){0}, 300) && mvk_stats.jobs == before_null + 1,
           "a pass enqueued without a ticket runs when it ends");
    mvk_batch_force(-1);
    mvk_bo_release(h), mvk_bo_release(other);
}
/* Partial draws into one target, sampled in between: memory ends up the same batched and not. */
static struct mfrp_pipeline *plain_pipeline(const char *vs, const char *fs) {
    char why[300] = "";
    struct mfrp_pipeline_desc pd = {.vs_name = vs, .fs_name = fs, .rasterization_enabled = 1};
    pd.vs_bitcode = metal_bitcode(vs, &pd.vs_size);
    pd.fs_bitcode = metal_bitcode(fs, &pd.fs_size);
    if (!strcmp(vs, "v_plain")) {
        pd.has_vertex_desc = 1;
        pd.attr[0] = (struct mfrp_vertex_attr){31, 1, 0};
        pd.attr[1] = (struct mfrp_vertex_attr){31, 1, 16};
        pd.layout[1] = (struct mfrp_vertex_layout){32, 1, 1};
    }
    pd.color[0].pixel_format = 80;
    pd.color[0].write_mask = 15;
    pd.color[0].src_rgb = pd.color[0].src_a = 1;
    return mfrp_pipeline_create(&pd, why, sizeof why);
}
/* into 'target', loaded: a quad of the colour in 'vertices', or what 'source' holds, inside the scissor */
static bool step(struct mfrp_pipeline *pl, uint32_t target, uint32_t vertices, uint32_t source,
                 const uint32_t scissor[4], struct mfrp_ticket *ticket) {
    char why[300] = "";
    const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(target, 80, 128, 1)};
    struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
    struct mfrp_draw_state st = {
        .pipeline = pl, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7, .has_scissor = 1};
    memcpy(st.scissor, scissor, sizeof st.scissor);
    if (vertices) st.vs.buffers[1].handle = vertices;
    if (source)
        st.fs.textures[0] = (struct mfcs_texture){
            .handle = source, .width = 32, .height = 32, .pitch = 128, .pixel_format = 80};
    const struct mfrp_draw dr = {
        .primitive = source ? 3 : 4, .vertex_count = source ? 3 : 4, .instance_count = 1};
    const bool drawn = p && mfrp_draw(p, &st, &dr, why, sizeof why);
    if (!drawn) printf("  %s\n", why);
    if (p) mfrp_enqueue(p, ticket);
    return p && mfrp_pass_end(p, NULL, why, sizeof why) && drawn;
}
static uint32_t colour(float r, float g, float b) {
    const float corner[4][8] = {{-1, -1, 0, 1, r, g, b, 1},
                                {1, -1, 0, 1, r, g, b, 1},
                                {-1, 1, 0, 1, r, g, b, 1},
                                {1, 1, 0, 1, r, g, b, 1}};
    const uint32_t h = mvk_bo_create(sizeof corner);
    struct mvk_bo bo;
    if (mvk_bo_get(h, &bo)) memcpy(bo.map, corner, sizeof corner);
    return h;
}
static void batched_reads(void) {
    enum { SIZE = 32 * 128, TARGETS = 4 };
    static uint8_t seen[2][TARGETS][SIZE];
    struct mfrp_pipeline *quad = plain_pipeline("v_plain", "f_color"),
                         *copy = plain_pipeline("v_full", "f_read");
    const uint32_t red = colour(1, 0, 0), green = colour(0, 1, 0), blue = colour(0, 0, 1);
    const uint32_t all32[4] = {0, 0, 32, 32}, corner[4] = {0, 0, 8, 8}, far[4] = {20, 20, 8, 8},
                   across[4] = {4, 10, 24, 6}, low[4] = {0, 24, 32, 8};
    for (unsigned on = 0; on < 2; on++) {
        mvk_batch_force((int)on);
        struct mfrp_ticket t = {0};
        uint32_t x[TARGETS];
        for (unsigned i = 0; i < TARGETS; i++) {
            x[i] = mvk_bo_create(SIZE);
            struct mvk_bo bo;
            if (mvk_bo_get(x[i], &bo))
                for (unsigned k = 0; k < SIZE; k++)
                    ((uint8_t *)bo.map)[k] = (uint8_t)(k * 7 + i);
        }
        const struct mvk_stats before = mvk_stats;
        bool ok = quad && copy;
        ok = ok && step(quad, x[0], red, 0, corner, &t) && step(quad, x[0], green, 0, far, &t);
        ok = ok && step(copy, x[1], 0, x[0], all32, &t);  /* what the two drew, and what was there */
        ok = ok && step(quad, x[0], blue, 0, across, &t); /* the kept texture of it is old now */
        ok = ok && step(copy, x[2], 0, x[0], all32, &t);
        ok = ok && step(copy, x[3], 0, x[0], low, &t); /* the kept texture serves */
        ok = ok && mfrp_finish(&t);
        expect(ok, "a sequence of passes");
        if (on) {
            expect(mvk_stats.jobs - before.jobs == 1, "one submission for the sequence");
            expect(mvk_stats.kept_textures > before.kept_textures, "an unchanged texture is not read again");
        }
        for (unsigned i = 0; i < TARGETS; i++) {
            struct mvk_bo bo;
            if (mvk_bo_get(x[i], &bo)) memcpy(seen[on][i], bo.map, SIZE);
            mvk_bo_release(x[i]);
        }
    }
    mvk_batch_force(-1);
    for (unsigned i = 0; i < TARGETS; i++)
        expect(!memcmp(seen[0][i], seen[1][i], SIZE),
               i ? "a sampled target is the same batched and not"
                 : "a target drawn in parts is the same batched and not");
    expect(memcmp(seen[0][0], seen[0][2], SIZE) == 0, "the copy shows the target");
    mvk_bo_release(red), mvk_bo_release(green), mvk_bo_release(blue);
    mfrp_pipeline_destroy(quad);
    mfrp_pipeline_destroy(copy);
}
/* The CPU's caches of a surface are flushed for the rows a pass uses, before and after it. */
static void flushed_rows(void) {
    enum { SIDE = 64, PITCH = 4 * SIDE };
    const uint32_t id = test_surface(SIDE, SIDE), h = id ? mvk_bo_import(id) : 0, red = colour(1, 0, 0);
    struct mfrp_pipeline *quad = plain_pipeline("v_plain", "f_color");
    expect(h && quad, "a surface as a buffer");
    for (unsigned on = 0; on < 2 && h && quad; on++) {
        mvk_batch_force((int)on);
        struct mfrp_ticket t = {0};
        char why[300] = "";
        const struct mfrp_pass_desc d = {.width = SIDE, .height = SIDE,
                                         .color[0] = {.pixel_format = 80, .handle = h, .width = SIDE,
                                                      .height = SIDE, .pitch = PITCH, .load = 1, .store = 1}};
        const uint64_t before = mvk_stats.flushed;
        for (unsigned k = 0; k < 2; k++) { /* rows 8 to 16, then 16 to 24 */
            struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
            struct mfrp_draw_state st = {.pipeline = quad, .viewport = {0, 0, SIDE, SIDE, 0, 1},
                                         .depth_compare = 7, .has_scissor = 1, .scissor = {0, 8 + 8 * k, SIDE, 8}};
            st.vs.buffers[1].handle = red;
            const struct mfrp_draw dr = {.primitive = 4, .vertex_count = 4, .instance_count = 1};
            expect(p && mfrp_draw(p, &st, &dr, why, sizeof why), "a draw into the surface");
            if (p) mfrp_enqueue(p, &t);
            expect(p && mfrp_pass_end(p, NULL, why, sizeof why), "a pass into the surface");
        }
        expect(mfrp_finish(&t), "it ran");
        /* unbatched: each pass its rows, before and after; batched: once the rows of both */
        expect(mvk_stats.flushed - before == 2 * 16 * PITCH,
               on ? "batched, the rows of both passes are flushed once" : "only the rows drawn are flushed");
        const uint32_t *pixel = test_surface_memory();
        expect(pixel[SIDE * 8] == 0xffff0000u && pixel[SIDE * 23 + 63] == 0xffff0000u && !pixel[SIDE * 7] &&
                   !pixel[SIDE * 24],
               "what was drawn is in the surface");
    }
    mvk_batch_force(-1);
    mvk_bo_release(h), mvk_bo_release(red);
    mfrp_pipeline_destroy(quad);
}
static _Atomic int barrier_done;
static void *barrier(void *arg) {
    (void)arg;
    mfrp_desktop_barrier();
    barrier_done = 1;
    return NULL;
}
/* WindowServer keeps a pass open over many calls: a barrier of another thread must not wait for its end, and
 * what passes before it drew has to be in memory when it returns, also what the open pass has read. */
static void barrier_meanwhile(void) {
    struct mfrp_pipeline *quad = plain_pipeline("v_plain", "f_color"),
                         *copy = plain_pipeline("v_full", "f_read");
    const uint32_t red = colour(1, 0, 0), a = filled(32 * 128, 0), b = filled(32 * 128, 0);
    const uint32_t all32[4] = {0, 0, 32, 32};
    char why[300] = "";
    mvk_batch_force(1);
    struct mfrp_ticket t = {0};
    expect(quad && copy && step(quad, a, red, 0, all32, &t) && pixels(a, 0), "a pass that is pending");
    const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(b, 80, 128, 1)};
    struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
    struct mfrp_draw_state st = {.pipeline = copy, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7};
    st.fs.textures[0] =
        (struct mfcs_texture){.handle = a, .width = 32, .height = 32, .pitch = 128, .pixel_format = 80};
    const struct mfrp_draw dr = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
    expect(p && mfrp_draw(p, &st, &dr, why, sizeof why), "a pass that stays open and samples the target");
    pthread_t other;
    barrier_done = 0;
    const bool started = !pthread_create(&other, NULL, barrier, NULL);
    for (unsigned i = 0; i < 2000 && !barrier_done; i++)
        usleep(1000);
    expect(started && barrier_done, "a barrier of another thread does not wait for the open pass");
    expect(!barrier_done || pixels(a, 0xffff0000u), "and what was drawn before is in memory");
    if (p) mfrp_enqueue(p, &t);
    expect(p && mfrp_pass_end(p, NULL, why, sizeof why), "the open pass ends");
    if (started) pthread_join(other, NULL);
    expect(mfrp_finish(&t) && pixels(b, 0xffff0000u), "and shows what it read");
    mvk_batch_force(-1);
    mvk_bo_release(a), mvk_bo_release(b), mvk_bo_release(red);
    mfrp_pipeline_destroy(quad);
    mfrp_pipeline_destroy(copy);
    if (why[0]) printf("  %s\n", why);
}
/* The word 'noappgpu' refuses applications the GPU, as a full one does. Writes the switch file only where there is
 * none, and removes what it wrote. */
static void refused_on_request(void) {
    static const char path[] = "/private/tmp/malum_vk";
    const bool before = mvk_plugin_apps();
    const int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) {
        printf("  %s exists: the refusal switch is not tested\n", path);
        return;
    }
    expect(write(fd, "noappgpu", 8) == 8, "a switch file");
    close(fd);
    usleep(1100000); /* switches are read again after a second */
    expect(before && !mvk_plugin_apps(), "applications are refused the GPU on request");
    unlink(path);
    usleep(1100000);
    expect(mvk_plugin_apps(), "and get it again");
}
static void *destroy(void *pipeline) {
    mfrp_pipeline_destroy(pipeline);
    return NULL;
}
/* A pipeline destroyed by another thread while a batch still has to run its draws, pending or still being encoded,
 * lives until they have run. */
static void destroyed_while_pending(void) {
    const uint32_t red = colour(1, 0, 0), a = filled(32 * 128, 0), all32[4] = {0, 0, 32, 32};
    mvk_batch_force(1);
    for (unsigned open = 0; open < 2; open++) {
        struct mfrp_pipeline *quad = plain_pipeline("v_plain", "f_color");
        struct mfrp_ticket t = {0};
        char why[300] = "";
        const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(a, 80, 128, 2)};
        struct mfrp_pass *p = NULL;
        const uint64_t gone = mvk_stats.destroyed;
        if (open) {
            p = mfrp_pass_begin(&d, why, sizeof why);
            struct mfrp_draw_state st = {
                .pipeline = quad, .viewport = {0, 0, 32, 32, 0, 1}, .depth_compare = 7};
            st.vs.buffers[1].handle = red;
            const struct mfrp_draw dr = {.primitive = 4, .vertex_count = 4, .instance_count = 1};
            expect(p && quad && mfrp_draw(p, &st, &dr, why, sizeof why), "a draw of an open pass");
        } else
            expect(quad && step(quad, a, red, 0, all32, &t), "a draw of a pending pass");
        pthread_t other;
        expect(!pthread_create(&other, NULL, destroy, quad) && !pthread_join(other, NULL), "destroyed");
        expect(mvk_stats.destroyed == gone,
               open ? "a pipeline of an open pass outlives its destruction" : "one of a pending pass does");
        if (p) mfrp_enqueue(p, &t);
        if (p) expect(mfrp_pass_end(p, NULL, why, sizeof why), "the open pass ends");
        expect(mfrp_finish(&t) && mvk_stats.destroyed == gone + 1, "and goes when the job has run");
        expect(pixels(a, 0xffff0000u), "having drawn");
    }
    mvk_batch_force(-1);
    mvk_bo_release(a), mvk_bo_release(red);
}
static bool barrier_overtook;
static pthread_t overtaking;
static void overtake(void) {
    mvk_batch_test_point = NULL;
    barrier_done = 0;
    if (pthread_create(&overtaking, NULL, barrier, NULL)) return;
    for (unsigned i = 0; i < 200 && !barrier_done; i++)
        usleep(1000);
    barrier_overtook = barrier_done;
}
/* What a pass drew counts as to be written back only once the pass is in the batch: a barrier of another thread in
 * between would write back an image whose commands have not run. */
static void dirty_with_the_pass(void) {
    struct mfrp_pipeline *quad = plain_pipeline("v_plain", "f_color");
    const uint32_t red = colour(1, 0, 0), a = filled(32 * 128, 0), all32[4] = {0, 0, 32, 32};
    mvk_batch_force(1);
    struct mfrp_ticket t = {0};
    barrier_overtook = true;
    mvk_batch_test_point = overtake;
    expect(quad && step(quad, a, red, 0, all32, &t), "a pass");
    expect(!barrier_overtook, "a barrier of another thread waits until the pass is in the batch");
    pthread_join(overtaking, NULL);
    expect(mfrp_finish(&t) && pixels(a, 0xffff0000u), "and then its pixels are there");
    mvk_batch_force(-1);
    mvk_bo_release(a), mvk_bo_release(red);
    mfrp_pipeline_destroy(quad);
}
static unsigned marks, marked_rows;
static void mark(uint32_t sid, uint32_t w, uint32_t h, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
    (void)sid, (void)w, (void)h, (void)x0, (void)x1;
    marks++;
    marked_rows = y1 - y0;
}
/* A tracked output is reported as drawn when it is: it does not end the batch by itself. */
static void tracked_output(void) {
    const uint32_t a = filled(32 * 128, 0);
    mvk_batch_force(1);
    struct mfrp_ticket t = {0};
    char why[300] = "";
    const struct mfrp_pass_desc d = {.width = 32, .height = 32, .color[0] = attachment(a, 80, 128, 2)};
    const uint64_t jobs = mvk_stats.jobs;
    for (unsigned i = 0; i < 2; i++) {
        struct mfrp_pass *p = mfrp_pass_begin(&d, why, sizeof why);
        if (!p) return expect(false, "a pass");
        mfrp_track_output(p, (struct mfrp_output){.sid = 1, .width = 32, .height = 32, .mark = mark});
        mfrp_enqueue(p, &t);
        expect(mfrp_pass_end(p, NULL, why, sizeof why), "a pass into a tracked output");
    }
    expect(mvk_stats.jobs == jobs && !marks, "queued like any other, and not yet reported");
    mfrp_desktop_barrier();
    expect(mvk_stats.jobs == jobs + 1 && marks == 2 && marked_rows == 32, "reported when the job has run");
    mvk_batch_force(-1);
    mvk_bo_release(a);
}
/* The helper's pointer file: only a whole one of the right owner is believed, and only while it lives. */
static void pointer_write(const char *path, uint32_t seq, int32_t x, uint32_t pixel, size_t cut) {
    struct {
        MalumPointer head;
        uint32_t image[4];
    } f = {{MALUM_POINTER_MAGIC, seq, 1, x, 7, 2, 2, 2, 0, 0}, {pixel, pixel, pixel, pixel}};
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    expect(fd >= 0 && write(fd, &f, sizeof f - cut) == (ssize_t)(sizeof f - cut), "a pointer file");
    close(fd);
}
static void pointer_file(void) {
    char dir[] = "/tmp/mvk_pointer.XXXXXX", file[64], link[64];
    if (!mkdtemp(dir)) return expect(false, "a directory");
    snprintf(file, sizeof file, "%s/file", dir);
    snprintf(link, sizeof link, "%s/link", dir);
    static struct mvk_pointer s;
    const uint64_t second = 1000000000ull, me = geteuid();
    expect(!mvk_pointer_read(file, me, second, &s), "no file, nothing to do");
    pointer_write(file, 2, 5, 0xff0000ffu, 0);
    expect(mvk_pointer_read(file, me, second, &s) && s.head.visible && s.head.x == 5 && s.image[3] == 0xff0000ffu,
           "a pointer is read");
    expect(!mvk_pointer_read(file, me, 2 * second, &s), "unchanged");
    pointer_write(file, 4, 5, 0xff0000ffu, 0);
    expect(!mvk_pointer_read(file, me, 3 * second, &s), "a sign of life changes nothing");
    pointer_write(file, 6, 9, 0xff0000ffu, 0);
    expect(mvk_pointer_read(file, me, 4 * second, &s) && s.head.x == 9, "a movement");
    pointer_write(file, 7, 11, 0xff0000ffu, 0);
    expect(!mvk_pointer_read(file, me, 4 * second, &s) && s.head.x == 9, "half-written is left alone");
    pointer_write(file, 6, 9, 0xff0000ffu, 0);
    expect(mvk_pointer_read(file, me, 8 * second, &s) && !s.head.visible, "a helper that stopped leaves no pointer");
    pointer_write(file, 8, 9, 0xff00ff00u, 0);
    expect(mvk_pointer_read(file, me, 9 * second, &s) && s.head.visible, "back");
    pointer_write(file, 10, 9, 0xff00ff00u, 4);
    expect(mvk_pointer_read(file, me, 10 * second, &s) && !s.head.visible, "a short file is not believed");
    pointer_write(file, 12, 9, 0xff00ff00u, 0);
    expect(mvk_pointer_read(file, me, 11 * second, &s) && s.head.visible, "back again");
    expect(!symlink(file, link) && mvk_pointer_read(link, me, 11 * second, &s) && !s.head.visible,
           "a link is not followed");
    unlink(file), unlink(link), rmdir(dir);
}
unsigned checks(void) {
    pointer_file();
    batched();
    batched_reads();
    barrier_meanwhile();
    destroyed_while_pending();
    dirty_with_the_pass();
    tracked_output();
    refused_on_request();
    flushed_rows();
    switch_file();
    copied();
    pools_reused();
    filled_late();
    pipelines_in_threads();
    pipeline_file();
    device_layer();
    measurements();
    stages();
    stalls();
    argument_buffers();
    stencil_rows();
    heaps();
    huge_kernels();
    padded_stencil();
    levels();
    dont_care();
    released();
    return failed;
}
