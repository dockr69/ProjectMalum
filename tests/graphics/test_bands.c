#include "raster_host.h"
#include <assert.h>

static size_t below(size_t n) {
    return (size_t)rand() % n;
}
static float unit(void) {
    return (float)rand() / (float)RAND_MAX;
}
static float between(float a, float b) {
    return a + (b - a) * unit();
}

typedef struct {
    uint8_t *memory, *cover;
    RvTex t;
} Picture;

static Picture picture(size_t format, int w, int h) {
    Picture p = {0};
    const size_t pitch = (size_t)w * malum_bpp(format) + 16 * below(3);
    /* sometimes the last rows are missing, as in a surface that was cut short */
    const size_t length = pitch * (size_t)h - (below(8) ? 0 : below(pitch * (size_t)h / 4));
    p.memory = malloc(length);
    for (size_t i = 0; i < length; ++i) p.memory[i] = (uint8_t)rand();
    if (format == 115) /* finite halves */
        for (size_t i = 0; i + 1 < length; i += 2) {
            const uint16_t half = (uint16_t)below(0x3c01);
            memcpy(p.memory + i, &half, 2);
        }
    p.t = (RvTex){.base = p.memory, .pitch = pitch, .len = length, .w = w, .h = h, .pf = format};
    if (format == 550 && below(2)) {
        p.t.alphaPitch = (size_t)w + below(5);
        p.t.alphaLen = p.t.alphaPitch * (size_t)h;
        p.cover = malloc(p.t.alphaLen);
        for (size_t i = 0; i < p.t.alphaLen; ++i) p.cover[i] = below(3) ? 255 : (uint8_t)rand();
        p.t.alpha = p.cover;
    }
    p.t.normalized = (int)below(2);
    p.t.linear = (int)below(2);
    p.t.alphaOnly = !below(6);
    return p;
}

static void coordinates(const RvTex *t, float c[4], float w, float h) {
    const float sx = t->normalized ? 1.0f / (float)t->w : 1.0f, sy = t->normalized ? 1.0f / (float)t->h : 1.0f;
    const float x = (float)below((size_t)t->w), y = (float)below((size_t)t->h);
    switch (below(4)) {
    case 0: /* pixel for pixel */
        c[0] = x * sx, c[1] = y * sy, c[2] = (x + w) * sx, c[3] = (y + h) * sy;
        break;
    case 1: /* the whole picture, upside down */
        c[0] = 0, c[1] = (float)t->h * sy, c[2] = (float)t->w * sx, c[3] = 0;
        break;
    case 2: /* any part, also outside */
        for (int i = 0; i < 4; ++i) c[i] = between(-0.5f, 1.5f) * (float)(i & 1 ? t->h : t->w) * (i & 1 ? sy : sx);
        break;
    default: /* one line */
        c[0] = c[2] = x * sx, c[1] = 0.5f * sy, c[3] = 1.05f * (float)t->h * sy;
        break;
    }
}

static unsigned long drawn, staged;

