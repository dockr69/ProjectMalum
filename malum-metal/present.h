#pragma once
#include "scale.h"
#include "slow_copy.h"

/* Present without a GPU, only what changed. The finished picture is read once per present, row by row, and compared
 * with a copy of the picture shown before, in ordinary memory. Only the columns of the display that a changed pixel
 * reaches are scaled and written. The display then holds the same bytes as after malum_blit(..., blend = false).
 *
 * Something else may write to the display (a panic screen, a mode change): a new key or `whole` draws all of it, and
 * every present also redraws one of MALUM_PRESENT_REFRESH bands.
 *
 * malloc() and free() have to be declared before this header: the plug-in is compiled without <stdlib.h>. */

enum { MALUM_PRESENT_STRIPS = 16, MALUM_PRESENT_REFRESH = 64 };

/* dispatch_apply_f() without its queue; tests pass a plain loop */
typedef void (*MalumApply)(size_t count, void *context, void (*work)(void *, size_t));

typedef struct {
    MalumBitmap dst, src;
    MalumLayer layer;
    MalumClip clip;
    uint64_t generation;
} MalumPresentKey;

typedef struct {
    size_t left, right; /* changed columns [left, right); none: left >= right */
} MalumChange;

#ifdef MALUM_GPU_VULKAN
/* The pointer, in display pixels: premultiplied BGRA, width * height of them. It may reach past the edges.
 * width 0: none. */
typedef struct {
    ptrdiff_t x, y;
    size_t width, height;
    const uint32_t *pixels;
} MalumOverlay;
#endif

typedef struct {
    MalumPresentKey key;
    uint32_t *picture;    /* the source as last shown, BGRA */
    MalumChange *changed; /* of each source row */
    size_t pixels, rows;  /* capacities */
    size_t count;         /* presents */
    bool valid;
#ifdef MALUM_GPU_VULKAN
    uint64_t (*clock)(void);    /* ns, or NULL: not timed */
    uint64_t read_ns, write_ns; /* of the last present: reading the picture; scaling and writing */
    MalumOverlay over;          /* the pointer as it shall be */
    MalumOverlay drawn;         /* where it is on the display */
    bool moved;                 /* 'over' changed since it was drawn */
#endif
} MalumPresented;

typedef struct {
    MalumPresented *shown;
    MalumBitmap dst, src;
    MalumCoverage alpha;
    MalumLayer layer;
    MalumClip clip;
    bool whole, failed;
    size_t refresh, written;
} MalumPresentRun;

static inline bool malum_same_bitmap(MalumBitmap a, MalumBitmap b, bool address) {
    return (!address || a.base == b.base) && a.pitch == b.pitch && a.width == b.width &&
           a.height == b.height && a.format == b.format;
}

static inline bool malum_same_key(const MalumPresentKey *a, const MalumPresentKey *b) {
    /* the source is one of several buffers: its address and pitch do not matter, its size does */
    return malum_same_bitmap(a->dst, b->dst, true) && a->src.width == b->src.width &&
           a->src.height == b->src.height && a->layer.x == b->layer.x && a->layer.y == b->layer.y &&
           a->layer.width == b->layer.width && a->layer.height == b->layer.height &&
           a->clip.left == b->clip.left && a->clip.top == b->clip.top && a->clip.right == b->clip.right &&
           a->clip.bottom == b->clip.bottom && a->generation == b->generation;
}

/* First and last difference of two rows. */
static inline MalumChange malum_row_change(const uint32_t *a, const uint32_t *b, size_t width) {
    size_t left = 0, right = width;
    while (left + 16 <= width && !memcmp(a + left, b + left, 64))
        left += 16;
    while (left < width && a[left] == b[left])
        ++left;
    if (left == width) return (MalumChange){0, 0};
    while (right >= left + 17 && !memcmp(a + right - 16, b + right - 16, 64))
        right -= 16;
    while (a[right - 1] == b[right - 1])
        --right;
    return (MalumChange){left, right};
}

