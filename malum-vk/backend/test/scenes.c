/* The scenes */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "scene.h"

enum {
    W = 32,
    H = 32,
    BGRA8 = 80,
    RGBA8 = 70,
    RGBA16F = 115,
    RGBA32F = 125,
    D32F = 252,
    S8 = 253,
    D32FS8 = 260
};
struct vertex {
    float position[4], color[4];
};

static uint32_t noise(uint32_t i) {
    i = (i ^ 61) ^ (i >> 16);
    i *= 9;
    i ^= i >> 4;
    i *= 0x27d4eb2d;
    return i ^ (i >> 15);
}
static uint32_t memory(const void *data, uint32_t size) {
    const uint32_t h = ++s.memories;
    s.memory[h] = (struct memory){malloc(size), size};
    if (data)
        memcpy(s.memory[h].data, data, size);
    else
        memset(s.memory[h].data, 0x5a, size);
    return h;
}
static void clear(void) {
    for (unsigned i = 1; i <= s.memories; i++)
        free(s.memory[i].data);
    memset(&s, 0, sizeof s);
}
static unsigned pixel_bytes(uint32_t f) {
    return f == D32F  ? 4
           : f == S8  ? 1
           : f == 250 ? 2
           : f < 20   ? 1
           : f < 50   ? 2
           : f < 100  ? 4
           : f < 120  ? 8
                      : 16;
}
/* a texture in memory of its own, with some bytes before it and at the end of each row */
static struct mfcs_texture texture(uint32_t format, uint32_t w, uint32_t h, uint32_t layers) {
    struct mfcs_texture t = {
        .offset = 256, .width = w, .height = h, .pixel_format = format, .layers = layers};
    t.pitch = format == D32FS8 ? w * 5 : (w * pixel_bytes(format) + 255) & ~255u;
    t.handle = memory(NULL, t.offset + t.pitch * h * (layers ? layers : 1) + 256);
    return t;
}
static struct mfrp_attachment attachment(const struct mfcs_texture *t, uint8_t load) {
    return (struct mfrp_attachment){.pixel_format = t->pixel_format,
                                    .handle = t->handle,
                                    .offset = t->offset,
                                    .width = t->width,
                                    .height = t->height,
                                    .pitch = t->pitch,
                                    .load = load,
                                    .store = 1,
                                    .clear = {0.25, 0.5, 0.75, 1}};
}
/* texels a shader can tell apart; floats stay between 0 and 1 */
static void paint(const struct mfcs_texture *t) {
    uint8_t *p = s.memory[t->handle].data;
    const unsigned n = pixel_bytes(t->pixel_format);
    const bool f32 =
        t->pixel_format == 55 || t->pixel_format == 105 || t->pixel_format == 125 || t->pixel_format == D32F;
    const bool f16 = t->pixel_format == 25 || t->pixel_format == 65 || t->pixel_format == 115;
    for (uint32_t i = t->offset; i + n <= s.memory[t->handle].size; i += f32 ? 4 : f16 ? 2 : 1) {
        const uint32_t v = noise(i);
        const float f = (float)(v & 1023) / 1024;
        const uint16_t half = 0x3000 + (v & 0x7ff);
        if (f32)
            memcpy(p + i, &f, 4);
        else if (f16)
            memcpy(p + i, &half, 2);
        else
            p[i] = (uint8_t)v;
    }
}
static void target(unsigned i, uint32_t format, uint8_t load) {
    const struct mfcs_texture t = texture(format, W, H, 0);
    if (load == 1) paint(&t);
    s.pass.color[i] = attachment(&t, load);
    s.pass.width = W;
    s.pass.height = H;
    s.written[s.textures++] = t;
    for (unsigned k = 0; k < PIPELINES; k++) {
        s.pipeline[k].color[i].pixel_format = format;
        s.pipeline[k].color[i].write_mask = 15;
        s.pipeline[k].color[i].src_rgb = s.pipeline[k].color[i].src_a = 1;
    }
}
static void depth(uint32_t format, uint8_t load) {
    const struct mfcs_texture t = texture(format, W, H, 0);
    uint8_t *p = s.memory[t.handle].data + t.offset;
    const unsigned row = format == D32FS8 ? t.pitch / 5 * 4 : t.pitch;
    for (unsigned y = 0; y < H; y++)
        for (unsigned x = 0; x < W; x++) {
            const float z = (float)x / W;
            const uint16_t z16 = (uint16_t)(z * 65535);
            if (format == S8) p[y * row + x] = (uint8_t)(x + y);
            if (format == 250) memcpy(p + y * row + x * 2, &z16, 2);
            if (format == D32F || format == D32FS8) memcpy(p + y * row + x * 4, &z, 4);
            if (format == D32FS8) p[H * row + y * W + x] = (uint8_t)(x + y);
        }
    struct mfrp_attachment a = attachment(&t, load);
    a.clear[0] = 0.5;
    a.clear[1] = 7;
    const bool z = format != S8, st = format == S8 || format == D32FS8;
    if (z) s.pass.depth = a;
    if (st) s.pass.stencil = a;
    for (unsigned k = 0; k < PIPELINES; k++) {
        if (z) s.pipeline[k].depth_format = format;
        if (st) s.pipeline[k].stencil_format = format;
    }
    s.written[s.textures++] = t;
}
/* buffer 1, four vertices of two float4 */
static void vertices(unsigned pipeline) {
    struct mfrp_pipeline_desc *d = &s.pipeline[pipeline];
    d->has_vertex_desc = 1;
    d->attr[0] = (struct mfrp_vertex_attr){31, 1, 0};
    d->attr[1] = (struct mfrp_vertex_attr){31, 1, 16};
    d->layout[1] = (struct mfrp_vertex_layout){sizeof(struct vertex), 1, 1};
}
static void begin(const char *name, const char *vs, const char *fs) {
    clear();
    snprintf(s.name, sizeof s.name, "%s", name);
    for (unsigned k = 0; k < PIPELINES; k++)
        s.pipeline[k].rasterization_enabled = 1;
    s.pipeline[0].vs_name = vs;
    s.pipeline[0].fs_name = fs;
}
static struct mfrp_draw_state *draw(uint8_t primitive, uint32_t first, uint32_t count) {
    struct mfrp_draw_state *st = &s.draw[s.draws].st;
    st->viewport[2] = W;
    st->viewport[3] = H;
    st->viewport[5] = 1;
    st->depth_compare = 7;
    s.draw[s.draws].d = (struct mfrp_draw){
        .primitive = primitive, .vertex_start = first, .vertex_count = count, .instance_count = 1};
    s.draws++;
    return st;
}
/* two triangles that overlap; pixel-exact edges, z from 0.1 to 0.9 */
static const struct vertex quads[12] = {
    {{-1, -1, 0.1f, 1}, {1, 0, 0, 1}},           {{0.5f, -1, 0.9f, 1}, {0, 1, 0, 0.5f}},
    {{-1, 0.5f, 0.1f, 1}, {0, 0, 1, 0.25f}},     {{0.5f, 0.5f, 0.9f, 1}, {1, 1, 1, 0.75f}},
    {{-0.5f, -0.5f, 0.8f, 1}, {1, 1, 0, 0.5f}},  {{1, -0.5f, 0.2f, 1}, {0, 1, 1, 1}},
    {{-0.5f, 1, 0.8f, 1}, {1, 0, 1, 0.5f}},      {{1, 1, 0.2f, 1}, {0.2f, 0.4f, 0.6f, 0.8f}},
    {{-0.75f, 0.75f, 0.5f, 1}, {1, 0.5f, 0, 1}}, {{0.75f, 0.75f, 0.5f, 1}, {0, 0.5f, 1, 1}},
    {{0, -0.75f, 0.5f, 1}, {0.5f, 1, 0, 1}},     {{0.75f, -0.75f, 0.5f, 1}, {0.5f, 0, 1, 1}}};
