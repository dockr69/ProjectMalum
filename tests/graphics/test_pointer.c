/* The pointer drawn over the presented picture (malum-metal/present.h, pointer.h): the display has the bytes of the
 * picture with the pointer blended over it, after every present and every movement, and a movement writes two small
 * rectangles without reading the picture's source. */
#define MALUM_GPU_VULKAN 1
#include <stdlib.h>
#include "pointer.h"
#include <assert.h>
#include <stdio.h>

static void one_by_one(size_t count, void *context, void (*work)(void *, size_t)) {
    for (size_t i = count; i-- > 0;)
        work(context, i);
}

/* what the display has to hold: the picture, then the pointer over it */
static void expected(MalumBitmap dst, MalumBitmap src, MalumLayer layer, MalumClip clip, MalumOverlay over) {
    malum_blit(dst, src, (MalumCoverage){0}, layer, clip, false);
    MalumBitmap area = src;
    area.base = NULL;
    for (size_t y = 0; y < over.height; ++y)
        for (size_t x = 0; x < over.width; ++x) {
            const ptrdiff_t dx = over.x + (ptrdiff_t)x, dy = over.y + (ptrdiff_t)y;
            if (dx < (ptrdiff_t)clip.left || dy < (ptrdiff_t)clip.top || dx >= (ptrdiff_t)clip.right ||
                dy >= (ptrdiff_t)clip.bottom || dx >= (ptrdiff_t)dst.width || dy >= (ptrdiff_t)dst.height)
                continue;
            uint32_t *p = (uint32_t *)(dst.base + dst.pitch * (size_t)dy) + dx;
            *p = malum_pointer_over(over.pixels[y * over.width + x], *p);
        }
}

static void moves(size_t scale) {
    enum { SW = 64, SH = 40 };
    const size_t dw = SW * scale, dh = SH * scale, dp = 4 * dw + 12;
    uint32_t *s = malloc(4 * SW * SH), *image = malloc(4 * 12 * 12);
    uint8_t *a = calloc(dp, dh), *b = calloc(dp, dh);
    for (size_t i = 0; i < SW * SH; ++i) s[i] = (uint32_t)rand() | 0xff000000u;
    for (size_t i = 0; i < 12 * 12; ++i) { /* premultiplied, all alphas */
        const uint32_t alpha = (uint32_t)rand() & 255, c = (uint32_t)rand() % (alpha + 1);
        image[i] = alpha << 24 | c << 16 | c << 8 | c;
    }
    const MalumBitmap src = {(uint8_t *)s, 4 * SW, 4 * SW * SH, SW, SH, 80};
    const MalumBitmap da = {a, dp, dp * dh, dw, dh, 80};
    MalumBitmap db = da;
    db.base = b;
    const MalumLayer layer = {0, 0, dw, dh};
    const MalumClip clip = {0, 0, dw, dh};
    MalumPresented shown = {0};
    MalumOverlay over = {0};
    assert(malum_present(&shown, db, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one) >= 0);
    for (int step = 0; step < 300; ++step) {
        over = (MalumOverlay){rand() % (int)(dw + 30) - 15, rand() % (int)(dh + 30) - 15, 12, 12, image};
        if (step % 17 == 5) over = (MalumOverlay){0}; /* hidden */
        malum_present_set_pointer(&shown, over);
        if (step % 3 == 0) { /* the desktop changes under it */
            s[rand() % (SW * SH)] ^= 0x00ffffffu;
            assert(malum_present(&shown, db, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one) >= 0);
        } else {
            const ptrdiff_t written = malum_present_pointer(&shown);
            assert(written >= 0 && written <= 2 * 12 * 12);
        }
        expected(da, src, layer, clip, over);
        assert(!memcmp(a, b, dp * dh));
    }
    free(shown.picture), free(shown.changed), free(a), free(b), free(s), free(image);
}

/* Before anything was presented there is nothing to restore from, so nothing is drawn. */
static void nothing_shown(void) {
    MalumPresented shown = {0};
    uint32_t pixel = 0xffffffffu;
    malum_present_set_pointer(&shown, (MalumOverlay){0, 0, 1, 1, &pixel});
    assert(!malum_present_pointer(&shown));
}

/* The helper's image, at two pixels per desktop pixel, becomes display pixels around the hot spot. */
static void placed(void) {
    static uint32_t image[16], scaled[MALUM_POINTER_SHOWN * MALUM_POINTER_SHOWN];
    for (unsigned i = 0; i < 16; ++i) image[i] = 0xff000000u + i;
    MalumPointer p = {.magic = MALUM_POINTER_MAGIC, .seq = 2, .visible = 1, .x = 100, .y = 50, .width = 4,
                      .height = 4, .scale = 2, .hot_x = 2, .hot_y = 2};
    MalumPresentKey key = {0};
    key.src.width = 1920, key.src.height = 1080;
    key.layer = (MalumLayer){0, 0, 3840, 2160};
    assert(malum_pointer_valid(&p));
    MalumOverlay o = malum_pointer_overlay(&p, image, &key, scaled);
    assert(o.x == 198 && o.y == 98 && o.width == 4 && o.height == 4); /* 4K: the image as it is */
    assert(o.pixels[5] == image[5]);
    key.layer = (MalumLayer){10, 20, 1920, 1080};
    o = malum_pointer_overlay(&p, image, &key, scaled);
    assert(o.x == 109 && o.y == 69 && o.width == 2 && o.height == 2);
    p.visible = 0;
    assert(!malum_pointer_overlay(&p, image, &key, scaled).width);
    /* anything can be written into the file */
    p.visible = 1;
    const MalumPointer good = p;
    p.width = MALUM_POINTER_SIDE + 1;
    assert(!malum_pointer_valid(&p));
    p = good, p.scale = 0;
    assert(!malum_pointer_valid(&p));
    p = good, p.x = 1 << 30;
    assert(!malum_pointer_valid(&p));
    p = good, p.hot_y = 1000;
    assert(!malum_pointer_valid(&p));
    p = good, p.seq = 3; /* being written */
    assert(!malum_pointer_valid(&p));
}

static uint64_t ticks;
static uint64_t tick(void) {
    return ++ticks;
}
/* The two halves of a present are timed apart, and only with a clock. */
static void timed(void) {
    uint32_t s[64] = {0}, d[64] = {0};
    const MalumBitmap src = {(uint8_t *)s, 32, 256, 8, 8, 80}, dst = {(uint8_t *)d, 32, 256, 8, 8, 80};
    const MalumLayer layer = {0, 0, 8, 8};
    const MalumClip clip = {0, 0, 8, 8};
    MalumPresented shown = {0};
    assert(malum_present(&shown, dst, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one) == 64);
    assert(!shown.read_ns && !shown.write_ns && !ticks);
    shown.clock = tick;
    assert(malum_present(&shown, dst, src, (MalumCoverage){0}, layer, clip, 0, false, one_by_one) >= 0);
    assert(shown.read_ns == 1 && shown.write_ns == 1);
    free(shown.picture), free(shown.changed);
}

int main(void) {
    timed();
    moves(2), moves(1), moves(3);
    nothing_shown();
    placed();
    puts("PASS the pointer over the presented picture, and only its two rectangles when it moves");
    return 0;
}