/* Take over the source rows of one strip and note what is new in them. */
static inline void malum_present_read(void *context, size_t strip) {
    MalumPresentRun *run = context;
    const size_t width = run->src.width, rows = run->src.height;
    uint8_t *memory = malloc(malum_scaler_bytes(width, 0));
    if (!memory) {
        __atomic_store_n(&run->failed, true, __ATOMIC_RELAXED);
        return;
    }
    MalumScaler s = malum_scaler(memory, width);
    for (size_t y = rows * strip / MALUM_PRESENT_STRIPS; y < rows * (strip + 1) / MALUM_PRESENT_STRIPS; ++y) {
        const uint32_t *line = malum_scaler_line(&s, run->src, run->alpha, y, (size_t)-1);
        uint32_t *old = run->shown->picture + y * width;
        const MalumChange span = run->whole ? (MalumChange){0, width} : malum_row_change(line, old, width);
        if (span.left < span.right) memcpy(old + span.left, line + span.left, 4 * (span.right - span.left));
        run->shown->changed[y] = span;
    }
    free(memory);
}

/* The target columns of [clip.left, clip.right) whose filter can touch a source column of the span. */
static inline MalumChange malum_reached(MalumChange span, uint64_t step, MalumLayer layer, MalumClip clip) {
    const uint64_t from = span.left > 1 ? ((uint64_t)(span.left - 1) << 16) / step : 0;
    const uint64_t to = ((uint64_t)(span.right + 1) << 16) / step + 2;
    size_t left = layer.x + (from > 1 ? from - 1 : 0),
           right = to < layer.width ? layer.x + to : layer.x + layer.width;
    if (left < clip.left) left = clip.left;
    if (right > clip.right) right = clip.right;
    return (MalumChange){left, right};
}

/* malum_bilerp() for four quads that share their weights */
static inline uint8x16_t malum_bilerp4(const uint8x16_t p[4], const uint8_t w[4]) {
    uint16x8_t low = vdupq_n_u16(128), high = low;
    for (unsigned i = 0; i < 4; ++i) {
        const uint8x8_t weight = vdup_n_u8(w[i]);
        low = vmlal_u8(low, vget_low_u8(p[i]), weight);
        high = vmlal_u8(high, vget_high_u8(p[i]), weight);
    }
    return vcombine_u8(vshrn_n_u16(low, 8), vshrn_n_u16(high, 8));
}

/* Columns [from, to) of one target row, counted from the layer's left edge. */
static inline void malum_scale_span(uint32_t *out, const uint32_t *top, const uint32_t *bottom, size_t width,
                                    uint64_t step, unsigned fraction, size_t from, size_t to) {
    size_t i = from;
#define MALUM_SCALE_ONE(I)                                                                                   \
    do {                                                                                                     \
        const MalumSample x = malum_sample_pair((I) * step + step / 2, width);                               \
        out[(I) - from] = malum_bilerp(top[x.first], top[x.second], bottom[x.first], bottom[x.second],       \
                                       x.fraction, fraction);                                                \
    } while (0)
    if (step ==
        32768) { /* twice as wide: target 2k + 1 and 2k + 2 lie between the source pixels k and k + 1 */
        const unsigned down = 256 - fraction;
        const uint8_t odd[4] = {(uint8_t)((192 * down) >> 8), (uint8_t)((64 * down) >> 8),
                                (uint8_t)((192 * fraction) >> 8), (uint8_t)((64 * fraction) >> 8)};
        const uint8_t even[4] = {odd[1], odd[0], odd[3], odd[2]};
        for (; i < to && (i == 0 || !(i & 1)); ++i)
            MALUM_SCALE_ONE(i);
        for (; i + 8 <= to && (i >> 1) + 5 <= width; i += 8) {
            const size_t k = i >> 1;
            const uint8x16_t p[4] = {
                vreinterpretq_u8_u32(vld1q_u32(top + k)), vreinterpretq_u8_u32(vld1q_u32(top + k + 1)),
                vreinterpretq_u8_u32(vld1q_u32(bottom + k)), vreinterpretq_u8_u32(vld1q_u32(bottom + k + 1))};
            const uint32x4x2_t two = {
                {vreinterpretq_u32_u8(malum_bilerp4(p, odd)), vreinterpretq_u32_u8(malum_bilerp4(p, even))}};
            vst2q_u32(out + (i - from), two);
        }
    }
    for (; i < to; ++i)
        MALUM_SCALE_ONE(i);
#undef MALUM_SCALE_ONE
}

