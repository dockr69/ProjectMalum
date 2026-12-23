#pragma once
#include "blit.h"

/* The same picture as malum_blit(..., blend = false) from memory that is slow to read: a shared surface can be mapped
 * uncached, where every load costs over 100 ns. Each source row is read once, in one piece, into ordinary memory, and
 * the filter works from there. Rows [from, to) of the clipped area, so several threads can share one picture. */

typedef struct {
    size_t row[2]; /* source row in line[i], or -1 */
    uint32_t *line[2];
    uint8_t *raw, *cover;
    uint32_t *out;
} MalumScaler;

static inline size_t malum_scaler_bytes(size_t source_width, size_t target_width) {
    return source_width * (4 + 4 + 8 + 1) + target_width * 4 + 64;
}

/* memory: malum_scaler_bytes() bytes, aligned to 8 */
static inline MalumScaler malum_scaler(void *memory, size_t source_width) {
    uint8_t *p = memory;
    MalumScaler s = {{(size_t)-1, (size_t)-1}, {(uint32_t *)p, (uint32_t *)(p + 4 * source_width)}, 0, 0, 0};
    s.raw = p + 8 * source_width;
    s.cover = p + 16 * source_width;
    s.out = (uint32_t *)(p + ((17 * source_width + 15) & ~(size_t)15));
    return s;
}

static inline const uint32_t *malum_scaler_line(MalumScaler *s, MalumBitmap src, MalumCoverage alpha, size_t y,
                                                size_t keep) {
    for (unsigned i = 0; i < 2; ++i)
        if (s->row[i] == y) return s->line[i];
    const unsigned i = s->row[0] == keep; /* do not overwrite the other row of the pair */
    uint32_t *line = s->line[i];
    if (src.format == 80 || src.format == 81) {
        memcpy(line, src.base + src.pitch * y, 4 * src.width);
    } else {
        const uint8_t *cover = malum_coverage_row(alpha, y, src.width);
        memcpy(s->raw, src.base + src.pitch * y, malum_bpp(src.format) * src.width);
        if (cover) memcpy(s->cover, cover, src.width);
        for (size_t x = 0; x < src.width; ++x)
            line[x] = malum_read_alpha(s->raw, cover ? s->cover : NULL, x, src.format);
    }
    s->row[i] = y;
    return line;
}

/* The clipped rows malum_scale_rows() works on; false: nothing to draw. */
static inline bool malum_scale_area(MalumBitmap *dst, MalumBitmap *src, MalumLayer layer, MalumClip *clip) {
    if (!malum_bitmap_bounds(dst) || !malum_bitmap_bounds(src)) return false;
    if (layer.x >= dst->width || layer.y >= dst->height || !layer.width || !layer.height) return false;
    if (layer.width > (size_t)-1 - layer.x || layer.height > (size_t)-1 - layer.y) return false;
    const size_t right = layer.x + layer.width, bottom = layer.y + layer.height;
    if (clip->left < layer.x) clip->left = layer.x;
    if (clip->top < layer.y) clip->top = layer.y;
    if (clip->right > right) clip->right = right;
    if (clip->right > dst->width) clip->right = dst->width;
    if (clip->bottom > bottom) clip->bottom = bottom;
    if (clip->bottom > dst->height) clip->bottom = dst->height;
    return clip->right > clip->left && clip->bottom > clip->top;
}

/* dst, src and clip as malum_scale_area() left them; dst.format 80 */
static inline void malum_scale_rows(MalumBitmap dst, MalumBitmap src, MalumCoverage alpha, MalumLayer layer,
                                    MalumClip clip, size_t from, size_t to, void *memory) {
    MalumScaler s = malum_scaler(memory, src.width);
    const bool direct = src.width == layer.width && src.height == layer.height;
    const uint64_t du = (src.width << 16) / layer.width, dv = (src.height << 16) / layer.height;
    const size_t count = clip.right - clip.left;
    for (size_t row = from; row < to; ++row) {
        uint8_t *output = dst.base + dst.pitch * row + 4 * clip.left;
        if (direct) {
            const uint32_t *line = malum_scaler_line(&s, src, alpha, row - layer.y, (size_t)-1);
            memcpy(output, line + (clip.left - layer.x), 4 * count);
            continue;
        }
        const MalumSample y = malum_sample_pair((row - layer.y) * dv + dv / 2, src.height);
        const uint32_t *top = malum_scaler_line(&s, src, alpha, y.first, y.second);
        const uint32_t *bottom = malum_scaler_line(&s, src, alpha, y.second, y.first);
        uint64_t u = (clip.left - layer.x) * du + du / 2;
        for (size_t i = 0; i < count; ++i, u += du) {
            const MalumSample x = malum_sample_pair(u, src.width);
            s.out[i] = malum_bilerp(top[x.first], top[x.second], bottom[x.first], bottom[x.second], x.fraction,
                                    y.fraction);
        }
        memcpy(output, s.out, 4 * count);
    }
}
