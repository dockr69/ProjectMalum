#pragma once
/* The plug-in's CPU rasteriser on its own, for tests and measurements on a Mac. */
#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
typedef unsigned long NSUInteger;
#define MALUM_CPU_COMPOSITOR 1
#include "blit.h"
#include "integral.h"
#include "vblur_window.h"
#include "plugin/raster_pixels.inc"
#include "plugin/raster_effects.inc"
#include "plugin/raster_rows.inc"
#include "plugin/raster_triangle.inc"
static bool one_thread;
static void malum_apply(size_t count, void *context, void (*work)(void *, size_t)) {
    for (size_t i = 0; one_thread && i < count; ++i)
        work(context, i);
    if (one_thread) return;
    dispatch_apply_f(count, DISPATCH_APPLY_AUTO, context, work);
}
#include "plugin/raster_bands.inc"

/* The draw as it was before the bands. */
static inline uint32_t raster_plain(RvRaster *R, const RvVert *v, const uint8_t *ok, NSUInteger count, int single) {
    uint32_t tris = 0;
    if (R->clipX0 >= R->clipX1 || R->clipY0 >= R->clipY1) return 0;
    for (NSUInteger k = 0; k + 2 < count; k += single ? 3 : 1) {
        if (!ok[k] || !ok[k + 1] || !ok[k + 2]) continue;
        rv_raster_tri(R, &v[k], &v[k + 1], &v[k + 2]);
        ++tris;
    }
    return tris;
}

static inline double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* Two triangles of an upright rectangle, coordinates u0 v0 u1 v1 at its corners. */
static inline void quad(RvVert *v, float x0, float y0, float x1, float y1, const float t0[4], const float t1[4],
                        const float color[4]) {
    static const int corner[6] = {0, 1, 3, 3, 2, 0};
    for (int i = 0; i < 6; ++i) {
        const int right = corner[i] & 1, down = corner[i] >> 1;
        v[i] = (RvVert){right ? x1 : x0,       down ? y1 : y0,         right ? t0[2] : t0[0], down ? t0[3] : t0[1],
                        right ? t1[2] : t1[0], down ? t1[3] : t1[1], color[0], color[1], color[2], color[3]};
    }
}