#ifdef MALUM_GPU_VULKAN
#include "present_pointer.h"
#else
/* Scale and write the target rows of one strip. */
static inline void malum_present_write(void *context, size_t strip) {
    MalumPresentRun *run = context;
    const MalumLayer layer = run->layer;
    const MalumClip clip = run->clip;
    const size_t rows = clip.bottom - clip.top, width = run->src.width;
    const uint64_t du = (width << 16) / layer.width, dv = (run->src.height << 16) / layer.height;
    const bool direct = width == layer.width && run->src.height == layer.height;
    uint32_t *line = malloc(4 * (clip.right - clip.left));
    if (!line) {
        __atomic_store_n(&run->failed, true, __ATOMIC_RELAXED);
        return;
    }
    size_t written = 0;
    for (size_t row = clip.top + rows * strip / MALUM_PRESENT_STRIPS;
         row < clip.top + rows * (strip + 1) / MALUM_PRESENT_STRIPS; ++row) {
        const size_t y = row - layer.y;
        const MalumSample v =
            direct ? (MalumSample){y, y, 0} : malum_sample_pair(y * dv + dv / 2, run->src.height);
        const MalumChange a = run->shown->changed[v.first], b = run->shown->changed[v.second];
        MalumChange span = a.left >= a.right ? b : a;
        if (b.left < b.right && b.left < span.left) span.left = b.left;
        if (b.left < b.right && b.right > span.right) span.right = b.right;
        if ((row - clip.top) * MALUM_PRESENT_REFRESH / rows == run->refresh) span = (MalumChange){0, width};
        if (span.left >= span.right) continue;
        const uint32_t *top = run->shown->picture + v.first * width,
                       *bottom = run->shown->picture + v.second * width;
        uint8_t *target = run->dst.base + run->dst.pitch * row;
        MalumChange out;
        if (direct) {
            out = (MalumChange){layer.x + span.left, layer.x + span.right};
            if (out.left < clip.left) out.left = clip.left;
            if (out.right > clip.right) out.right = clip.right;
            if (out.left >= out.right) continue;
            malum_copy_to_slow(target + 4 * out.left, top + (out.left - layer.x), 4 * (out.right - out.left));
        } else {
            out = malum_reached(span, du, layer, clip);
            if (out.left >= out.right) continue;
            malum_scale_span(line, top, bottom, width, du, v.fraction, out.left - layer.x,
                             out.right - layer.x);
            malum_copy_to_slow(target + 4 * out.left, line, 4 * (out.right - out.left));
        }
        written += out.right - out.left;
    }
    free(line);
    __atomic_fetch_add(&run->written, written, __ATOMIC_RELAXED);
}
#endif

/* Same pixels as malum_blit(dst, src, alpha, layer, clip, false), dst.format 80. generation: of the display's mapping.
 * whole: draw all of it. Returns the pixels written, or -1 if there was no memory and nothing can be relied on. */
static inline ptrdiff_t malum_present(MalumPresented *shown, MalumBitmap dst, MalumBitmap src,
                                      MalumCoverage alpha, MalumLayer layer, MalumClip clip,
                                      uint64_t generation, bool whole, MalumApply apply) {
    if (!malum_scale_area(&dst, &src, layer, &clip)) return 0;
    const size_t pixels = src.width * src.height;
    if (shown->pixels < pixels || shown->rows < src.height) {
        free(shown->picture), free(shown->changed);
        shown->picture = malloc(4 * pixels);
        shown->changed = malloc(src.height * sizeof(MalumChange));
        shown->pixels = pixels, shown->rows = src.height, shown->valid = false;
        if (!shown->picture || !shown->changed) {
            shown->pixels = shown->rows = 0;
            return -1;
        }
    }
    const MalumPresentKey key = {dst, src, layer, clip, generation};
    MalumPresentRun run = {
        .shown = shown, .dst = dst, .src = src, .alpha = alpha, .layer = layer, .clip = clip};
    run.whole = whole || !shown->valid || !malum_same_key(&shown->key, &key);
    run.refresh = shown->count++ % MALUM_PRESENT_REFRESH;
    shown->valid = false;
    shown->key = key;
#ifdef MALUM_GPU_VULKAN
    const uint64_t start = shown->clock ? shown->clock() : 0;
#endif
    apply(MALUM_PRESENT_STRIPS, &run, malum_present_read);
#ifdef MALUM_GPU_VULKAN
    const uint64_t between = shown->clock ? shown->clock() : 0;
#endif
    if (!run.failed) apply(MALUM_PRESENT_STRIPS, &run, malum_present_write);
#ifdef MALUM_GPU_VULKAN
    shown->read_ns = between - start;
    shown->write_ns = (shown->clock ? shown->clock() : 0) - between;
#endif
    if (run.failed) return -1;
#ifdef MALUM_GPU_VULKAN
    shown->drawn = shown->over;
    shown->moved = false;
#endif
    shown->valid = true;
    return (ptrdiff_t)run.written;
}
