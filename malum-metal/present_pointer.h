#pragma once
/* The Q8B's row writer (present.h includes this): as the Pi's, with a pointer over the picture.
 *
 * A pointer can lie over the picture (malum_present_set_pointer): it is blended into everything written, so it never
 * blinks, and when it moves only the rectangle it leaves and the one it reaches are written again, from the copy of
 * the picture (malum_present_pointer). Callers on several threads have to take turns. */

/* Premultiplied source over an opaque pixel. */
static inline uint32_t malum_pointer_over(uint32_t over, uint32_t under) {
    const uint32_t keep = 255 - (over >> 24);
    uint32_t out = 0xff000000u;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const uint32_t t = ((under >> shift) & 255) * keep + 128;
        const uint32_t c = ((over >> shift) & 255) + ((t + (t >> 8)) >> 8);
        out |= (c > 255 ? 255 : c) << shift;
    }
    return out;
}

/* The display columns [left, right) of 'o' in this row, inside [from, to); false: it is not in this row. */
static inline bool malum_overlay_columns(const MalumOverlay *o, size_t row, size_t from, size_t to,
                                         size_t *left, size_t *right) {
    if (!o->width || (ptrdiff_t)row < o->y || (ptrdiff_t)row >= o->y + (ptrdiff_t)o->height) return false;
    const ptrdiff_t a = o->x > (ptrdiff_t)from ? o->x : (ptrdiff_t)from, end = o->x + (ptrdiff_t)o->width,
                    b = end < (ptrdiff_t)to ? end : (ptrdiff_t)to;
    if (a >= b) return false;
    *left = (size_t)a, *right = (size_t)b;
    return true;
}

/* One display row being written: the two source rows it is made of. */
typedef struct {
    MalumPresentRun *run;
    const uint32_t *top, *bottom;
    uint32_t *line;
    uint64_t du;
    unsigned fraction;
    size_t row, written;
    bool direct;
} MalumPresentRow;

/* Write the display columns [left, right) of one row, with the pointer over them. */
static inline void malum_present_columns(MalumPresentRow *r, size_t left, size_t right) {
    if (left >= right) return;
    const MalumPresented *shown = r->run->shown;
    const MalumLayer layer = r->run->layer;
    uint8_t *target = r->run->dst.base + r->run->dst.pitch * r->row;
    size_t a = 0, b = 0;
    const bool covered = malum_overlay_columns(&shown->over, r->row, left, right, &a, &b);
    const uint32_t *from = r->line;
    if (!r->direct)
        malum_scale_span(r->line, r->top, r->bottom, r->run->src.width, r->du, r->fraction, left - layer.x,
                         right - layer.x);
    else if (covered)
        memcpy(r->line, r->top + (left - layer.x), 4 * (right - left));
    else
        from = r->top + (left - layer.x);
    if (covered) {
        const uint32_t *p =
            shown->over.pixels + (size_t)((ptrdiff_t)r->row - shown->over.y) * shown->over.width;
        for (size_t x = a; x < b; ++x)
            r->line[x - left] = malum_pointer_over(p[(ptrdiff_t)x - shown->over.x], r->line[x - left]);
    }
    malum_copy_to_slow(target + 4 * left, from, 4 * (right - left));
    r->written += right - left;
}

/* Scale and write the target rows of one strip. */
static inline void malum_present_write(void *context, size_t strip) {
    MalumPresentRun *run = context;
    const MalumPresented *shown = run->shown;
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
        const MalumChange a = shown->changed[v.first], b = shown->changed[v.second];
        MalumChange span = a.left >= a.right ? b : a;
        if (b.left < b.right && b.left < span.left) span.left = b.left;
        if (b.left < b.right && b.right > span.right) span.right = b.right;
        if ((row - clip.top) * MALUM_PRESENT_REFRESH / rows == run->refresh) span = (MalumChange){0, width};
        /* where the pointer was and where it is now */
        size_t was[2] = {0, 0}, is[2] = {0, 0};
        if (shown->moved) {
            malum_overlay_columns(&shown->drawn, row, clip.left, clip.right, &was[0], &was[1]);
            malum_overlay_columns(&shown->over, row, clip.left, clip.right, &is[0], &is[1]);
        }
        MalumChange out = {0, 0};
        if (span.left < span.right) {
            if (direct) {
                out = (MalumChange){layer.x + span.left, layer.x + span.right};
                if (out.left < clip.left) out.left = clip.left;
                if (out.right > clip.right) out.right = clip.right;
            } else {
                out = malum_reached(span, du, layer, clip);
            }
        }
        if (out.left >= out.right && was[0] >= was[1] && is[0] >= is[1]) continue;
        MalumPresentRow r = {run,
                             shown->picture + v.first * width,
                             shown->picture + v.second * width,
                             line,
                             du,
                             v.fraction,
                             row,
                             0,
                             direct};
        malum_present_columns(&r, out.left, out.right);
        if (was[0] < out.left || was[1] > out.right) malum_present_columns(&r, was[0], was[1]);
        if (is[0] < out.left || is[1] > out.right) malum_present_columns(&r, is[0], is[1]);
        written += r.written;
    }
    free(line);
    __atomic_fetch_add(&run->written, written, __ATOMIC_RELAXED);
}

static inline void malum_present_set_pointer(MalumPresented *shown, MalumOverlay over) {
    shown->over = over;
    shown->moved = true;
}

static inline void malum_present_serial(size_t count, void *context, void (*work)(void *, size_t)) {
    for (size_t i = 0; i < count; ++i)
        work(context, i);
}

/* The pointer moved and the picture did not: writes the rectangle it left and the one it is in. Returns the pixels
 * written, 0 if nothing was presented yet, -1 without memory. The display has to be the one of the last present. */
static inline ptrdiff_t malum_present_pointer(MalumPresented *shown) {
    if (!shown->valid || !shown->moved) return 0;
    MalumPresentRun run = {.shown = shown,
                           .dst = shown->key.dst,
                           .src = shown->key.src,
                           .layer = shown->key.layer,
                           .clip = shown->key.clip,
                           .refresh = (size_t)-1};
    memset(shown->changed, 0, run.src.height * sizeof(MalumChange));
    malum_present_serial(MALUM_PRESENT_STRIPS, &run, malum_present_write);
    if (run.failed) {
        shown->valid = false;
        return -1;
    }
    shown->drawn = shown->over;
    shown->moved = false;
    return (ptrdiff_t)run.written;
}
