/* What a WindowServer frame costs on the CPU: the rasteriser and the present before and after bands and damage. The
 * frames have the sizes, formats, blending and draw counts of a login and a desktop at 1920x1080 on a 4K display; the
 * pictures in them are made up. Shared surfaces are real IOSurfaces, cached and uncached. Every
 * result is compared byte by byte with the old code's.
 *
 * clang -std=gnu11 -O2 -mcpu=cortex-a76 -Wno-unused-function -I malum-metal -I malum-metal/compositor \
 *     tests/graphics/bench_desktop.c -framework IOSurface -framework CoreFoundation -o bench_desktop */
#include "raster_host.h"
#include "present.h"
#include <IOSurface/IOSurface.h>

enum { W = 1920, H = 1080, ROUNDS = 15 };

typedef struct {
    MalumBitmap b;
} Surface;

static Surface surface(int width, int height, int format, int cache) {
    const int element = (int)malum_bpp((size_t)format), pitch = (width * element + 127) & ~127;
    CFMutableDictionaryRef d =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const CFStringRef keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfaceBytesPerRow,
                                kIOSurfaceCacheMode};
    const int values[] = {width, height, element, pitch, cache};
    for (int i = 0; i < 5; ++i) {
        CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &values[i]);
        CFDictionarySetValue(d, keys[i], n);
        CFRelease(n);
    }
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(d);
    if (!s || IOSurfaceLock(s, 0, NULL)) exit(1);
    Surface r = {{IOSurfaceGetBaseAddress(s), IOSurfaceGetBytesPerRow(s), IOSurfaceGetAllocSize(s), (size_t)width,
                  (size_t)height, (size_t)format}};
    r.b.length = r.b.pitch * r.b.height;
    return r;
}

/* Something like windows and text: flat areas, edges, some noise; opaque unless `clear`. */
static void paint(MalumBitmap b, int clear) {
    for (size_t y = 0; y < b.height; ++y)
        for (size_t x = 0; x < b.width; ++x) {
            const size_t n = (x * 2654435761u) ^ (y * 40503u * 65537u);
            uint32_t c = 0xff000000u | (uint32_t)((x / 97 * 31 + y / 61 * 17) & 255) * 0x010203u;
            if ((n >> 13) % 7 == 0) c ^= (uint32_t)(n >> 9) & 0x3f3f3f;
            if (clear) c = (n >> 11) % 3 ? 0 : malum_over(0x40101010u, 0);
            malum_write(b.base + y * b.pitch, x, b.format, c);
        }
}

typedef struct {
    RvRaster R;
    RvVert v[6 * 64];
    int quads;
    unsigned slow;
} Draw;

static RvTex texture(MalumBitmap b) {
    return (RvTex){.base = b.base, .pitch = b.pitch, .len = b.length, .w = (int)b.width, .h = (int)b.height,
                   .pf = b.format, .normalized = 1, .linear = 1};
}

static Draw *add(Draw *list, int *count, MalumBitmap target, const MalumBitmap *source, int fs, int blend, unsigned slow) {
    Draw *d = &list[(*count)++];
    memset(d, 0, sizeof *d);
    RvRaster *R = &d->R;
    R->dst = target.base, R->dstPitch = target.pitch, R->dstLen = target.length;
    R->dstW = R->clipX1 = (int)target.width, R->dstH = R->clipY1 = (int)target.height;
    R->dstPf = target.format, R->fs = fs, R->wmask = 15;
    R->blendOn = blend, R->sRGB = R->sA = 1, R->dRGB = R->dA = 5;
    if (source) R->t0 = texture(*source), R->hasT0 = 1;
    d->slow = slow;
    return d;
}

static void rect(Draw *d, float x, float y, float w, float h, float u, float v, float tw, float th, float alpha) {
    const RvTex *t = &d->R.t0;
    const float a = d->R.hasT0 ? 1.0f / (float)t->w : 0, b = d->R.hasT0 ? 1.0f / (float)t->h : 0;
    quad(d->v + 6 * d->quads++, x, y, x + w, y + h, (float[]){u * a, v * b, (u + tw) * a, (v + th) * b}, (float[4]){0},
         (float[]){alpha, alpha, alpha, alpha});
}

static double run(Draw *list, int count, int bands, uint64_t *pixels) {
    static uint8_t ok[6 * 64];
    memset(ok, 1, sizeof ok);
    const double start = seconds();
    *pixels = 0;
    for (int i = 0; i < count; ++i) {
        Draw *d = &list[i];
        d->R.pixels = 0;
        if (bands)
            rv_raster_draw(&d->R, d->v, ok, 6 * (NSUInteger)d->quads, 1, d->slow);
        else
            raster_plain(&d->R, d->v, ok, 6 * (NSUInteger)d->quads, 1);
        *pixels += d->R.pixels;
    }
    return (seconds() - start) * 1e3;
}

