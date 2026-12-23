/* CPU rasteriser: one draw in horizontal bands, on all cores, away from slow memory.
 * Part of MalumV3DMetal.m, which is compiled as a whole. Only with MALUM_CPU_COMPOSITOR.
 *
 * Every row of rv_raster_tri() depends on nothing but the triangle, the textures and the same row of the target. So the
 * draw is cut into bands of rows; each band runs all triangles in their order with a clip of its own, and the pixels
 * are the same as in one piece.
 *
 * Shared surfaces are slow to read on boards without a GPU: every load is a memory access of its own. A band therefore
 * copies the texels it needs, and target rows that are blended with, into ordinary memory, in one piece per row, and
 * rasterises there. That is done only where the texels a triangle can touch are known for certain: for halves of upright
 * rectangles, which is what windows, images and glyphs are. */

enum {
    RV_BAND_ROWS = 32,
    RV_BAND_MIN_PIXELS = 1 << 14, /* smaller draws stay on this thread */
    RV_STAGE_SLOTS = 16,
    RV_STAGE_BYTES = 8 << 20, /* larger copies are not made */
    RV_FAR = 16384 /* corners and texels further out than this are not worked out here: floats get too coarse */
};

typedef struct {
    uint8_t *memory[3]; /* texture 0, texture 1, target */
    size_t bytes[3];
    RvLines lines;
} RvStage;
static RvStage *gRvStages[RV_STAGE_SLOTS];

static RvStage *rv_stage_take(void) {
    for (int i = 0; i < RV_STAGE_SLOTS; ++i) {
        if (!__atomic_load_n(&gRvStages[i], __ATOMIC_RELAXED)) continue;
        RvStage *s = __atomic_exchange_n(&gRvStages[i], NULL, __ATOMIC_ACQUIRE);
        if (s) return s;
    }
    return (RvStage *)calloc(1, sizeof(RvStage));
}

