/* An IOSurface's memory as a buffer, through Turnip: libdrm_malum makes a descriptor that stands for the surface, and
 * the import of that descriptor has the kernel driver map the surface's own pages. */
#include "mvk.h"
#include <IOSurface/IOSurfaceRef.h>
#include <unistd.h>
#include "libdrm_malum.h"

const char *const mvk_surface_extensions[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                                              "VK_EXT_image_drm_format_modifier"};
const unsigned mvk_surface_extension_count = 3;
const bool mvk_surface_pitch = true;
const VkExternalMemoryHandleTypeFlagBits mvk_surface_handle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;

void mvk_surface_close(void *surface) {
    CFRelease(surface);
}
/* The id that stands for the screen: the kernel's a690svc::kScreenSurface. */
enum { SCREEN = 0xffffffffu };
bool mvk_surface_screen(uint64_t size, VkBufferUsageFlags usage, struct mvk_bo *bo) {
    *bo = (struct mvk_bo){.size = size};
    const VkExternalMemoryBufferCreateInfo from = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL,
                                                   VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &from, .size = size, .usage = usage};
    if (vk.CreateBuffer(gpu.dev, &ci, NULL, &bo->buffer) == VK_SUCCESS) {
        VkMemoryRequirements r;
        vk.GetBufferMemoryRequirements(gpu.dev, bo->buffer, &r);
        const int fd = drmMalumSurfaceFD(SCREEN);
        const VkImportMemoryFdInfoKHR import = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, NULL,
                                                VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd};
        const VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, r.size,
                                         gpu.surface_type};
        const bool taken = fd >= 0 && r.size <= size && r.memoryTypeBits >> gpu.surface_type & 1 &&
                           vk.AllocateMemory(gpu.dev, &ai, NULL, &bo->memory) == VK_SUCCESS;
        if (fd >= 0 && !taken) close(fd);
        if (taken && vk.BindBufferMemory(gpu.dev, bo->buffer, bo->memory, 0) == VK_SUCCESS) return true;
    }
    vk.DestroyBuffer(gpu.dev, bo->buffer, NULL);
    vk.FreeMemory(gpu.dev, bo->memory, NULL);
    return false;
}
bool mvk_surface_open(uint32_t id, VkBufferUsageFlags usage, struct mvk_bo *bo) {
    IOSurfaceRef surface = IOSurfaceLookup(id);
    if (!surface) return false;
    *bo = (struct mvk_bo){.size = IOSurfaceGetAllocSize(surface), .surface = surface, .id = id};
    const VkExternalMemoryBufferCreateInfo from = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL,
                                                   VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    const VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &from, .size = bo->size,
                                   .usage = usage};
    if (bo->size && vk.CreateBuffer(gpu.dev, &ci, NULL, &bo->buffer) == VK_SUCCESS) {
        VkMemoryRequirements r;
        vk.GetBufferMemoryRequirements(gpu.dev, bo->buffer, &r);
        const int fd = drmMalumSurfaceFD(id);
        const VkImportMemoryFdInfoKHR import = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, NULL,
                                                VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd};
        const VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &import, r.size,
                                         gpu.surface_type};
        const bool taken = fd >= 0 && r.memoryTypeBits >> gpu.surface_type & 1 &&
                           vk.AllocateMemory(gpu.dev, &ai, NULL, &bo->memory) == VK_SUCCESS;
        if (fd >= 0 && !taken) close(fd); /* the driver closes one it takes */
        if (taken && vk.BindBufferMemory(gpu.dev, bo->buffer, bo->memory, 0) == VK_SUCCESS) return true;
    }
    vk.DestroyBuffer(gpu.dev, bo->buffer, NULL);
    vk.FreeMemory(gpu.dev, bo->memory, NULL);
    CFRelease(surface);
    return false;
}
