/* Video: Y'CbCr in two planes, read as RGB. Metal takes these formats only from surfaces, so the pictures are compared
 * with the arithmetic that was measured on Apple's GPU (mfws.c fetch_ycc2p, host-verify/ycc2p_oracle). */
#include "checks.h"
#include "mfws.h"
#include <math.h>

enum { SIZE = 32, ROW = 80, AT = 64 }; /* rows longer than the picture, and something before it */
struct video {
    uint32_t format, width, height; /* of the chroma plane */
    double kr, kb;
    int full;
    const char *name;
};
static unsigned code(const uint8_t *p, bool ten) {
    return ten ? (unsigned)(p[0] | p[1] << 8) >> 6 : p[0];
}
static void expected(const uint8_t *memory, const struct mfcs_texture *t, unsigned x, unsigned y, double out[3]) {
    const bool ten = t->pixel_format == 505;
    const unsigned bytes = ten ? 2 : 1;
    const double unit = ten ? 1020 : 255;
    const double cx = (x + 0.5) * t->chroma.width / t->width - 0.5, cy = (y + 0.5) * t->chroma.height / t->height - 0.5;
    double v[4] = {code(memory + t->offset + y * t->pitch + x * bytes, ten) / unit, 0, 0, 1};
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            const double wx = i ? cx - floor(cx) : 1 - (cx - floor(cx)), wy = j ? cy - floor(cy) : 1 - (cy - floor(cy));
            const int sx = (int)fmin(fmax(floor(cx) + i, 0), t->chroma.width - 1),
                      sy = (int)fmin(fmax(floor(cy) + j, 0), t->chroma.height - 1);
            for (int c = 0; c < 2; c++)
                v[1 + c] += wx * wy / unit *
                            code(memory + t->chroma.offset + (unsigned)sy * t->chroma.pitch + (unsigned)(sx * 2 + c) * bytes, ten);
        }
    for (int r = 0; r < 3; r++) {
        out[r] = 0;
        for (int k = 0; k < 4; k++)
            out[r] += t->chroma.rgb[r * 4 + k] * v[k];
        out[r] = fmin(fmax(out[r], 0), 1);
    }
}
static bool draw(struct mfrp_pipeline *copy, const struct mfcs_texture *t, uint32_t target, char *why, size_t size) {
    const struct mfrp_pass_desc d = {.width = SIZE, .height = SIZE, .color[0] = attachment(target, 80, SIZE * 4, 1)};
    struct mfrp_pass *p = mfrp_pass_begin(&d, why, size);
    struct mfrp_draw_state st = {.pipeline = copy, .viewport = {0, 0, SIZE, SIZE, 0, 1}, .depth_compare = 7};
    st.fs.textures[0] = *t;
    const struct mfrp_draw dr = {.primitive = 3, .vertex_count = 3, .instance_count = 1};
    if (p && mfrp_draw(p, &st, &dr, why, size)) return mfrp_pass_end(p, NULL, why, size);
    mfrp_pass_abort(p);
    return false;
}
static struct mfcs_texture picture(uint32_t handle, const struct video *v) {
    struct mfcs_texture t = {.handle = handle, .offset = AT, .width = SIZE, .height = SIZE, .pitch = ROW,
                             .pixel_format = v->format};
    t.chroma = (struct mfcs_chroma){.offset = AT + ROW * SIZE, .pitch = ROW, .width = v->width, .height = v->height};
    if (v->format == 503) t.chroma.offset += 2; /* not at a whole word */
    mfws_ycc_matrix(t.chroma.rgb, 0, v->kr, v->kb, v->full);
    return t;
}
static bool right(const uint8_t *memory, const struct mfcs_texture *t, const uint8_t *seen) {
    for (unsigned y = 0; y < SIZE; y++)
        for (unsigned x = 0; x < SIZE; x++) {
            double rgb[3];
            expected(memory, t, x, y, rgb);
            const uint8_t *p = seen + (y * SIZE + x) * 4;
            for (int c = 0; c < 3; c++)
                if (fabs(p[2 - c] - rgb[c] * 255) > 1.01) {
                    printf("  pixel (%u, %u) is %u %u %u, not %.1f %.1f %.1f\n", x, y, p[2], p[1], p[0], rgb[0] * 255,
                           rgb[1] * 255, rgb[2] * 255);
                    return false;
                }
            if (p[3] != 255) return false;
        }
    return true;
}
void checks_ycc(void) {
    static const struct video videos[] = {{500, 16, 16, 0.2126, 0.0722, 0, "4:2:0 video, BT.709"},
                                          {500, 16, 16, 0.299, 0.114, 1, "4:2:0 video, BT.601, full range"},
                                          {502, 16, 32, 0.2126, 0.0722, 0, "4:2:2 video"},
                                          {503, 32, 32, 0.2126, 0.0722, 0, "4:4:4 video"},
                                          {505, 16, 16, 0.2627, 0.0593, 0, "4:2:0 video with 10 bits, BT.2020"}};
    struct mfrp_pipeline *copy = plain_pipeline("v_full", "f_read");
    const uint32_t source = filled(AT + ROW * SIZE * 2 + 4, 0), target = filled(SIZE * SIZE * 4, 0);
    struct mvk_bo from, to;
    char why[300] = "";
    if (!copy || !mvk_bo_get(source, &from) || !mvk_bo_get(target, &to)) {
        expect(false, "memory for a video");
        return;
    }
    for (unsigned i = 0; i < sizeof videos / sizeof *videos; i++) {
        const struct mfcs_texture t = picture(source, &videos[i]);
        /* the second picture is in the same memory: nothing of the first is shown again */
        for (unsigned frame = 0; frame < 2; frame++) {
            for (uint32_t k = 0; k < from.size; k++)
                ((uint8_t *)from.map)[k] = (uint8_t)((k * 2654435761u >> 24) + frame * 77);
            const bool ran = draw(copy, &t, target, why, sizeof why);
            if (!ran) printf("  %s\n", why);
            expect(ran && right(from.map, &t, to.map), videos[i].name);
        }
    }
    struct mfcs_texture t = picture(source, videos);
    t.chroma.width = 0;
    expect(!draw(copy, &t, target, why, sizeof why), "video without its second plane is refused");
    t = picture(source, videos);
    t.chroma.offset = (uint32_t)from.size - ROW * 15 - 30;
    expect(!draw(copy, &t, target, why, sizeof why), "a second plane past its memory is refused");
    mfrp_pipeline_destroy(copy);
    mvk_bo_release(source), mvk_bo_release(target);
}