static void one(unsigned seed, int big) {
    srand(seed);
    static const size_t sources[] = {80, 81, 70, 90, 94, 115, 550, 554, 552, 10, 30};
    static const size_t targets[] = {80, 80, 80, 70, 115, 554, 552, 10};
    const int W = big ? 700 : 1 + (int)below(150), H = big ? 400 : 1 + (int)below(150);
    Picture a = picture(sources[below(11)], 1 + (int)below(big ? 900 : 200), 1 + (int)below(big ? 500 : 200));
    Picture b = picture(sources[below(11)], 1 + (int)below(100), 1 + (int)below(100));
    RvRaster R = {.fs = RV_FS_TEX, .wmask = 15, .hasT0 = 1, .t0 = a.t, .t1 = b.t, .vbEdr = 1, .blurEdr = 1};
    R.dstPf = targets[below(8)];
    const size_t bpp = malum_bpp(R.dstPf);
    R.dstPitch = ((size_t)W * bpp + 15 + 16 * below(2)) & ~(size_t)15;
    R.dstLen = R.dstPitch * (size_t)H;
    R.dstW = W, R.dstH = H;
    R.clipX1 = W, R.clipY1 = H;
    if (below(2)) {
        R.clipX0 = (int)below((size_t)W), R.clipY0 = (int)below((size_t)H);
        R.clipX1 = R.clipX0 + (int)below((size_t)(W - R.clipX0) + 1);
        R.clipY1 = R.clipY0 + (int)below((size_t)(H - R.clipY0) + 1);
    }
    switch (below(4)) {
    case 0: break;
    case 1: R.blendOn = 1, R.sRGB = (uint8_t)below(11), R.dRGB = (uint8_t)below(11), R.sA = 1, R.dA = 5; break;
    default: R.blendOn = 1, R.sRGB = R.sA = 1, R.dRGB = R.dA = 5; break;
    }
    if (!below(5)) R.wmask = (uint8_t)below(16);
    if (!below(9)) R.plusD = 1;
    if (!below(9)) R.blendFn = below(2) ? RV_BF_DRK : RV_BF_CDG, R.needDst = 1;
    static const int stages[] = {RV_FS_COLOR, RV_FS_TEX, RV_FS_TEX, RV_FS_TEX_ALPHA, RV_FS_TEX_MASK, RV_FS_SHADOW_ALPHA,
                                 RV_FS_QC, RV_FS_QC, RV_FS_QC, RV_FS_BLUR, RV_FS_GLASS_TEX};
    R.fs = stages[below(sizeof stages / sizeof *stages)];
    R.hasT0 = R.fs != RV_FS_COLOR;
    R.hasT1 = R.fs == RV_FS_TEX_MASK || R.fs == RV_FS_QC || R.fs == RV_FS_GLASS_TEX;
    if (R.fs == RV_FS_TEX_ALPHA) R.t0.alphaOnly = 1;
    if (R.fs == RV_FS_QC) {
        R.qcOp = RV_OP_IMG + (int)below(9);
        static const int inputs[] = {RV_IN_SRC, RV_IN_SRC, RV_IN_ALP, RV_IN_XRG, RV_IN_INV, RV_IN_RRRG, RV_IN_DST};
        R.qcIn0 = inputs[below(7)], R.qcIn1 = inputs[below(7)];
        R.needDst = 1;
        if (!below(3)) R.texFn = below(2) ? RV_TF_LUMC : RV_TF_MIX;
        for (int i = 0; i < 12; ++i) R.tfArg[i] = unit();
    }
    if (R.fs == RV_FS_BLUR) {
        R.t0.normalized = 1;
        R.blurTaps = 1 + (int)below(8), R.blurSym = (int)below(3);
        for (int i = 0; i < 16; ++i) R.blurOff[i] = between(-9, 9) / (float)(i & 1 ? R.t0.h : R.t0.w);
        for (int i = 0; i < 8; ++i) R.blurW[i] = unit() / 8;
    }
    if (R.fs == RV_FS_GLASS_TEX) R.t0.normalized = R.t0.linear = R.t1.normalized = R.t1.linear = 1;

    enum { MOST = 40 };
    RvVert v[6 * MOST];
    uint8_t ok[6 * MOST];
    NSUInteger count = 6 * (1 + (below(2) ? 0 : below(MOST)));
    const int single = below(5) != 0;
    for (NSUInteger k = 0; k < count; k += 6) {
        const float far = big ? 1.0f : between(0.01f, 1);
        float x = between(-0.2f, 1) * (float)W, y = between(-0.2f, 1) * (float)H;
        float w = far * between(0, 1.3f) * (float)W, h = far * between(0, 1.3f) * (float)H;
        if (below(3)) x = rv_floorf(x), y = rv_floorf(y), w = rv_floorf(w) + 1, h = rv_floorf(h) + 1;
        if (count == 6 && below(2)) x = y = 0, w = (float)W, h = (float)H;
        float t0[4], t1[4], color[4] = {1, 1, 1, 1};
        coordinates(&R.t0, t0, w, h), coordinates(&R.t1, t1, w, h);
        if (below(2)) color[3] = unit(), color[0] = color[1] = color[2] = color[3] * unit();
        quad(v + k, x, y, x + w, y + h, t0, t1, color);
        if (!below(6)) /* any triangle, slivers too */
            for (int i = 0; i < 6; ++i)
                v[k + i].x += between(-9, 9), v[k + i].y += below(2) ? 0 : between(-9, 9), v[k + i].g = unit();
        if (!below(12)) { /* far outside the target, where floats are coarser than a pixel */
            const float away = between(1, 9) * (below(2) ? 1e5f : below(2) ? 1e7f : 1e9f);
            for (int i = 0; i < 6; ++i) {
                if (v[k + i].x > x) v[k + i].x += away; else v[k + i].x -= below(2) ? away : 0;
                if (v[k + i].y > y) v[k + i].y += away; else v[k + i].y -= below(2) ? away : 0;
            }
        }
        if (!below(200)) v[k].x = __builtin_nanf("");
        if (!below(200)) v[k].u0 = __builtin_nanf("");
        if (!below(100)) v[k + 1].v0 = 1e25f;
        for (int i = 0; i < 6; ++i) ok[k + i] = below(60) != 0;
    }
    uint8_t *was = aligned_alloc(16, R.dstLen), *now = aligned_alloc(16, R.dstLen);
    for (size_t i = 0; i < R.dstLen; ++i) was[i] = (uint8_t)rand();
    if (R.dstPf == 115)
        for (size_t i = 0; i + 1 < R.dstLen; i += 2) was[i + 1] = was[i + 1] % 0x3c;
    memcpy(now, was, R.dstLen);
    RvRaster S = R;
    if (!below(12) && R.dstPf == 80) { /* the target is also the texture */
        R.t0 = S.t0 = (RvTex){.pitch = R.dstPitch, .len = R.dstLen, .w = W, .h = H, .pf = 80, .normalized = R.t0.normalized};
        R.t0.base = was, S.t0.base = now;
    }
    R.dst = was, S.dst = now;
    const uint32_t tris = raster_plain(&R, v, ok, count, single);
    const uint32_t same = rv_raster_draw(&S, v, ok, count, single, (unsigned)below(8));
    assert(tris == same);
    if (R.pixels != S.pixels || memcmp(was, now, R.dstLen)) {
        printf("seed %u: fs %d op %d in %d %d source %lu target %lu %dx%d: %llu and %llu pixels\n", seed, R.fs, R.qcOp,
               R.qcIn0, R.qcIn1, R.t0.pf, R.dstPf, W, H, R.pixels, S.pixels);
        abort();
    }
    drawn += R.pixels;
    free(was), free(now), free(a.memory), free(a.cover), free(b.memory), free(b.cover);
}

int main(int argc, char **argv) {
    const unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 4000, first = argc > 2 ? (unsigned)atoi(argv[2]) : 0;
    for (unsigned i = first; i < first + rounds; ++i) one(i, i % 8 == 0);
    for (int i = 0; i < RV_STAGE_SLOTS; ++i) staged += gRvStages[i] && gRvStages[i]->bytes[0] && gRvStages[i]->bytes[2];
    assert(staged); /* the copies were in use */
    printf("PASS %u draws in bands, %lu million pixels as in one piece\n", rounds, drawn / 1000000);
}
