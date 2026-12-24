/* Does what the CPU writes into fresh write-combined memory stay there? A kernel that leaves the zero lines of its
 * cacheable zero-fill dirty (a76_cache.S) lets them be evicted over it later, 64 bytes at a time.
 *
 * Build on a Mac: clang -O2 -framework IOSurface -framework CoreFoundation malum-xlate/q8b/stale_lines.c -o stale_lines
 * Run on the board, as any user: ./stale_lines
 * "write-combined: 0 lines lost" means memory is sound; lost lines, zero ones above all, mean the hooks are missing
 * or do not cover this path. "write-back" is the control and loses nothing either way. Exit status 1: lines lost. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurfaceRef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { SIDE = 1024, SURFACES = 48, LINE = 64, BYTES = SIDE * SIDE * 4, THRASH = 64 << 20 };

static IOSurfaceRef surface(int32_t cache_mode) {
    const int32_t side = SIDE, four = 4, row = SIDE * 4;
    const void *keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfaceBytesPerRow,
                          kIOSurfaceCacheMode};
    const int32_t values[] = {side, side, four, row, cache_mode};
    CFNumberRef numbers[5];
    for (int i = 0; i < 5; i++)
        numbers[i] = CFNumberCreate(NULL, kCFNumberSInt32Type, &values[i]);
    CFDictionaryRef d = CFDictionaryCreate(NULL, keys, (const void **)numbers, 5,
                                           &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(d);
    for (int i = 0; i < 5; i++)
        CFRelease(numbers[i]);
    return s;
}

int main(void) {
    static const struct {
        const char *name;
        int32_t mode; /* kIOMapDefaultCache, kIOMapWriteCombineCache */
    } modes[] = {{"write-back", 0}, {"write-combined", 0x400}};
    volatile uint8_t *other = malloc(THRASH);
    uint8_t expected[LINE], zero[LINE] = {0};
    memset(expected, 0xa5, LINE);
    unsigned long long all = 0;
    for (unsigned m = 0; other && m < 2; m++) {
        static IOSurfaceRef made[SURFACES]; /* kept until the end: each one gets pages of its own */
        unsigned long long lost = 0, zeros = 0, lines = 0;
        for (int i = 0; i < SURFACES; i++) {
            made[i] = surface(modes[m].mode);
            if (!made[i] || IOSurfaceLock(made[i], 0, NULL)) {
                fprintf(stderr, "no surface\n");
                return 2;
            }
            uint8_t *p = IOSurfaceGetBaseAddress(made[i]);
            memset(p, 0xa5, BYTES);
            __asm__ volatile("" ::"r"(p) : "memory");
            for (size_t o = 0; o < THRASH; o += LINE) /* evicts what is left in the caches */
                other[o]++;
            for (size_t o = 0; o < BYTES; o += LINE, lines++)
                if (memcmp(p + o, expected, LINE)) {
                    lost++;
                    zeros += !memcmp(p + o, zero, LINE);
                }
            IOSurfaceUnlock(made[i], 0, NULL);
        }
        printf("%s: %llu lines lost of %llu (%llu of them zero)\n", modes[m].name, lost, lines, zeros);
        all += lost;
        for (int i = 0; i < SURFACES; i++)
            CFRelease(made[i]);
    }
    return all != 0;
}