static struct mfrp_draw_state *quad(unsigned which) {
    static uint32_t h;
    if (!s.draws) h = memory(quads, sizeof quads);
    struct mfrp_draw_state *st = draw(4, which * 4, 4);
    st->vs.buffers[1].handle = h;
    return st;
}
/* a scene with both quads on one target */
static void simple(const char *name, const char *vs, const char *fs, uint32_t format, uint8_t load) {
    begin(name, vs, fs);
    target(0, format, load);
    vertices(0);
}

static void basics(void) {
    simple("clear", "v_plain", "f_color", BGRA8, 2);
    quad(0);
    scene_check();
    simple("load", "v_plain", "f_color", BGRA8, 1);
    quad(1);
    scene_check();
    simple("two targets", "v_plain", "f_two", BGRA8, 2);
    target(1, RGBA16F, 1);
    quad(0);
    quad(1);
    scene_check();
    simple("a target the function does not write", "v_plain", "f_color", BGRA8, 2);
    target(1, RGBA16F, 1);
    quad(0);
    scene_check();
    simple("smaller pass", "v_plain", "f_color", BGRA8, 1);
    s.pass.width = 20;
    s.pass.height = 12;
    quad(0);
    scene_check();
    simple("triangle", "v_plain", "f_color", RGBA32F, 2);
    s.edge = 12;
    quad(2);
    s.draw[0].d.primitive = 3;
    s.draw[0].d.vertex_count = 3;
    scene_check();
    simple("lines filled", "v_plain", "f_color", BGRA8, 2);
    s.edge = 70;
    quad(0)->fill_lines = 1;
    scene_check();
    simple("discard", "v_plain", "f_discard", BGRA8, 2);
    quad(0);
    scene_check();
    for (unsigned i = 0; i < 6; i++) {
        char n[64];
        snprintf(n, sizeof n, "cull %u winding %u", i % 3, i / 3);
        simple(n, "v_plain", "f_facing", BGRA8, 2);
        for (unsigned k = 0; k < 2; k++) {
            struct mfrp_draw_state *st = quad(k);
            st->cull_mode = i % 3;
            st->winding = i / 3;
        }
        /* the second one turned round by its order */
        s.draw[1].d.primitive = 3;
        s.draw[1].d.vertex_start = 5;
        s.draw[1].d.vertex_count = 3;
        s.edge = 40;
        scene_check();
    }
    simple("scissor", "v_plain", "f_color", BGRA8, 2);
    struct mfrp_draw_state *st = quad(0);
    st->has_scissor = 1;
    st->scissor[0] = 3, st->scissor[1] = 5, st->scissor[2] = 11, st->scissor[3] = 14;
    scene_check();
    simple("viewport", "v_plain", "f_color", BGRA8, 2);
    depth(D32F, 2);
    st = quad(0);
    st->viewport[0] = 8, st->viewport[1] = 4, st->viewport[2] = 16, st->viewport[3] = 24;
    st->viewport[4] = 0.25, st->viewport[5] = 0.5;
    st->depth_write = 1;
    scene_check();
    simple("viewport of negative height", "v_plain", "f_facing", BGRA8, 2);
    st = quad(0);
    st->viewport[1] = H, st->viewport[3] = -H;
    st->cull_mode = 2;
    st->winding = 1;
    scene_check();
    begin("no vertex buffers", "v_full", "f_color");
    target(0, RGBA16F, 0);
    draw(3, 0, 3);
    scene_check();
}
static void halves(void) {
    static const uint16_t h[12] = {0x3400, 0x3800, 0x3a00, 0x3555, 0x3b00, 0x3700, 0x3666, 0x3999, 0x3100}, tiny = 0x1c04;
    for (unsigned i = 0; i < 6; i++) {
        char n[64];
        snprintf(n, sizeof n, "constants of two bytes at %u%s", i * 4, i == 5 ? ", as bytes" : "");
        simple(n, "v_plain", "f_half", RGBA16F, 2);
        struct mfrp_draw_state *st = quad(0);
        st->fs.buffers[0].handle = st->fs.buffers[5].handle = memory(h, sizeof h);
        st->fs.buffers[5].offset = i == 5 ? 0 : i * 4;
        st->fs.buffers[0].offset = i == 5 ? 0 : i / 2 * 4;
        if (i == 5) st->fs.buffers[5] = (struct mfcs_buffer){.bytes = h, .bytes_len = 2};
        scene_check();
    }
    static const uint32_t f[] = {10, 12, 20, 22, 25, 70, 80, 115};
    for (unsigned i = 0; i < sizeof f / sizeof *f; i++) {
        char n[64];
        snprintf(n, sizeof n, "noise of format %u", f[i]);
        simple(n, "v_full", "f_noise", RGBA16F, 2);
        struct mfrp_draw_state *st = draw(3, 0, 3);
        const struct mfcs_texture t = texture(f[i], 32, 32, 0);
        paint(&t);
        st->fs.textures[9] = t;
        st->fs.buffers[5] = (struct mfcs_buffer){.bytes = &tiny, .bytes_len = 2};
        s.slack = 0.001f;
        scene_check();
    }
}
static void shapes(void) {
    static const uint16_t index[] = {0, 4, 1, 5, 2, 6, 3, 7, 0, 4, 4, 5, 7, 6};
    static const float shape[] = {1.75f, 0, 0, -1.75f, -0.875f, 0.875f, 0.125f, 0.125f, 0.125f, 0.125f, 1};
    static const uint16_t pick[4] = {0x3400, 0x3800, 0x3a00, 0x3c00};
    static const char *name[] = {"shape, its rim", "shape, its inside", "shape, both", "shape, picked components"};
    for (unsigned i = 0; i < 4; i++) {
        simple(name[i], "v_shape", i == 3 ? "f_picked" : "f_shape", RGBA8, 2);
        const uint32_t constants = memory(shape, sizeof shape), indices = memory(index, sizeof index);
        for (unsigned k = 0; k < 2; k++) {
            if (i < 2 && k != i) continue;
            struct mfrp_draw *d = &s.draw[s.draws].d;
            struct mfrp_draw_state *st = draw(4, 0, k ? 4 : 10);
            st->vs.buffers[0].handle = constants;
            st->fs.buffers[1] = (struct mfcs_buffer){.bytes = pick, .bytes_len = sizeof pick};
            d->indexed = 1;
            d->index.handle = indices;
            d->index.offset = k ? 20 : 0;
        }
        scene_check();
    }
}
/* Places in memory that are made of values that were interpolated, and single bytes there */
static void letters(void) {
    static struct { float x, y, w, h, first, row; } l[64];
    static uint8_t bytes[200000];
    static const float target[2] = {W, H};
    for (unsigned i = 0; i < sizeof bytes; i++) bytes[i] = (uint8_t)(i * 167 + i / 256 * 31);
    for (unsigned k = 0; k < 4; k++) {
        char n[64];
        snprintf(n, sizeof n, "letters from byte %u", k * 60000);
        simple(n, "v_letter", "f_letter", RGBA16F, 2);
        unsigned c = 0;
        float at = k * 60000 + k;
        for (unsigned y = 0; y + 9 <= H; y += 9)
            for (unsigned x = 0; x + 9 <= W && c < 64; x += 9, c++) {
                l[c].x = x, l[c].y = y, l[c].w = 2 + (c + k) % 8, l[c].h = 5 + c % 5, l[c].first = at, l[c].row = l[c].w;
                at += l[c].w * l[c].h;
            }
        struct mfrp_draw_state *st = draw(4, 0, 4);
        s.draw[0].d.instance_count = c;
        st->vs.buffers[1].handle = memory(l, sizeof l);
        st->vs.buffers[2] = (struct mfcs_buffer){.bytes = target, .bytes_len = sizeof target};
        st->fs.buffers[9].handle = memory(bytes, sizeof bytes);
        scene_check();
    }
}
/* Metal's wide 10-bit format: written with every blending that is supported, cleared, read and filtered */
static void wide(void) {
    static const uint8_t blend[][2] = {{1, 0}, {1, 5}, {4, 5}, {1, 1}, {1, 0}, {0, 4}, {0, 1},
                                       {5, 5}, {2, 1}, {8, 5}, {9, 8}, {10, 1}, {4, 9}};
    for (unsigned i = 0; i < sizeof blend / sizeof *blend; i++) {
        char n[64];
        snprintf(n, sizeof n, "format 554 %s %u", i == 4 ? "cleared" : "blend", i);
        simple(n, "v_plain", "f_color", 554, 2);
        const double clear[4] = {0.25, -0.25, 1.25, 1};
        memcpy(s.pass.color[0].clear, clear, sizeof clear);
        struct mfrp_color_desc *c = &s.pipeline[0].color[0];
        c->blend = i && i != 4;
        c->src_rgb = c->src_a = blend[i][0];
        c->dst_rgb = c->dst_a = blend[i][1];
        quad(0);
        if (i != 4) quad(1);
        if (i > 2) s.slack = 0.01f; /* two roundings */
        scene_check();
    }
    simple("format 554 sampled", "v_full", "f_sample", RGBA16F, 2);
    struct mfrp_draw_state *st = draw(3, 0, 3);
    st->fs.textures[0] = texture(554, 16, 16, 0);
    st->fs.samplers[0] = (struct mfcs_sampler){.min_linear = 1, .mag_linear = 1};
    s.slack = 0.01f;
    scene_check();
}
static void blending(void) {
    /* blend factors, for colour and alpha, and operations */
    for (unsigned i = 0; i < 19 + 19 + 5; i++) {
        char n[64];
        const unsigned src = i < 19   ? i
                             : i < 38 ? 1
                                      : 4,
                       dst = i < 19   ? 5
                             : i < 38 ? i - 19
                                      : 8,
                       op = i < 38 ? 0 : i - 38;
        snprintf(n, sizeof n, "blend %u %u op %u", src, dst, op);
        const bool dual = src > 14 || dst > 14;
        simple(n, "v_plain", dual ? "f_dual" : "f_color", RGBA16F, 1);
        struct mfrp_color_desc *c = &s.pipeline[0].color[0];
        c->blend = 1;
        c->src_rgb = src, c->dst_rgb = dst, c->op_rgb = op;
        c->src_a = dst, c->dst_a = src, c->op_a = op;
        for (unsigned k = 0; k < 2; k++) {
            struct mfrp_draw_state *st = quad(k);
            const float b[4] = {0.2f, 0.4f, 0.6f, 0.8f};
            st->has_blend_color = 1;
            memcpy(st->blend_color, b, sizeof b);
        }
        scene_check();
    }
    for (unsigned m = 1; m < 16; m += m) {
        char n[64];
        snprintf(n, sizeof n, "write mask %u", m);
        simple(n, "v_plain", "f_color", BGRA8, 1);
        s.pipeline[0].color[0].write_mask = m;
        quad(0);
        scene_check();
    }
    simple("framebuffer fetch", "v_plain", "f_fetch", BGRA8, 1);
    quad(0);
    quad(1);
    quad(0);
    scene_check();
    for (unsigned size = W; size <= 256; size *= 2) {
        char n[64];
        snprintf(n, sizeof n, "masks between draws, %u wide", size);
        begin(n, "v_plain", "f_mask");
        s.pipeline[1].vs_name = "v_plain";
        s.pipeline[1].fs_name = "f_masked";
        for (unsigned i = 0; i < 2; i++) {
            target(i, i ? RGBA8 : RGBA16F, 1);
            const struct mfcs_texture t = texture(i ? RGBA8 : RGBA16F, size, size, 0);
            paint(&t);
            s.pass.color[i] = attachment(&t, 1);
            s.written[i] = t;
            vertices(i);
        }
        s.pass.width = s.pass.height = size;
        s.pipeline[1].color[1].write_mask = 0;
        for (unsigned i = 0; i < DRAWS; i++) {
            struct mfrp_draw_state *st = quad(i / 2 % 3);
            st->viewport[2] = st->viewport[3] = size;
            s.draw[i].pipeline = i & 1;
        }
        s.slack = 0.004f;
        scene_check();
    }
}
static void depth_and_stencil(void) {
    static const uint32_t formats[] = {D32F, 250, D32FS8};
    for (unsigned i = 0; i < 24; i++) {
        char n[64];
        snprintf(n, sizeof n, "depth %u compare %u", formats[i / 8], i % 8);
        simple(n, "v_plain", "f_color", BGRA8, 2);
        depth(formats[i / 8], 1);
        s.edge = 32; /* equal depths where the two meet */
        struct mfrp_draw_state *st = quad(0);
        st->depth_compare = i % 8;
        st->depth_write = i % 3 != 0;
        if (i % 8 == 2)
            st->depth_compare = 2, s.pass.depth.load = 2, s.pass.depth.clear[0] = 0.5, s.edge = 34;
        scene_check();
    }
    simple("depth from the function", "v_plain", "f_depth", BGRA8, 2);
    depth(D32F, 1);
    struct mfrp_draw_state *st = quad(0);
    st->depth_compare = 4;
    st->depth_write = 1;
    scene_check();
    simple("depth only", "v_plain", NULL, BGRA8, 1);
    s.pass.color[0].handle = 0;
    s.pass.color[0].pixel_format = s.pipeline[0].color[0].pixel_format = 0;
    s.written[0] = s.written[--s.textures];
    depth(D32F, 2);
    quad(0)->depth_write = 1;
    scene_check();
    for (unsigned i = 0; i < 3; i++) {
        simple(i == 0   ? "depth bias"
               : i == 1 ? "depth bias clamped"
                        : "depth clamp",
               "v_plain", "f_color", BGRA8, 2);
        depth(D32F, 2);
        st = quad(0);
        st->depth_write = 1;
        if (i < 2) st->depth_bias = 1000, st->depth_slope = 2;
        if (i == 1) st->depth_bias_clamp = 0.03f;
        if (i == 2) {
            /* z from -0.5 to 1.5 */
            struct vertex v[4];
            memcpy(v, quads, sizeof v);
            v[0].position[2] = v[2].position[2] = -0.5f;
            v[1].position[2] = v[3].position[2] = 1.5f;
            memcpy(s.memory[s.memories].data, v, sizeof v);
            st->depth_clamp = 1;
        }
        scene_check();
    }
    simple("depth clipped", "v_plain", "f_color", BGRA8, 2);
    depth(D32F, 2);
    quad(0)->depth_write = 1;
    ((struct vertex *)s.memory[s.memories].data)[1].position[2] = 1.5f;
    ((struct vertex *)s.memory[s.memories].data)[3].position[2] = 1.5f;
    s.edge = 40;
    scene_check();
    for (unsigned i = 0; i < 8 + 8 + 2; i++) {
        char n[64];
        const uint32_t f = i & 1 ? D32FS8 : S8;
        snprintf(n, sizeof n,
                 i < 8    ? "stencil %u compare %u"
                 : i < 16 ? "stencil %u operation %u"
                          : "stencil %u masks %u",
                 f, i % 8);
        simple(n, "v_plain", "f_facing", BGRA8, 2);
        depth(f, i == 16 ? 2 : 1);
        for (unsigned k = 0; k < 2; k++) {
            st = quad(k);
            st->stencil_enabled = 1;
            st->stencil_ref_front = 20;
            st->stencil_ref_back = 30;
            if (f == D32FS8) st->depth_compare = 3;
            const struct mfrp_stencil_face a = {i < 8 ? i : 1,         i >= 8 && i < 16 ? i - 8 : 2, 5, 3,
                                                i >= 16 ? 0x1c : 0xff, i >= 16 ? 0x0f : 0xff};
            const struct mfrp_stencil_face b = {
                i < 8 ? 7 - i : 6, 4, i >= 8 && i < 16 ? i - 8 : 6, 7, 0xff, 0xf0};
            st->stencil_front = k ? b : a;
            st->stencil_back = k ? a : b;
        }
        s.edge = 32;
        scene_check();
    }
}
static void vertex_fetch(void) {
    static const uint8_t primitives[] = {0, 1, 2, 3, 4};
    for (unsigned i = 0; i < 15; i++) {
        char n[64];
        snprintf(n, sizeof n, "primitive %u %s", primitives[i % 5],
                 i < 5    ? "plain"
                 : i < 10 ? "16-bit"
                          : "32-bit");
        simple(n, primitives[i % 5] ? "v_plain" : "v_point", primitives[i % 5] ? "f_color" : "f_point",
               RGBA16F, 2);
        s.pipeline[0].topology_class = i % 5 == 0 ? 1 : i % 5 < 3 ? 2 : 3;
        quad(0);
        struct mfrp_draw *d = &s.draw[0].d;
        d->primitive = primitives[i % 5];
        d->vertex_count = 12;
        s.edge = i % 5 == 0 ? 0 : i % 5 < 3 ? 60 : 40;
        if (i >= 5) {
            /* the largest index cuts strips; in lists it is a vertex, so they do not get one */
            const bool strip = i % 5 == 2 || i % 5 == 4;
            uint16_t a[14] = {99, 0, 1, 2, 3, strip ? 0xffff : 4, 4, 5, 6, 7, 8, 9, 10, 11};
            uint32_t b[14];
            for (unsigned k = 0; k < 14; k++)
                b[k] = a[k] == 0xffff ? ~0u : a[k];
            d->indexed = 1;
            d->index_type = i >= 10;
            d->index.handle = i >= 10 ? memory(b, sizeof b) : memory(a, sizeof a);
            d->vertex_start = 1;
        }
        scene_check();
    }
    simple("base vertex and instance", "v_uniform", "f_color", RGBA16F, 2);
    struct mfrp_draw_state *st = quad(0);
    static const float uniform[8] = {0.5f, 0.75f, 1, 1, 0.125f, 0.25f, 0, 0};
    const uint16_t index[6] = {0, 1, 2, 2, 1, 3};
    st->vs.buffers[5] = (struct mfcs_buffer){.bytes = uniform, .bytes_len = sizeof uniform};
    s.draw[0].d = (struct mfrp_draw){.primitive = 3,
                                     .vertex_count = 6,
                                     .instance_count = 3,
                                     .base_instance = 2,
                                     .indexed = 1,
                                     .base_vertex = 4};
    s.draw[0].d.index.handle = memory(index, sizeof index);
    scene_check();
    for (unsigned i = 0; i < 3; i++) {
        simple(i == 0   ? "per instance"
               : i == 1 ? "per second instance"
                        : "dynamic stride",
               "v_instanced", "f_color", RGBA16F, 2);
        static const float offsets[8][4] = {{0, 0},    {0.25f, 0.25f}, {0.5f, 0},
                                            {0, 0.5f}, {0.25f, 0},     {0.5f, 0.5f}};
        static const float color[8] = {0.5f, 1, 0.25f, 1, 9, 9, 9, 9};
        struct mfrp_pipeline_desc *d = &s.pipeline[0];
        d->attr[2] = (struct mfrp_vertex_attr){29, 2, 0};
        d->attr[3] = (struct mfrp_vertex_attr){31, 3, 0};
        d->layout[2] = (struct mfrp_vertex_layout){i == 2 ? MFRP_STRIDE_DYNAMIC : 16, 2, i == 1 ? 2 : 1};
        d->layout[3] = (struct mfrp_vertex_layout){16, 0, 1};
        st = quad(0);
        st->vs.buffers[2].handle = memory(offsets, sizeof offsets);
        st->vs.buffers[3].handle = memory(color, sizeof color);
        if (i == 2) st->vs.buffers[2].attr_stride = 32;
        s.draw[0].d.instance_count = 3;
        s.draw[0].d.base_instance = i == 2 ? 0 : 1;
        scene_check();
    }
    simple("vertices and uniforms as bytes", "v_uniform", "f_uniform", RGBA16F, 2);
    st = quad(0);
    st->vs.buffers[1] = (struct mfcs_buffer){.bytes = quads, .bytes_len = sizeof quads};
    st->vs.buffers[5] = st->fs.buffers[0] =
        (struct mfcs_buffer){.bytes = uniform, .bytes_len = sizeof uniform};
    scene_check();
    for (unsigned i = 0; i < 3; i++) {
        char n[64];
        snprintf(n, sizeof n, "uniforms at offset %u", 16 << i * 2);
        simple(n, "v_uniform", "f_uniform", RGBA16F, 2);
        float data[128];
        for (unsigned k = 0; k < 128; k++)
            data[k] = (float)(noise(k) & 255) / 256;
        st = quad(0);
        st->vs.buffers[5].handle = st->fs.buffers[0].handle = memory(data, sizeof data);
        st->vs.buffers[5].offset = 16u << i * 2;
        st->fs.buffers[0].offset = i == 2 ? 20 : 32; /* 20: no step of any driver */
        scene_check();
    }
    for (unsigned f = 1; f < 56; f++) {
        static const uint8_t integer[] = {1, 2, 3, 13, 14, 15, 36, 37, 38, 39, 45, 49},
                             sign[] = {4, 5, 6, 16, 17, 18, 32, 33, 34, 35, 46, 50};
        const char *vs = "v_attribute_float";
        for (unsigned k = 0; k < sizeof integer; k++) {
            if (integer[k] == f) vs = "v_attribute_uint";
            if (sign[k] == f) vs = "v_attribute_int";
        }
        if (f == 43 || f == 44 || f == 55) continue; /* no such formats; 55: Lavapipe cannot fetch RGB9E5 */
        char n[64];
        snprintf(n, sizeof n, "vertex format %u", f);
        begin(n, vs, "f_value");
        target(0, RGBA32F, 2);
        s.pipeline[0].has_vertex_desc = 1;
        s.pipeline[0].attr[0] = (struct mfrp_vertex_attr){f, 0, 4};
        s.pipeline[0].layout[0] = (struct mfrp_vertex_layout){24, 1, 1};
        uint8_t data[24 * 4];
        for (unsigned k = 0; k < sizeof data; k++)
            data[k] = (uint8_t)noise(k + f);
        for (unsigned k = 0; k < 4; k++) {
            const float v[4] = {(float)k + 0.5f, -3, 1e6f, 0.125f};
            if (f >= 28 && f < 32) memcpy(data + k * 24 + 4, v, 16);
        }
        draw(4, 0, 4)->vs.buffers[0].handle = memory(data, sizeof data);
        scene_check();
    }
    begin("vertex function that only stores", "v_store", NULL);
    target(0, RGBA8, 2);
    s.pipeline[0].rasterization_enabled = 0;
    float in[32];
    for (unsigned k = 0; k < 32; k++)
        in[k] = (float)k;
    st = draw(0, 1, 6);
    st->vs.buffers[0].handle = memory(in, sizeof in);
    st->vs.buffers[1].handle = memory(NULL, sizeof in);
    scene_check();
}
struct probe {
    float scale[2], offset[2], lod, layer;
};
static struct mfrp_draw_state *sample(const char *name, const char *fs, const struct mfcs_texture *t,
                                      const struct mfcs_sampler *q, const struct probe *p) {
    s.pipeline[0].fs_name = fs;
    snprintf(s.name, sizeof s.name, "%s", name);
    struct mfrp_draw_state *st = draw(3, 0, 3);
    st->fs.textures[0] = *t;
    st->fs.samplers[0] = *q;
    st->fs.buffers[0] = (struct mfcs_buffer){.bytes = p, .bytes_len = sizeof *p};
    return st;
}
static void sampling(void) {
    static struct probe p = {{3, 3}, {-1, -1}, 0, 0};
    const struct mfcs_sampler nearest = {.valid = 1, .normalized = 1};
    char n[96];
    /* address modes with both filters, with alpha and without; the exact texel at a boundary may differ */
    for (unsigned i = 0; i < 6 * 2 * 2; i++) {
        const uint32_t format = i >= 12 ? 65 : RGBA8;
        snprintf(n, sizeof n, "sampler address %u %s format %u", i % 6, i / 6 & 1 ? "linear" : "nearest",
                 format);
        begin(n, "v_full", NULL);
        target(0, RGBA16F, 0);
        const struct mfcs_texture t = texture(format, 16, 8, 0);
        paint(&t);
        struct mfcs_sampler q = nearest;
        q.addr_s = i % 6;
        q.addr_t = (i + 1) % 6;
        q.min_linear = q.mag_linear = i / 6 & 1;
        q.border = i % 3;
        s.edge = i / 6 & 1 ? 0 : 64;
        sample(n, "f_sample", &t, &q, &p);
        scene_check();
    }
    for (unsigned i = 0; i < 4; i++) {
        snprintf(n, sizeof n, i < 3 ? "border colour %u" : "clamp to zero, border colour 1", i);
        begin(n, "v_full", NULL);
        target(0, RGBA16F, 0);
        const struct mfcs_texture t = texture(RGBA8, 16, 8, 0);
        paint(&t);
        struct mfcs_sampler q = nearest;
        q.addr_s = q.addr_t = i < 3 ? MFCS_ADDR_CLAMP_BORDER : MFCS_ADDR_CLAMP_ZERO;
        q.border = i % 3 + (i == 3);
        s.edge = 64;
        sample(n, "f_sample", &t, &q, &p);
        scene_check();
    }
    begin("inline sampler", "v_full", NULL);
    target(0, RGBA16F, 0);
    struct mfcs_texture t = texture(RGBA8, 16, 8, 0);
    paint(&t);
    sample("inline sampler", "f_sample_inline", &t, &(struct mfcs_sampler){0}, &p);
    scene_check();
    static struct probe one = {{1, 1}, {0, 0}, 0, 0};
    static struct probe pixels = {{16, 8}, {0, 0}, 0, 0};
    begin("", "v_full", NULL);
    target(0, RGBA16F, 0);
    t = texture(RGBA8, 16, 8, 0);
    paint(&t);
    s.slack = 0.01f;
    sample("pixel coordinates", "f_sample", &t,
           &(struct mfcs_sampler){.valid = 1, .min_linear = 1, .mag_linear = 1}, &pixels);
    scene_check();
    /* 0: zero, 1: one, 2 to 5: red to alpha */
    static const uint32_t swizzles[] = {0x02030405, 0x01000304, 0x05050505, 0x01040302};
    for (unsigned i = 0; i < 4; i++) {
        snprintf(n, sizeof n, "swizzle %08x", swizzles[i]);
        begin(n, "v_full", NULL);
        target(0, RGBA16F, 0);
        t = texture(i == 2 ? D32F : BGRA8, 16, 8, 0);
        paint(&t);
        t.swizzle = swizzles[i];
        if (i == 2) t.swizzle = 0;
        sample(n, "f_sample", &t, &nearest, &one);
        scene_check();
    }
    /* mipmaps */
    for (unsigned i = 0; i < 9; i++) {
        static struct probe mip;
        mip = (struct probe){{1, 1}, {0, 0}, 0.4f * (float)i, 0};
        snprintf(n, sizeof n, "level %.1f filter %u", 0.4 * i, i % 3);
        begin(n, "v_full", NULL);
        target(0, RGBA16F, 0);
        t = (struct mfcs_texture){
            .width = 32, .height = 16, .pitch = 256, .pixel_format = RGBA8, .levels = 4};
        uint32_t end = 256 * 16;
        for (unsigned l = 1; l < 4; l++) {
            t.level_offset[l] = end;
            t.level_pitch[l] = 256;
            end += 256 * (16 >> l);
        }
        t.handle = memory(NULL, end);
        paint(&t);
        struct mfcs_sampler q = {.valid = 1, .normalized = 1, .min_linear = 1, .mag_linear = 1, .mip = i % 3};
        if (i > 6) q.lod_clamp = 1, q.lod_min = 1, q.lod_max = 1.4f;
        s.slack = 0.01f;
        s.edge = 2;
        sample(n, "f_sample_level", &t, &q, &mip);
        scene_check();
    }
    static const struct {
        const char *name, *fs;
        uint8_t kind;
        uint32_t w, layers;
        float layer;
    } kinds[] = {{"array", "f_sample_array", MFCS_TEX_2D_ARRAY, 16, 4, 2},
                 {"array, past the end", "f_sample_array", MFCS_TEX_2D_ARRAY, 16, 4, 9},
                 {"3D", "f_sample_3d", MFCS_TEX_3D, 16, 4, 0.4f},
                 {"cube +x", "f_sample_cube", MFCS_TEX_CUBE, 16, 6, 0},
                 {"cube -z", "f_sample_cube", MFCS_TEX_CUBE, 16, 6, 1},
                 {"cube +y", "f_sample_cube", MFCS_TEX_CUBE, 16, 6, 2}};
    for (unsigned i = 0; i < 6; i++) {
        static struct probe k;
        k = one;
        k.layer = kinds[i].layer;
        begin(kinds[i].name, "v_full", NULL);
        target(0, RGBA16F, 0);
        t = texture(RGBA8, kinds[i].w, kinds[i].w, kinds[i].layers);
        t.kind = kinds[i].kind;
        paint(&t);
        const struct mfcs_sampler q = {
            .valid = 1, .normalized = 1, .min_linear = 1, .mag_linear = 1, .addr_s = 0, .addr_t = 0};
        /* the filter across a cube's edges is the GPU's own */
        s.edge = kinds[i].kind == MFCS_TEX_CUBE ? 130 : 0;
        s.slack = 0.01f;
        sample(kinds[i].name, kinds[i].fs, &t, &q, &k);
        scene_check();
    }
    for (unsigned c = 1; c < 8; c++) {
        snprintf(n, sizeof n, "sample compare %u", c);
        begin(n, "v_full", NULL);
        target(0, RGBA16F, 0);
        t = texture(D32F, 32, 32, 0);
        paint(&t);
        struct mfcs_sampler q = nearest;
        q.compare = c;
        sample(n, "f_compare", &t, &q, &one);
        scene_check();
    }
}
static void formats(void) {
    /* not 11 and 31, 8-bit sRGB with fewer than four channels: Lavapipe lacks them */
    static const uint32_t real[] = {1,  10, 12, 20, 22, 25, 30, 32, 55,  60,  62,  65,  70,
                                    71, 72, 80, 81, 90, 92, 93, 94, 105, 110, 112, 115, 125},
                          whole[] = {13, 23, 33, 53, 63, 73, 91, 103, 113, 123},
                          sign[] = {14, 24, 34, 54, 64, 74, 104, 114, 124};
    const unsigned nr = sizeof real / 4, nw = sizeof whole / 4, ns = sizeof sign / 4;
    for (unsigned i = 0; i < 2 * (nr + nw + ns); i++) {
        const unsigned k = i / 2;
        const uint32_t f = k < nr ? real[k] : k < nr + nw ? whole[k - nr] : sign[k - nr - nw];
        const char *type = k < nr ? "f" : k < nr + nw ? "u" : "i";
        char n[64];
        if (i & 1) {
            if (f == 93) continue; /* Lavapipe cannot draw to it */
            snprintf(n, sizeof n, "draw to format %u", f);
            begin(n, "v_full", *type == 'f' ? "f_color" : *type == 'u' ? "f_out_uint" : "f_out_int");
            target(0, f, 2);
            for (unsigned c = 0; c < 4; c++)
                if (*type != 'f') s.pass.color[0].clear[c] = c + 3;
            draw(3, 0, 3)->viewport[2] = 16;
        } else {
            snprintf(n, sizeof n, "read format %u", f);
            begin(n, "v_full", *type == 'f' ? "f_read" : *type == 'u' ? "f_read_uint" : "f_read_int");
            target(0, RGBA32F, 0);
            const struct mfcs_texture t = texture(f, W, H, 0);
            paint(&t);
            draw(3, 0, 3)->fs.textures[0] = t;
        }
        scene_check();
    }
}
/* Textures of a size that the GPU keeps in tiles, small ones are linear */
static void large(void) {
    static const uint32_t f[] = {1, 10, 25, 30, 55, 65, 70, 80, 90, 115, 125, 554};
    for (unsigned i = 0; i < 2 * sizeof f / sizeof *f; i++) {
        const uint32_t w = i & 1 ? 517 : 1100, h = i & 1 ? 301 : 40;
        char n[64];
        snprintf(n, sizeof n, "read %u x %u of format %u", w, h, f[i / 2]);
        begin(n, "v_full", "f_read");
        target(0, RGBA32F, 0);
        const struct mfcs_texture out = texture(RGBA32F, w, h, 0), t = texture(f[i / 2], w, h, 0);
        s.pass.color[0] = attachment(&out, 0);
        s.pass.width = w;
        s.pass.height = h;
        s.written[s.textures - 1] = out;
        paint(&t);
        struct mfrp_draw_state *st = draw(3, 0, 3);
        st->viewport[2] = w;
        st->viewport[3] = h;
        st->fs.textures[0] = t;
        scene_check();
    }
}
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
static void kernel(const char *name, const char *function, const uint32_t groups[3], const uint32_t local[3],
                   const uint32_t grid[3]) {
    clear();
    snprintf(s.name, sizeof s.name, "%s", name);
    s.kernel = function;
    if (groups) memcpy(s.groups, groups, 12);
    if (grid) memcpy(s.grid, grid, 12);
    memcpy(s.local, local, 12);
}
#define SIZE(...) ((const uint32_t[3]){__VA_ARGS__})
static void kernels(void) {
    static const struct {
        uint32_t local[3], grid[3];
    } shapes[] = {{{8, 8, 1}, {32, 16, 1}},
                  {{8, 8, 1}, {29, 13, 1}},
                  {{5, 3, 2}, {17, 9, 3}},
                  {{64, 1, 1}, {100, 1, 1}},
                  {{32, 32, 1}, {33, 31, 1}}};
    char n[64];
    for (unsigned i = 0; i < 2 * 5; i++) {
        const uint32_t *l = shapes[i / 2].local, *g = shapes[i / 2].grid;
        const uint32_t groups[3] = {(g[0] + l[0] - 1) / l[0], (g[1] + l[1] - 1) / l[1],
                                    (g[2] + l[2] - 1) / l[2]};
        snprintf(n, sizeof n, "positions %u %s", i / 2, i & 1 ? "threads" : "groups");
        kernel(n, "k_ids", i & 1 ? NULL : groups, l, i & 1 ? g : NULL);
        static const uint32_t width = 128;
        s.bind.buffers[0].handle = memory(NULL, 128 * 64 * 4 * 16);
        s.bind.buffers[1] = (struct mfcs_buffer){.bytes = &width, .bytes_len = 4};
        scene_check();
    }
    for (unsigned i = 0; i < 2; i++) {
        kernel(i ? "kernel samples and writes, uneven" : "kernel samples and writes", "k_image",
               SIZE(4, 4, 1), SIZE(8, 8, 1), i ? SIZE(27, 30, 1) : NULL);
        s.bind.textures[0] = texture(BGRA8, 16, 8, 0);
        paint(&s.bind.textures[0]);
        s.bind.textures[1] = s.written[s.textures++] = texture(i ? RGBA8 : RGBA16F, W, H, 0);
        s.bind.samplers[0] =
            (struct mfcs_sampler){.valid = 1, .normalized = 1, .min_linear = 1, .mag_linear = 1};
        s.slack = 0.01f;
        scene_check();
    }
    kernel("kernel reads and writes bytes", "k_bytes", SIZE(8, 1, 1), SIZE(32, 1, 1), NULL);
    static uint8_t bytes[1024];
    for (unsigned k = 0; k < sizeof bytes; k++) bytes[k] = (uint8_t)noise(k);
    s.bind.buffers[0].handle = memory(bytes, sizeof bytes);
    s.bind.buffers[1].handle = memory(bytes, sizeof bytes);
    s.bind.buffers[2].handle = memory(bytes, sizeof bytes);
    s.bind.buffers[3].handle = memory(bytes, 260);
    s.bind.threadgroup_length[0] = 32;
    scene_check();
    kernel("kernel reads and writes one texture", "k_both", SIZE(4, 4, 1), SIZE(8, 8, 1), NULL);
    s.bind.textures[2] = s.written[s.textures++] = texture(RGBA32F, W, H, 0);
    paint(&s.bind.textures[2]);
    scene_check();
    for (unsigned i = 0; i < 2; i++) {
        kernel(i ? "atomics, constants at an offset" : "atomics", "k_atomic", SIZE(8, 1, 1), SIZE(32, 1, 1),
               NULL);
        uint32_t in[512], zero[16] = {0};
        for (unsigned k = 0; k < 512; k++)
            in[k] = noise(k) >> 4;
        s.bind.buffers[0].handle = memory(zero, sizeof zero);
        s.bind.buffers[1].handle = memory(in, sizeof in);
        s.bind.buffers[1].offset = i ? 16 : 0; /* Lavapipe's smallest step; Turnip's is 4 */
        s.bind.threadgroup_length[0] = 128;
        scene_check();
    }
    for (unsigned i = 0; i < 3; i++) {
        kernel(i == 0   ? "imageblock"
               : i == 1 ? "imageblock, uneven"
                        : "imageblock larger than the group",
               "k_imageblock", SIZE(2, 2, 1), i == 2 ? SIZE(12, 8, 1) : SIZE(16, 16, 1),
               i == 1 ? SIZE(28, 30, 1) : NULL);
        s.bind.imageblock_width = s.bind.imageblock_height = 16;
        s.bind.textures[1] = s.written[s.textures++] = texture(RGBA16F, W, H, 0);
        scene_check();
    }
}
/* The plug-in's own kernels, bound as blit_kernels.inc does it */
static void own_kernels(void) {
    static const uint32_t formats[] = {RGBA8, 71, BGRA8, 81, 90, RGBA16F, RGBA32F, 10, 30};
    static const struct mfcs_sampler q = {.valid = 1, .normalized = 1, .min_linear = 1, .mag_linear = 1};
    char n[64];
    for (unsigned i = 0; i < 2 * 9; i++) {
        const uint32_t f = formats[i / 2], w = i & 1 ? 27 : 32, h = i & 1 ? 13 : 16;
        snprintf(n, sizeof n, "mip level of %u x %u format %u", w, h, f);
        kernel(n, "pectin_generate_mip", NULL, SIZE(8, 8, 1), SIZE(w / 2, h / 2, 1));
        s.bind.textures[0] = texture(f, w, h, 0);
        paint(&s.bind.textures[0]);
        s.bind.textures[1] = s.written[s.textures++] = texture(f, w / 2, h / 2, 0);
        s.bind.samplers[0] = q;
        s.slack = 0.01f;
        scene_check();
    }
    kernel("mip level of a 3D texture", "pectin_generate_mip3d", NULL, SIZE(4, 4, 4), SIZE(8, 8, 4));
    s.bind.textures[0] = texture(RGBA8, 16, 16, 8);
    s.bind.textures[0].kind = MFCS_TEX_3D;
    paint(&s.bind.textures[0]);
    s.bind.textures[1] = texture(RGBA8, 8, 8, 4);
    s.bind.textures[1].kind = MFCS_TEX_3D;
    s.written[s.textures++] = s.bind.textures[1];
    s.bind.samplers[0] = q;
    scene_check();
    static const uint32_t ranges[][2] = {{0, 256}, {1, 6}, {3, 1}, {2, 509}, {0, 3}};
    for (unsigned i = 0; i < 5; i++) {
        static uint32_t p[4];
        memcpy(p, (uint32_t[4]){ranges[i][0], ranges[i][1], 0xa7a7a7a7}, 16);
        snprintf(n, sizeof n, "fill %u bytes from %u", p[1], p[0]);
        kernel(n, "pectin_fill_buffer", NULL, SIZE(64, 1, 1), SIZE((p[0] + p[1] + 3) / 4, 1, 1));
        s.bind.buffers[0].handle = memory(NULL, 1024);
        s.bind.buffers[0].offset = 16;
        s.bind.buffers[1] = (struct mfcs_buffer){.bytes = p, .bytes_len = sizeof p};
        scene_check();
    }
    /* destination and source byte, bytes per row, rows, pitches */
    static const uint32_t copies[][6] = {
        {0, 0, 64, 8, 64, 64}, {1, 2, 33, 7, 41, 38}, {3, 0, 2, 9, 3, 5}, {2, 3, 1, 1, 0, 0}};
    for (unsigned i = 0; i < 4; i++) {
        static uint32_t p[8];
        const uint32_t *c = copies[i], words = (c[2] + 6) / 4;
        memcpy(p, (uint32_t[8]){c[0], c[1], c[2], c[3], c[4], c[5], words}, sizeof p);
        snprintf(n, sizeof n, "copy %u rows of %u bytes, %u to %u", c[3], c[2], c[1], c[0]);
        kernel(n, "pectin_copy_bytes", NULL, SIZE(8, 8, 1), SIZE(words, c[3], 1));
        uint32_t in[256];
        for (unsigned k = 0; k < 256; k++)
            in[k] = noise(k);
        s.bind.buffers[0].handle = memory(NULL, 1024);
        s.bind.buffers[1].handle = memory(in, sizeof in);
        s.bind.buffers[2] = (struct mfcs_buffer){.bytes = p, .bytes_len = sizeof p};
        scene_check();
    }
}
void scenes(void) {
    basics();
    blending();
    wide();
    halves();
    letters();
    shapes();
    depth_and_stencil();
    vertex_fetch();
    sampling();
    formats();
    large();
    inside_a_pass();
    counting();
    kernels();
    own_kernels();
    clear();
}
