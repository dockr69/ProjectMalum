#include <stdlib.h>
#include "present.h"
#include <assert.h>
#include <stdio.h>

static void one_by_one(size_t count, void *context, void (*work)(void *, size_t)) {
    for (size_t i = count; i-- > 0;) /* in no particular order */
        work(context, i);
}

static size_t below(size_t n) {
    return (size_t)rand() % n;
}

/* A sequence of pictures through one MalumPresented: after each, the display has the bytes malum_blit() gives. */
static void sequence(size_t sw, size_t sh, size_t format, bool planar, MalumLayer layer, MalumClip clip, size_t dw,
                     size_t dh) {
    enum { BUFFERS = 3 };
    const size_t sp = sw * malum_bpp(format) + 24, dp = dw * 4 + 12;
    uint8_t *source[BUFFERS], *cover = malloc((sw + 3) * sh), *a = malloc(dp * dh), *b = malloc(dp * dh);
    uint8_t *picture = malloc(sp * sh);
    for (size_t i = 0; i < BUFFERS; ++i) source[i] = malloc(sp * sh);
    for (size_t i = 0; i < sp * sh; ++i) picture[i] = (uint8_t)rand();
    memset(cover, 255, (sw + 3) * sh);
    memset(a, 77, dp * dh), memset(b, 77, dp * dh);
    const MalumBitmap da = {a, dp, dp * dh, dw, dh, 80};
    MalumBitmap db = da;
    db.base = b;
    const MalumCoverage alpha = planar ? (MalumCoverage){cover, sw + 3, (sw + 3) * sh} : (MalumCoverage){0};
    MalumPresented shown = {0};
    for (size_t frame = 0; frame < 24; ++frame) {
        for (size_t n = below(3); n-- > 0;) { /* a changed rectangle, often a single pixel */
            const size_t x = below(sw), y = below(sh), w = below(2) ? 1 : 1 + below(sw - x), h = 1 + below(sh - y);
            for (size_t row = y; row < y + h; ++row)
                for (size_t i = 0; i < w * malum_bpp(format); ++i)
                    picture[row * sp + x * malum_bpp(format) + i] = (uint8_t)rand();
        }
        if (planar && frame % 5 == 4) cover[below((sw + 3) * sh)] = (uint8_t)rand();
        memcpy(source[frame % BUFFERS], picture, sp * sh);
        const MalumBitmap src = {source[frame % BUFFERS], sp, sp * sh, sw, sh, format};
        const uint64_t generation = frame / 10;
        if (frame && frame % 10 == 0) memset(b, 1, dp * dh), memset(a, 1, dp * dh); /* a new mapping */
        if (frame == 17) memset(b, 1, dp * dh), memset(a, 1, dp * dh);             /* someone else drew */
        malum_blit(da, src, alpha, layer, clip, false);
        assert(malum_present(&shown, db, src, alpha, layer, clip, generation, frame == 17, one_by_one) >= 0);
        assert(!memcmp(a, b, dp * dh));
    }
    for (size_t i = 0; i < BUFFERS; ++i) free(source[i]);
    free(cover), free(a), free(b), free(picture), free(shown.picture), free(shown.changed);
}

static void writes_little(void) {
    enum { W = 192, H = 128 };
    uint32_t *s = calloc(W * H, 4), *d = calloc(4 * W * H, 4);
    const MalumBitmap src = {(uint8_t *)s, 4 * W, 4 * W * H, W, H, 80};
    const MalumBitmap dst = {(uint8_t *)d, 8 * W, 16 * W * H, 2 * W, 2 * H, 80};
    const MalumLayer layer = {0, 0, 2 * W, 2 * H};
    const MalumClip clip = {0, 0, 2 * W, 2 * H};
    MalumPresented shown = {0};
    const ptrdiff_t band = 4 * W * H / MALUM_PRESENT_REFRESH;
    assert(malum_present(&shown, dst, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one) == 4 * W * H);
    assert(malum_present(&shown, dst, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one) == band);
    s[100 * W + 50] = 5;
    const ptrdiff_t written = malum_present(&shown, dst, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one);
    assert(written > band && written <= band + 6 * 10);
    /* what something else drew is gone after one round of the refresh bands */
    d[7 * W + 3] = 99;
    for (int i = 0; i < MALUM_PRESENT_REFRESH; ++i)
        malum_present(&shown, dst, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one);
    assert(!d[7 * W + 3]);
    free(s), free(d), free(shown.picture), free(shown.changed);
}

int main(void) {
    static const size_t formats[] = {80, 81, 70, 90, 94, 115, 550, 552, 554};
    const MalumClip all = {0, 0, (size_t)-1, (size_t)-1};
    for (size_t f = 0; f < sizeof formats / sizeof *formats; ++f) {
        const size_t n = formats[f];
        sequence(64, 36, n, n == 550, (MalumLayer){0, 0, 128, 72}, all, 128, 72); /* 1080p to 4K */
        sequence(64, 36, n, n == 550, (MalumLayer){0, 0, 64, 36}, all, 64, 36);   /* 1:1 */
        sequence(61, 35, n, false, (MalumLayer){7, 5, 100, 49}, all, 128, 72);    /* letterbox */
        sequence(64, 36, n, n == 550, (MalumLayer){3, 2, 31, 17}, (MalumClip){9, 4, 30, 90}, 40, 25);
        sequence(200, 90, n, false, (MalumLayer){0, 0, 37, 11}, all, 37, 11);     /* much smaller */
        sequence(33, 20, n, false, (MalumLayer){5, 1, 66, 51}, (MalumClip){8, 2, 61, 44}, 80, 52);
        sequence(5, 1, n, false, (MalumLayer){0, 0, 9, 11}, all, 7, 6);
        sequence(3, 4, n, false, (MalumLayer){0, 0, 6, 8}, all, 6, 8);
        sequence(5, 4, n, false, (MalumLayer){9, 0, 9, 11}, all, 7, 6);           /* outside */
    }
    writes_little();
    puts("PASS presenting only what changed leaves the display as a full malum_blit does");
}