static void rv_stage_give(RvStage *s) {
    if (!s) return;
    for (int i = 0; i < RV_STAGE_SLOTS; ++i) {
        RvStage *none = NULL;
        if (__atomic_compare_exchange_n(&gRvStages[i], &none, s, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            return;
    }
    for (int i = 0; i < 3; ++i)
        free(s->memory[i]);
    rv_lines_free(&s->lines);
    free(s);
}

static uint8_t *rv_stage_room(RvStage *s, int which, size_t bytes) {
    if (!s || bytes > RV_STAGE_BYTES) return NULL;
    if (s->bytes[which] < bytes) {
        free(s->memory[which]);
        s->memory[which] = (uint8_t *)malloc(bytes);
        s->bytes[which] = s->memory[which] ? bytes : 0;
    }
    return s->memory[which];
}

typedef struct {
    int x0, y0, x1, y1; /* x1, y1 not included */
} RvBox;

static inline int rv_box_empty(RvBox b) {
    return b.x0 >= b.x1 || b.y0 >= b.y1;
}
static inline int rv_box_inside(RvBox in, RvBox out) {
    return in.x0 >= out.x0 && in.y0 >= out.y0 && in.x1 <= out.x1 && in.y1 <= out.y1;
}
static inline size_t rv_box_area(RvBox b) {
    return rv_box_empty(b) ? 0 : (size_t)(b.x1 - b.x0) * (size_t)(b.y1 - b.y0);
}

typedef struct {
    const RvRaster *R;
    const RvVert *verts;
    const uint8_t *ok;
    NSUInteger count, step; /* step 3: single triangles, 1: a strip */
    int y0, y1, bands;
    int slow[2], slowDst;
    float reach[2]; /* texels a filter goes beyond the interpolated coordinate */
    uint64_t pixels;
} RvBands;

static inline float rv_min3(float a, float b, float c) {
    const float m = a < b ? a : b;
    return m < c ? m : c;
}
static inline float rv_max3(float a, float b, float c) {
    const float m = a > b ? a : b;
    return m > c ? m : c;
}

/* The pixels a triangle can touch, with one to spare on each side. */
static RvBox rv_tri_box(const RvVert *v, RvBox clip) {
    const float x0 = rv_min3(v[0].x, v[1].x, v[2].x), x1 = rv_max3(v[0].x, v[1].x, v[2].x);
    const float y0 = rv_min3(v[0].y, v[1].y, v[2].y), y1 = rv_max3(v[0].y, v[1].y, v[2].y);
    RvBox b = clip;
    if (x0 - 1.0f > (float)b.x0) b.x0 = x0 - 1.0f >= (float)b.x1 ? b.x1 : (int)(x0 - 1.0f);
    if (y0 - 1.0f > (float)b.y0) b.y0 = y0 - 1.0f >= (float)b.y1 ? b.y1 : (int)(y0 - 1.0f);
    if (x1 + 2.0f < (float)b.x1) b.x1 = x1 + 2.0f <= (float)b.x0 ? b.x0 : (int)(x1 + 2.0f);
    if (y1 + 2.0f < (float)b.y1) b.y1 = y1 + 2.0f <= (float)b.y0 ? b.y0 : (int)(y1 + 2.0f);
    return b;
}

/* Half of an upright rectangle of at least a pixel: no cancellation in the edges and gradients. */
static int rv_tri_upright(const RvVert *v) {
    int level = 0, plumb = 0;
    for (int i = 0; i < 3; ++i) {
        const RvVert *a = &v[i], *b = &v[(i + 1) % 3];
        level += a->y == b->y && __builtin_fabsf(a->x - b->x) >= 1.0f;
        plumb += a->x == b->x && __builtin_fabsf(a->y - b->y) >= 1.0f;
    }
    return level == 1 && plumb == 1;
}

/* The texels sampled at the interpolated coordinates of the pixels in `area`, plus reach. 0: not known. */
static int rv_tri_texels(const RvVert *v, const RvTex *t, int second, float reach, RvBox area, RvBox *out) {
    const float *c[3];
    for (int i = 0; i < 3; ++i)
        c[i] = second ? &v[i].u1 : &v[i].u0; /* u, v */
    const double e1x = v[1].x - v[0].x, e1y = v[1].y - v[0].y, e2x = v[2].x - v[0].x, e2y = v[2].y - v[0].y;
    const double inverse = 1.0 / (e1x * e2y - e2x * e1y);
    const double fx[2] = {area.x0 + 0.5 - v[0].x, area.x1 - 0.5 - v[0].x};
    const double fy[2] = {area.y0 + 0.5 - v[0].y, area.y1 - 0.5 - v[0].y};
    int range[2][2];
    for (int k = 0; k < 2; ++k) {
        const int size = k ? t->h : t->w;
        const double scale = t->normalized ? size : 1.0;
        const double d1 = (double)c[1][k] - c[0][k], d2 = (double)c[2][k] - c[0][k];
        const double dx = (d1 * e2y - d2 * e1y) * inverse, dy = (d2 * e1x - d1 * e2x) * inverse;
        double lo = 1e30, hi = -1e30;
        for (int i = 0; i < 4; ++i) {
            const double s = (c[0][k] + dx * fx[i & 1] + dy * fy[i >> 1]) * scale;
            if (!(s > -16384.0 && s < 32768.0)) return 0; /* not finite, too */
            if (s < lo) lo = s;
            if (s > hi) hi = s;
        }
        for (int i = 0; i < 3; ++i) { /* the corners as well, the sums above and in the rasteriser start there */
            const double s = c[i][k] * scale;
            if (!(s > -2.0 * RV_FAR && s < 2.0 * RV_FAR)) return 0;
        }
        /* the rasteriser adds the gradient up in floats along the row */
        const double far = (hi > -lo ? hi : -lo) + 1.0;
        const double spare = 3.0 + reach + 2.5e-7 * (area.x1 - area.x0 + 8) * far;
        lo = __builtin_floor(lo - spare);
        hi = __builtin_ceil(hi + spare);
        range[k][0] = lo < 0 ? 0 : lo > size - 1 ? size - 1 : (int)lo;
        range[k][1] = hi < 0 ? 1 : hi > size - 1 ? size : (int)hi + 1;
    }
    *out = (RvBox){range[0][0], range[1][0], range[0][1], range[1][1]};
    return 1;
}

/* Copy a box between a picture and packed rows. back: from the packed rows to the picture. */
static void rv_stage_copy(uint8_t *to, size_t toPitch, const uint8_t *from, size_t fromPitch, size_t bytes,
                          int rows, int back) {
    for (int y = 0; y < rows; ++y)
        (back ? malum_copy_to_slow : malum_copy_from_slow)(to + (size_t)y * toPitch,
                                                           from + (size_t)y * fromPitch, bytes);
}

/* Let *t read a copy of `box` of the texture. Coordinates stay those of the whole texture. */
static int rv_stage_texture(RvStage *s, int which, const RvTex *from, RvBox box, RvTex *t) {
    const size_t bpp = malum_bpp(from->pf), rows = (size_t)(box.y1 - box.y0),
                 columns = (size_t)(box.x1 - box.x0);
    if ((size_t)(box.y1 - 1) * from->pitch + (size_t)box.x1 * bpp > from->len) return 0;
    if (from->alpha && (size_t)(box.y1 - 1) * from->alphaPitch + (size_t)box.x1 > from->alphaLen) return 0;
    const size_t pitch = (columns * bpp + 15) & ~(size_t)15, cover = from->alpha ? columns : 0;
    uint8_t *memory = rv_stage_room(s, which, (pitch + cover) * rows);
    if (!memory) return 0;
    rv_stage_copy(memory, pitch, from->base + (size_t)box.y0 * from->pitch + (size_t)box.x0 * bpp,
                  from->pitch, columns * bpp, (int)rows, 0);
    t->base = memory - ((size_t)box.y0 * pitch + (size_t)box.x0 * bpp);
    t->pitch = pitch;
    t->len = (size_t)(box.y1 - 1) * pitch + (size_t)box.x1 * bpp;
    t->heldX0 = box.x0, t->heldY0 = box.y0, t->heldX1 = box.x1, t->heldY1 = box.y1;
    if (cover) {
        uint8_t *plane = memory + pitch * rows;
        rv_stage_copy(plane, columns, from->alpha + (size_t)box.y0 * from->alphaPitch + box.x0,
                      from->alphaPitch, columns, (int)rows, 0);
        t->alpha = plane - ((size_t)box.y0 * columns + (size_t)box.x0);
        t->alphaPitch = columns;
        t->alphaLen = (size_t)(box.y1 - 1) * columns + (size_t)box.x1;
    }
    return 1;
}

static int rv_reads_target(const RvRaster *R) {
    return R->blendOn || R->wmask != 15u || R->plusD || R->needDst || R->blendFn != RV_BF_NONE || R->sdfPath;
}

/* The target's box a band works on, if a copy of it pays: all its triangles are upright and cover much of it. */
static int rv_band_target(const RvBands *b, RvBox clip, RvBox *out) {
    const RvRaster *R = b->R;
    if (!b->slowDst || R->dstAlpha || !rv_reads_target(R)) return 0;
    RvBox all = {clip.x1, clip.y1, clip.x0, clip.y0};
    size_t covered = 0;
    for (NSUInteger k = 0; k + 2 < b->count; k += b->step) {
        if (!b->ok[k] || !b->ok[k + 1] || !b->ok[k + 2]) continue;
        const RvBox box = rv_tri_box(&b->verts[k], clip);
        if (box.y0 >= box.y1) continue;
        if (!rv_tri_upright(&b->verts[k])) return 0;
        if (rv_box_empty(box)) continue;
        covered += rv_box_area(box) / 2;
        if (box.x0 < all.x0) all.x0 = box.x0;
        if (box.y0 < all.y0) all.y0 = box.y0;
        if (box.x1 > all.x1) all.x1 = box.x1;
        if (box.y1 > all.y1) all.y1 = box.y1;
    }
    if (rv_box_empty(all) || rv_box_area(all) > 4 * covered) return 0;
    if ((size_t)(all.y1 - 1) * R->dstPitch + (size_t)all.x1 * malum_bpp(R->dstPf) > R->dstLen) return 0;
    *out = all;
    return 1;
}

static void rv_band(void *context, size_t index) {
    RvBands *b = (RvBands *)context;
    RvRaster R = *b->R;
    R.pixels = 0;
    const int rows = b->y1 - b->y0;
    R.clipY0 = b->y0 + (int)((int64_t)rows * (int64_t)index / b->bands);
    R.clipY1 = b->y0 + (int)((int64_t)rows * (int64_t)(index + 1) / b->bands);
    const RvBox clip = {R.clipX0, R.clipY0, R.clipX1, R.clipY1};
    RvStage *stage = rv_stage_take();
    R.lines = stage ? &stage->lines : NULL;
    if (stage) rv_lines_forget(&stage->lines);

    RvBox target;
    const size_t dbpp = malum_bpp(R.dstPf);
    uint8_t *copy = NULL, *place = NULL;
    size_t pitch = 0;
    if (rv_band_target(b, clip, &target)) {
        pitch = ((size_t)(target.x1 - target.x0) * dbpp + 15) & ~(size_t)15;
        copy = rv_stage_room(stage, 2, pitch * (size_t)(target.y1 - target.y0));
    }
    if (copy) {
        place = R.dst + (size_t)target.y0 * R.dstPitch + (size_t)target.x0 * dbpp;
        rv_stage_copy(copy, pitch, place, R.dstPitch, (size_t)(target.x1 - target.x0) * dbpp,
                      target.y1 - target.y0, 0);
        R.dst = copy - ((size_t)target.y0 * pitch + (size_t)target.x0 * dbpp);
        R.dstPitch = pitch;
        R.dstLen = (size_t)(target.y1 - 1) * pitch + (size_t)target.x1 * dbpp;
        /* nothing may be drawn beside the copy; the box holds all triangles, so this takes no pixel away */
        R.clipX0 = target.x0, R.clipY0 = target.y0, R.clipX1 = target.x1, R.clipY1 = target.y1;
    }

    const RvTex *source[2] = {&b->R->t0, &b->R->t1};
    RvTex *used[2] = {&R.t0, &R.t1};
    RvBox staged[2] = {{0, 0, 0, 0}, {0, 0, 0, 0}};
    for (NSUInteger k = 0; k + 2 < b->count; k += b->step) {
        const RvVert *v = &b->verts[k];
        if (!b->ok[k] || !b->ok[k + 1] || !b->ok[k + 2]) continue;
        const RvBox box = rv_tri_box(v, clip);
        if (box.y0 >= box.y1) continue;
        const int upright = rv_tri_upright(v);
        if (upright && box.x0 >= box.x1) continue;
        for (int i = 0; i < 2; ++i) {
            if (!b->slow[i]) continue;
            RvBox texels;
            const int known = upright && rv_tri_texels(v, source[i], i, b->reach[i], box, &texels);
            if (known && !rv_box_empty(staged[i]) && rv_box_inside(texels, staged[i])) continue;
            staged[i] = (RvBox){0, 0, 0, 0};
            if (stage) rv_lines_forget(&stage->lines);
            *used[i] = *source[i];
            if (known && rv_box_area(texels) <= 4 * rv_box_area(box) + 4096 &&
                rv_stage_texture(stage, i, source[i], texels, used[i]))
                staged[i] = texels;
        }
        rv_raster_tri(&R, v, v + 1, v + 2);
    }
    if (copy)
        rv_stage_copy(place, b->R->dstPitch, copy, pitch, (size_t)(target.x1 - target.x0) * dbpp,
                      target.y1 - target.y0, 1);
    rv_stage_give(stage);
    __atomic_fetch_add(&b->pixels, R.pixels, __ATOMIC_RELAXED);
}

static int rv_overlaps(const uint8_t *a, size_t aLen, const uint8_t *b, size_t bLen) {
    return a && b && (uintptr_t)a < (uintptr_t)b + bLen && (uintptr_t)b < (uintptr_t)a + aLen;
}
static int rv_texture_is_target(const RvRaster *R, const RvTex *t) {
    return rv_overlaps(t->base, t->len, R->dst, R->dstLen) ||
           rv_overlaps(t->alpha, t->alphaLen, R->dst, R->dstLen) ||
           rv_overlaps(t->base, t->len, R->dstAlpha, R->dstAlphaLen) ||
           rv_overlaps(t->alpha, t->alphaLen, R->dstAlpha, R->dstAlphaLen);
}

/* Rasterise all triangles of a draw; returns how many had vertices. slow: textures 0 and 1 (bits 0, 1) and the target
 * (bit 2) are in memory that is slow to read. */
static uint32_t rv_raster_draw(RvRaster *R, const RvVert *verts, const uint8_t *ok, NSUInteger count,
                               int single, unsigned slow) {
    RvBands b = {.R = R, .verts = verts, .ok = ok, .count = count, .step = single ? 3 : 1};
    const RvBox clip = {R->clipX0, R->clipY0, R->clipX1, R->clipY1};
    uint32_t tris = 0;
    size_t area = 0;
    if (rv_box_empty(clip)) return 0;
    int whole =
        (R->hasT0 && rv_texture_is_target(R, &R->t0)) || (R->hasT1 && rv_texture_is_target(R, &R->t1));
    b.y0 = clip.y1;
    b.y1 = clip.y0;
    for (NSUInteger k = 0; k + 2 < count; k += b.step) {
        if (!ok[k] || !ok[k + 1] || !ok[k + 2]) continue;
        ++tris;
        for (int i = 0; i < 3; ++i)
            if (!(__builtin_fabsf(verts[k + i].x) <= RV_FAR && __builtin_fabsf(verts[k + i].y) <= RV_FAR))
                whole = 1; /* not finite, too */
        if (whole) continue;
        const RvBox box = rv_tri_box(&verts[k], clip);
        if (box.y0 >= box.y1) continue;
        area += rv_box_area(box) / 2;
        if (box.y0 < b.y0) b.y0 = box.y0;
        if (box.y1 > b.y1) b.y1 = box.y1;
    }
    if (whole) { /* far corners; or a texture that is also the target and is read as the rows get written */
        for (NSUInteger k = 0; k + 2 < count; k += b.step)
            if (ok[k] && ok[k + 1] && ok[k + 2]) rv_raster_tri(R, &verts[k], &verts[k + 1], &verts[k + 2]);
        return tris;
    }
    if (b.y0 >= b.y1) return tris;
    /* these sample texture 0 at places of their own: the summed-area table, a distance field's gradient */
    const int plain = !R->sdfPath && R->fs != RV_FS_GLASS;
    b.slow[0] = (slow & 1u) && R->hasT0 && plain && R->fs != RV_FS_VBLUR;
    b.slow[1] = (slow & 2u) && R->hasT1 && plain;
    b.slowDst = (slow & 4u) != 0;
    if (R->fs == RV_FS_GLASS_TEX) b.reach[0] = 1.5f;
    if (R->fs == RV_FS_BLUR) {
        for (int i = 0; i < 16; ++i) {
            const float r = __builtin_fabsf(R->blurOff[i]) * (float)(i & 1 ? R->t0.h : R->t0.w);
            if (r > b.reach[0]) b.reach[0] = r;
        }
        if (!(b.reach[0] < 256.0f)) b.slow[0] = 0;
    }
    b.bands = area < RV_BAND_MIN_PIXELS ? 1 : (b.y1 - b.y0 + RV_BAND_ROWS - 1) / RV_BAND_ROWS;
    if (b.bands == 1)
        rv_band(&b, 0);
    else
        malum_apply((size_t)b.bands, &b, rv_band);
    R->pixels += b.pixels;
    return tris;
}
