/* The scenes' surfaces for the board, where the back end takes them through mvk_surface.c */
#include <IOSurface/IOSurfaceRef.h>
#include "scene.h"

static IOSurfaceRef made;
const bool test_has_screen = false;
const uint32_t *test_screen_memory(void) {
    return NULL;
}
uint32_t test_surface(uint32_t width, uint32_t height) {
    int32_t v[] = {(int32_t)width, (int32_t)height, 4, (int32_t)width * 4};
    const void *keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement,
                          kIOSurfaceBytesPerRow};
    const void *values[4];
    for (int i = 0; i < 4; i++)
        values[i] = CFNumberCreate(NULL, kCFNumberSInt32Type, &v[i]);
    CFDictionaryRef d = CFDictionaryCreate(NULL, keys, values, 4, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
    made = IOSurfaceCreate(d);
    return made ? IOSurfaceGetID(made) : 0;
}
void *test_surface_memory(void) {
    return IOSurfaceGetBaseAddress(made);
}