static int by_value(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}
static double median(double *t) {
    qsort(t, ROUNDS, sizeof *t, by_value);
    return t[ROUNDS / 2];
}

static void frame(const char *name, Draw *list, int count, MalumBitmap target) {
    double t[3][ROUNDS];
    uint64_t pixels = 0, first = 0;
    const size_t bytes = target.length;
    uint8_t *start = malloc(bytes), *result = malloc(bytes), *check = malloc(bytes);
    memcpy(start, target.base, bytes);
    for (int round = 0; round < ROUNDS; ++round)
        for (int how = 0; how < 3; ++how) { /* before; bands on one core; bands */
            memcpy(target.base, start, bytes);
            one_thread = how == 1;
            t[how][round] = run(list, count, how, &pixels);
            one_thread = false;
            if (!how) {
                first = pixels;
                memcpy(result, target.base, bytes);
                continue;
            }
            memcpy(check, target.base, bytes);
            if (pixels != first || memcmp(check, result, bytes)) {
                printf("DIFFERENT: %s\n", name);
                exit(1);
            }
        }
    const double before = median(t[0]), single = median(t[1]), after = median(t[2]);
    printf("  %-44s %8.2f %8.2f %8.2f   %5.1fx  (%.1f Mpx, %d draws)\n", name, before, single, after, before / after,
           (double)pixels / 1e6, count);
    memcpy(target.base, start, bytes);
    free(start), free(result), free(check);
}

static Draw list[64];

static void frames(int cache) {
    const Surface screen = surface(W, H, 80, cache), wide = surface(W, H, 554, cache), rgba = surface(W, 1152, 70, cache);
    const Surface shade = surface(1000, 700, 80, cache), icons = surface(1024, 128, 115, cache);
    const Surface text = surface(512, 512, 10, cache), glyphs = surface(84, 103, 30, cache);
    paint(screen.b, 0), paint(wide.b, 0), paint(rgba.b, 0), paint(shade.b, 1), paint(icons.b, 0), paint(text.b, 1);
    paint(glyphs.b, 1);
    int n = 0;
    Draw *d;

    d = add(list, &n, wide.b, NULL, RV_FS_COLOR, 0, 4), rect(d, 0, 0, W, H, 0, 0, 0, 0, 1);
    d = add(list, &n, wide.b, &glyphs.b, RV_FS_QC, 1, 5), d->R.qcOp = RV_OP_IMG, d->R.qcIn0 = RV_IN_RRRG;
    rect(d, 918, 489, 84, 103, 0, 0, 84, 103, 1);
    d = add(list, &n, screen.b, &wide.b, RV_FS_TEX, 0, 5), rect(d, 0, 0, W, H, 0, 0, W, H, 1);
    frame("login start: wide colour window", list, n, screen.b);

    n = 0;
    d = add(list, &n, screen.b, &rgba.b, RV_FS_TEX, 0, 5), rect(d, 0, 0, W, H, 0, 0, W, H, 1);
    frame("one full-screen RGBA picture", list, n, screen.b);

    n = 0;
    d = add(list, &n, screen.b, &wide.b, RV_FS_TEX, 0, 5), rect(d, 0, 0, W, H, 0, 0, W, H, 1);
    d = add(list, &n, screen.b, &rgba.b, RV_FS_TEX, 1, 5), rect(d, 0, 0, W, H, 0, 0, W, H, .5f);
    frame("cross-fade of two full screens", list, n, screen.b);

    n = 0; /* the desktop: wallpaper, menu bar, a window with its shadow, the Dock, text */
    d = add(list, &n, screen.b, &wide.b, RV_FS_TEX, 0, 5), rect(d, 0, 0, W, H, 0, 0, W, H, 1);
    d = add(list, &n, screen.b, NULL, RV_FS_COLOR, 1, 4), rect(d, 0, 0, W, 30, 0, 0, 0, 0, .4f);
    d = add(list, &n, screen.b, &shade.b, RV_FS_TEX, 1, 5), rect(d, 400, 150, 1000, 700, 0, 0, 1000, 700, 1);
    d = add(list, &n, screen.b, &rgba.b, RV_FS_TEX, 0, 5), rect(d, 440, 190, 920, 610, 100, 100, 920, 610, 1);
    for (int i = 0; i < 14; ++i) {
        d = add(list, &n, screen.b, &icons.b, RV_FS_TEX, 1, 5);
        rect(d, 460 + 72 * (float)i, 1000, 64, 64, 64 * (float)i, 0, 128, 128, 1);
    }
    for (int i = 0; i < 24; ++i) {
        d = add(list, &n, screen.b, &text.b, RV_FS_TEX_ALPHA, 1, 5), d->R.t0.alphaOnly = 1;
        for (int k = 0; k < 40; ++k)
            rect(d, 460 + 9 * (float)k, 200 + 20 * (float)i, 9, 16, 9 * (float)k, 16 * (float)i, 9, 16, 1);
    }
    frame("desktop: wallpaper, window, Dock, text", list, n, screen.b);

    n = 0;
    d = add(list, &n, screen.b, &rgba.b, RV_FS_TEX, 0, 5), rect(d, 600, 500, 120, 20, 100, 100, 120, 20, 1);
    d = add(list, &n, screen.b, &text.b, RV_FS_TEX_ALPHA, 1, 5), d->R.t0.alphaOnly = 1;
    for (int k = 0; k < 12; ++k)
        rect(d, 602 + 9 * (float)k, 502, 9, 16, 9 * (float)k, 16, 9, 16, 1);
    frame("a word typed", list, n, screen.b);
}

