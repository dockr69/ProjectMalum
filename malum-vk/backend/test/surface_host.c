/* mvk_surface.c for Lavapipe, which takes the CPU's own mapping of the surface */
#include "mvk.h"
#include <IOSurface/IOSurfaceRef.h>
#include "test/scene.h"

const char *const mvk_surface_extensions[] = {"VK_EXT_external_memory_host"};
const unsigned mvk_surface_extension_count = 1;
const bool mvk_surface_pitch = false;
const VkExternalMemoryHandleTypeFlagBits mvk_surface_handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;

void mvk_surface_close(void *surface) {
    CFRelease(surface);
}
bool mvk_surface_open(uint32_t id, VkBufferUsageFlags usage, struct mvk_bo *bo) {
    IOSurfaceRef surface = IOSurfaceLookup(id);
    if (!surface) return false;
    *bo = (struct mvk_bo){.size = IOSurfaceGetAllocSize(surface), .surface = surface, .id = id};
    const VkExternalMemoryHandleTypeFlagBits type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    const VkExternalMemoryBufferCreateInfo from = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL,
                                                   type};
    const VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &from, .size = bo->size,
                                   .usage = usage};
    const VkImportMemoryHostPointerInfoEXT import = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
                                                     NULL, type, IOSurfaceGetBaseAddress(surface)};
    const VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, bo->size,
                                     gpu.surface_type};
    if (bo->size && vk.CreateBuffer(gpu.dev, &ci, NULL, &bo->buffer) == VK_SUCCESS &&
        vk.AllocateMemory(gpu.dev, &ai, NULL, &bo->memory) == VK_SUCCESS &&
        vk.BindBufferMemory(gpu.dev, bo->buffer, bo->memory, 0) == VK_SUCCESS)
        return true;
    vk.DestroyBuffer(gpu.dev, bo->buffer, NULL);
    vk.FreeMemory(gpu.dev, bo->memory, NULL);
    CFRelease(surface);
    return false;
}

static IOSurfaceRef made;
static const uint32_t *screen;
const bool test_has_screen = true;
const uint32_t *test_screen_memory(void) {
    return screen;
}
/* The screen of the host's test: a surface of this many bytes, which the checks read. */
bool mvk_surface_screen(uint64_t size, VkBufferUsageFlags usage, struct mvk_bo *bo) {
    extern uint32_t test_surface(uint32_t width, uint32_t height);
    const uint32_t id = test_surface((uint32_t)(size / 4), 1);
    if (!id || !mvk_surface_open(id, usage, bo)) return false;
    screen = bo->map = IOSurfaceGetBaseAddress(bo->surface);
    bo->size = size;
    return true;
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
