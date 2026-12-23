#include "scale.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* malum_scale_rows() in strips against malum_blit(): every byte of the target, the ones outside the clip too */
static void same(size_t sw, size_t sh, size_t format, bool planar, MalumLayer layer, MalumClip clip, size_t dw, size_t dh,
                 size_t strips) {
    const size_t sp = sw * malum_bpp(format) + 24, dp = dw * 4 + 12;
    uint8_t *source = malloc(sp * sh), *cover = malloc((sw + 3) * sh), *a = malloc(dp * dh), *b = malloc(dp * dh);
    for (size_t i = 0; i < sp * sh; ++i) source[i] = (uint8_t)rand();
    for (size_t i = 0; i < (sw + 3) * sh; ++i) cover[i] = rand() % 3 ? 255 : (uint8_t)rand();
    memset(a, 77, dp * dh);
    memset(b, 77, dp * dh);
    MalumBitmap src = {source, sp, sp * sh, sw, sh, format}, da = {a, dp, dp * dh, dw, dh, 80}, db = da;
    db.base = b;
    const MalumCoverage alpha = planar ? (MalumCoverage){cover, sw + 3, (sw + 3) * sh} : (MalumCoverage){0};
    malum_blit(da, src, alpha, layer, clip, false);
    if (malum_scale_area(&db, &src, layer, &clip)) {
        void *memory = malloc(malum_scaler_bytes(src.width, db.width));
        const size_t rows = clip.bottom - clip.top;
        for (size_t i = 0; i < strips; ++i)
            malum_scale_rows(db, src, alpha, layer, clip, clip.top + rows * i / strips,
                             clip.top + rows * (i + 1) / strips, memory);
        free(memory);
    }
    assert(!memcmp(a, b, dp * dh));
    free(source), free(cover), free(a), free(b);
}

int main(void) {
    static const size_t formats[] = {80, 81, 70, 90, 94, 115, 550, 552, 554, 10, 30};
    for (size_t f = 0; f < sizeof formats / sizeof *formats; ++f)
        for (size_t strips = 1; strips < 9; strips += 7) {
            const MalumClip all = {0, 0, (size_t)-1, (size_t)-1};
            const size_t n = formats[f];
            same(64, 36, n, n == 550, (MalumLayer){0, 0, 128, 72}, all, 128, 72, strips);   /* 1080p to 4K */
            same(64, 36, n, n == 550, (MalumLayer){0, 0, 64, 36}, all, 64, 36, strips);     /* 1:1 */
            same(61, 35, n, false, (MalumLayer){7, 5, 100, 49}, all, 128, 72, strips);      /* letterbox */
            same(64, 36, n, n == 550, (MalumLayer){3, 2, 31, 17}, (MalumClip){9, 4, 30, 90}, 40, 25, strips);
            same(5, 1, n, false, (MalumLayer){0, 0, 9, 11}, all, 7, 6, strips);
            same(5, 4, n, false, (MalumLayer){9, 0, 9, 11}, all, 7, 6, strips);             /* outside */
        }
    enum { W = 1920, H = 1080 };
    uint8_t *s = malloc(W * H * 4), *d = malloc(W * H * 16), *m = malloc(malum_scaler_bytes(W, 2 * W));
    memset(s, 90, W * H * 4), memset(d, 0, W * H * 16);
    MalumBitmap src = {s, W * 4, W * H * 4, W, H, 80}, dst = {d, W * 8, W * H * 16, 2 * W, 2 * H, 80};
    const MalumLayer layer = {0, 0, 2 * W, 2 * H};
    const MalumClip clip = {0, 0, 2 * W, 2 * H};
    double t = seconds();
    malum_blit(dst, src, (MalumCoverage){0}, layer, clip, false);
    const double old = seconds() - t;
    t = seconds();
    malum_scale_rows(dst, src, (MalumCoverage){0}, layer, clip, 0, 2 * H, m);
    printf("PASS scaling from slow memory equals malum_blit (1080p to 4K: %.0f ms, malum_blit %.0f ms)\n",
           (seconds() - t) * 1e3, old * 1e3);
}