/* Until now: every row of the display scaled anew (scale.h), on all cores. */
typedef struct {
    MalumBitmap dst, src;
    uint8_t *memory;
    size_t each;
} Old;
static void old_strip(void *context, size_t i) {
    const Old *o = context;
    const size_t rows = o->dst.height;
    malum_scale_rows(o->dst, o->src, (MalumCoverage){0}, (MalumLayer){0, 0, o->dst.width, rows},
                     (MalumClip){0, 0, o->dst.width, rows}, rows * i / 16, rows * (i + 1) / 16, o->memory + i * o->each);
}

static void presents(int cache) {
    static const char *names[] = {"present: nothing changed", "present: a word typed (120x20)",
                                  "present: a window moved (1000x700)", "present: everything changed"};
    static const int box[4][4] = {{0, 0, 0, 0}, {600, 500, 120, 20}, {400, 150, 1000, 700}, {0, 0, W, H}};
    const Surface source = surface(W, H, 80, cache), a = surface(2 * W, 2 * H, 80, cache), b = surface(2 * W, 2 * H, 80, cache);
    paint(source.b, 0);
    Old old = {a.b, source.b, NULL, (malum_scaler_bytes(W, 2 * W) + 127) & ~(size_t)127};
    old.memory = malloc(16 * old.each);
    MalumPresented shown = {0};
    uint8_t *x = malloc(a.b.length), *y = malloc(a.b.length);
    const MalumLayer layer = {0, 0, 2 * W, 2 * H};
    const MalumClip clip = {0, 0, 2 * W, 2 * H};
    malum_present(&shown, b.b, source.b, (MalumCoverage){0}, layer, clip, 0, true, malum_apply);
    for (int k = 0; k < 4; ++k) {
        double t[2][ROUNDS];
        ptrdiff_t written = 0;
        for (int round = 0; round < ROUNDS; ++round) {
            for (int row = box[k][1]; row < box[k][1] + box[k][3]; ++row)
                for (int i = box[k][0]; i < box[k][0] + box[k][2]; ++i)
                    ((uint32_t *)(source.b.base + (size_t)row * source.b.pitch))[i] = 0xff000000u + (uint32_t)(i * row * (round + 3));
            double start = seconds();
            malum_apply(16, &old, old_strip);
            t[0][round] = (seconds() - start) * 1e3;
            start = seconds();
            written = malum_present(&shown, b.b, source.b, (MalumCoverage){0}, layer, clip, 0, false, malum_apply);
            t[1][round] = (seconds() - start) * 1e3;
            memcpy(x, a.b.base, a.b.length), memcpy(y, b.b.base, b.b.length);
            if (written < 0 || memcmp(x, y, a.b.length)) printf("DIFFERENT: %s\n", names[k]), exit(1);
        }
        const double before = median(t[0]), after = median(t[1]);
        printf("  %-44s %8.2f %8s %8.2f   %5.1fx  (%.2f of 8.29 Mpx written)\n", names[k], before, "", after,
               before / after, (double)written / 1e6);
    }
}

int main(void) {
    static const struct {
        const char *name;
        int cache;
    } modes[] = {{"cached", 0}, {"uncached", 0x100}, {"write-combined", 0x400}};
    printf("median of %d, ms; every result is byte-identical to the old code's\n", ROUNDS);
    for (int i = 0; i < 3; ++i) {
        printf("%-46s %8s %8s %8s\n", modes[i].name, "before", "1 core", "after");
        frames(modes[i].cache);
        presents(modes[i].cache);
    }
}
