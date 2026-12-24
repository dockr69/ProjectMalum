#pragma once
/* The screen as the GPU writes it has no copy of the picture to draw the pointer from: the rectangle the pointer lies
 * in is composed here, from the picture's own memory, and the GPU (or, when only the pointer moved, the CPU) writes it.
 * The display's memory is never read. */
#include "present.h"

/* The part of the display that 'over' covers; empty: right <= left or bottom <= top. */
static inline MalumClip malum_screen_overlay_rect(const MalumOverlay *over, size_t width, size_t height) {
    MalumClip r = {0, 0, 0, 0};
    const ptrdiff_t x1 = over->x + (ptrdiff_t)over->width, y1 = over->y + (ptrdiff_t)over->height;
    if (!over->width || over->x >= (ptrdiff_t)width || over->y >= (ptrdiff_t)height || x1 <= 0 || y1 <= 0) return r;
    r.left = over->x > 0 ? (size_t)over->x : 0, r.top = over->y > 0 ? (size_t)over->y : 0;
    r.right = x1 < (ptrdiff_t)width ? (size_t)x1 : width, r.bottom = y1 < (ptrdiff_t)height ? (size_t)y1 : height;
    return r;
}

/* The pixels of 'rect' (display pixels): the picture 'src' at 'layer', black around it, with 'over' blended
 * over both. out: (right - left) * (bottom - top) of them. Samples as malum_blit() does. */
static inline void malum_screen_compose(uint32_t *out, MalumClip rect, MalumBitmap src, MalumLayer layer,
                                        MalumOverlay over) {
    const bool direct = src.width == layer.width && src.height == layer.height;
    const uint64_t du = (src.width << 16) / layer.width, dv = (src.height << 16) / layer.height;
    for (size_t row = rect.top; row < rect.bottom; ++row) {
        size_t a = 0, b = 0;
        const bool covered = malum_overlay_columns(&over, row, rect.left, rect.right, &a, &b);
        for (size_t col = rect.left; col < rect.right; ++col, ++out) {
            uint32_t pixel = 0xff000000u;
            if (row >= layer.y && row - layer.y < layer.height && col >= layer.x && col - layer.x < layer.width) {
                const size_t x = col - layer.x, y = row - layer.y;
                if (direct) {
                    pixel = malum_read(src.base + src.pitch * y, x, src.format);
                } else {
                    const MalumSample u = malum_sample_pair(x * du + du / 2, src.width);
                    const MalumSample v = malum_sample_pair(y * dv + dv / 2, src.height);
                    const uint8_t *top = src.base + src.pitch * v.first, *bottom = src.base + src.pitch * v.second;
                    pixel = malum_bilerp(malum_read(top, u.first, src.format), malum_read(top, u.second, src.format),
                                         malum_read(bottom, u.first, src.format),
                                         malum_read(bottom, u.second, src.format), u.fraction, v.fraction);
                }
            }
            if (covered && col >= a && col < b)
                pixel = malum_pointer_over(over.pixels[(size_t)((ptrdiff_t)row - over.y) * over.width +
                                                       (size_t)((ptrdiff_t)col - over.x)],
                                           pixel);
            *out = pixel;
        }
    }
}
