/* What the GPU is given to put over the picture on the screen (malum-metal/screen_pointer.h): the bytes of the scaled
 * picture with the pointer blended over it.
 * cc -Wall -Wextra -Werror -I malum-metal tests/graphics/test_screen_pointer.c -o /tmp/t && /tmp/t */
#define MALUM_GPU_VULKAN 1
#include <stdlib.h>
#include "screen_pointer.h"
#include <assert.h>
#include <stdio.h>

static void run(size_t sw, size_t sh, MalumLayer layer, size_t dw, size_t dh, ptrdiff_t px, ptrdiff_t py) {
    const size_t sp = 4 * sw + 64, dp = 4 * dw;
    uint8_t *s = malloc(sp * sh), *d = calloc(dp, dh);
    for (size_t i = 0; i < sp * sh; ++i) s[i] = (uint8_t)rand();
    const MalumBitmap src = {s, sp, sp * sh, sw, sh, 80}, dst = {d, dp, dp * dh, dw, dh, 80};
    for (size_t i = 0; i < dw * dh; ++i) ((uint32_t *)d)[i] = 0xff000000u;
    malum_blit(dst, src, (MalumCoverage){0}, layer, (MalumClip){0, 0, dw, dh}, false);
    uint32_t image[16 * 16];
    for (size_t i = 0; i < 256; ++i) image[i] = i % 3 ? 0x80404040u : 0;
    const MalumOverlay over = {px, py, 16, 16, image};
    for (size_t y = 0; y < 16; ++y)
        for (size_t x = 0; x < 16; ++x) {
            const ptrdiff_t ax = px + (ptrdiff_t)x, ay = py + (ptrdiff_t)y;
            if (ax < 0 || ay < 0 || ax >= (ptrdiff_t)dw || ay >= (ptrdiff_t)dh) continue;
            uint32_t *p = (uint32_t *)(d + dp * (size_t)ay) + ax;
            *p = malum_pointer_over(image[y * 16 + x], *p);
        }
    const MalumClip r = malum_screen_overlay_rect(&over, dw, dh);
    const size_t w = r.right - r.left, h = r.bottom - r.top;
    assert(w <= 16 && h <= 16);
    uint32_t *out = malloc(4 * w * h + 4);
    malum_screen_compose(out, r, src, layer, over);
    for (size_t y = 0; y < h; ++y)
        assert(!memcmp(out + y * w, d + dp * (r.top + y) + 4 * r.left, 4 * w));
    free(out), free(s), free(d);
}

int main(void) {
    const MalumLayer same = {0, 0, 64, 48}, twice = {0, 0, 128, 96}, boxed = {8, 4, 48, 40};
    const ptrdiff_t at[][2] = {{10, 10}, {-5, -7}, {57, 40}, {0, 0}, {200, 200}, {3, 1}};
    for (size_t i = 0; i < sizeof at / sizeof *at; ++i) {
        run(64, 48, same, 64, 48, at[i][0], at[i][1]);
        run(64, 48, twice, 128, 96, at[i][0], at[i][1]);
        run(64, 48, boxed, 64, 48, at[i][0], at[i][1]);
    }
    puts("ok screen pointer");
    return 0;
}
