/* Turnip (argv[1], the ICD) with an IOSurface as VkDeviceMemory: imports it by its id (drmMalumSurfaceFD), binds a
 * linear image with the surface's own bytes per row, clears it and gives everything back in the order an application
 * may choose. Prints one "PASS <step>" per step; exits non-zero at the first failure.
 * --no-gpu: the host's fake GPU (tests/turnip_fake_backend.cpp), which has surface 7 and executes nothing: the test
 * looks for the surface's address and pitch in the command stream instead. Without it: a real IOSurface on the
 * board's GPU, whose pixels the CPU reads after the cache maintenance that docs/research/
 * 2026-12-22-q8b-metal-v3d-coupling.md describes. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <IOSurface/IOSurface.h>
#include <vulkan/vulkan.h>

#define STEP(cond, name)                                                                                     \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            fprintf(stderr, "FAIL %s (line %d)\n", name, __LINE__);                                          \
            return 1;                                                                                        \
        }                                                                                                    \
        printf("PASS %s\n", name);                                                                           \
    } while (0)

/* 5504 bytes per row: a multiple of 64, but not the 5632 Turnip would choose for this width itself */
enum { W = 1366, H = 768, PITCH = 5504, FAKE_ID = 7 };

static PFN_vkAllocateMemory alloc_memory;
static int (*surface_fd)(uint32_t);

/* one import, as the Metal plug-in would do it; a descriptor Turnip did not take is closed here */
static VkResult import(VkDevice dev, uint32_t id, VkDeviceSize size, uint32_t type, VkImage image,
                       VkDeviceMemory *mem) {
    const int fd = surface_fd(id);
    if (fd < 0) return VK_ERROR_UNKNOWN;
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, image, VK_NULL_HANDLE};
    VkImportMemoryFdInfoKHR imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, &ded,
                                   VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd};
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, size, type};
    const VkResult r = alloc_memory(dev, &mai, NULL, mem);
    const int closed = close(fd) != 0;
    return closed == (r == VK_SUCCESS) ? r : VK_ERROR_UNKNOWN; /* Turnip closes it exactly on success */
}

static IOSurfaceRef real_surface(void) {
    const int w = W, h = H, bpe = 4, pitch = PITCH, fmt = 'BGRA';
    const void *keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfaceBytesPerRow,
                          kIOSurfacePixelFormat};
    const int *values[] = {&w, &h, &bpe, &pitch, &fmt};
    CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks,
                                                         &kCFTypeDictionaryValueCallBacks);
    for (int i = 0; i < 5; ++i) {
        CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, values[i]);
        CFDictionarySetValue(d, keys[i], n);
        CFRelease(n);
    }
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(d);
    return s;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const int fake = argc > 2 && strcmp(argv[2], "--no-gpu") == 0;
    void *icd = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!icd) fprintf(stderr, "%s\n", dlerror());
    STEP(icd != NULL, "dlopen");
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(icd, "vk_icdGetInstanceProcAddr");
    surface_fd = (int (*)(uint32_t))dlsym(icd, "drmMalumSurfaceFD");
    void (*fake_surface)(uint64_t) = (void (*)(uint64_t))dlsym(icd, "malum_fake_surface");
    int (*fake_refs)(void) = (int (*)(void))dlsym(icd, "malum_fake_surface_refs");
    uint64_t (*fake_iova)(void) = (uint64_t (*)(void))dlsym(icd, "malum_fake_surface_iova");
    uint32_t (*count_words)(uint64_t, uint32_t) = (uint32_t (*)(uint64_t, uint32_t))dlsym(icd, "malum_fake_count_words");
    STEP(gipa && surface_fd && fake == (fake_surface && fake_refs && fake_iova && count_words), "symbols");

    IOSurfaceRef surf = NULL;
    uint32_t id = FAKE_ID;
    VkDeviceSize size = (VkDeviceSize)PITCH * H, pitch = PITCH;
    if (fake) {
        fake_surface(size);
    } else {
        surf = real_surface();
        STEP(surf != NULL, "iosurface");
        id = IOSurfaceGetID(surf);
        size = IOSurfaceGetAllocSize(surf);
        pitch = IOSurfaceGetBytesPerRow(surf);
    }

    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "turnip_surface", 1, NULL, 0, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    VkInstance inst = VK_NULL_HANDLE;
    STEP(create_instance && create_instance(&ici, NULL, &inst) == VK_SUCCESS, "instance");
#define I(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
    I(vkEnumeratePhysicalDevices);
    I(vkGetPhysicalDeviceMemoryProperties);
    I(vkGetPhysicalDeviceImageFormatProperties2);
    I(vkCreateDevice);
    I(vkGetDeviceProcAddr);
    I(vkDestroyInstance);
    uint32_t n = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    STEP(vkEnumeratePhysicalDevices(inst, &n, &pd) == VK_SUCCESS && n == 1, "physical_device");
    const char *exts[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                          "VK_EXT_image_drm_format_modifier"};
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 3, exts, NULL};
    VkDevice dev = VK_NULL_HANDLE;
    STEP(vkCreateDevice(pd, &dci, NULL, &dev) == VK_SUCCESS, "device");
#define D(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name)
    D(vkMapMemory);
    D(vkFlushMappedMemoryRanges);
    D(vkInvalidateMappedMemoryRanges);
    D(vkFreeMemory);
    D(vkGetDeviceQueue);
    D(vkCreateFence);
    D(vkQueueSubmit);
    D(vkWaitForFences);
    D(vkDestroyFence);
    D(vkDestroyDevice);
    D(vkCreateImage);
    D(vkDestroyImage);
    D(vkGetImageMemoryRequirements);
    D(vkGetImageSubresourceLayout);
    D(vkBindImageMemory);
    D(vkCreateCommandPool);
    D(vkDestroyCommandPool);
    D(vkAllocateCommandBuffers);
    D(vkBeginCommandBuffer);
    D(vkCmdClearColorImage);
    D(vkCmdPipelineBarrier);
    D(vkEndCommandBuffer);
    alloc_memory = (PFN_vkAllocateMemory)vkGetDeviceProcAddr(dev, "vkAllocateMemory");

    /* the type that says what a surface's mapping is: cached, not coherent */
    const VkMemoryPropertyFlags cached = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((mp.memoryTypes[i].propertyFlags & (cached | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == cached) type = i;
    STEP(type != UINT32_MAX, "cached_non_coherent_type");

    /* the image: DRM_FORMAT_MOD_LINEAR (0) with the surface's bytes per row */
    const VkFormat fmt = VK_FORMAT_B8G8R8A8_UNORM;
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkPhysicalDeviceExternalImageFormatInfo ei = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO, NULL,
                                                  VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT, &ei, 0, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkPhysicalDeviceImageFormatInfo2 fi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2, &mi, fmt,
                                           VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, usage, 0};
    VkExternalImageFormatProperties ep = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES};
    VkImageFormatProperties2 fp = {.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &ep};
    STEP(vkGetPhysicalDeviceImageFormatProperties2(pd, &fi, &fp) == VK_SUCCESS &&
             (ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT),
         "linear_importable");
    VkSubresourceLayout pl = {0, 0, pitch, 0, 0};
    VkImageDrmFormatModifierExplicitCreateInfoEXT me = {
        VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, NULL, 0, 1, &pl};
    VkExternalMemoryImageCreateInfo xi = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &me,
                                          VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &xi, 0, VK_IMAGE_TYPE_2D, fmt, {W, H, 1}, 1, 1,
                            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, usage,
                            VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    /* what the A690's layout code refuses: 64 bytes for up to 4 bytes per pixel, 128 for 8, 256 for 16 */
    static const struct {
        VkFormat fmt;
        VkDeviceSize pitch;
        int ok;
    } pitches[] = {{VK_FORMAT_B8G8R8A8_UNORM, 5504, 1},        {VK_FORMAT_B8G8R8A8_UNORM, 5504 + 32, 0},
                   {VK_FORMAT_R8_UNORM, 1408, 1},              {VK_FORMAT_R8_UNORM, 1408 + 16, 0},
                   {VK_FORMAT_R16G16B16A16_SFLOAT, 11008, 1},  {VK_FORMAT_R16G16B16A16_SFLOAT, 11008 + 64, 0},
                   {VK_FORMAT_R32G32B32A32_SFLOAT, 22016, 1},  {VK_FORMAT_R32G32B32A32_SFLOAT, 22016 + 128, 0}};
    int right = 0;
    const int npitch = sizeof pitches / sizeof *pitches;
    VkImage img = VK_NULL_HANDLE;
    for (int i = 0; i < npitch; ++i) {
        ii.format = pitches[i].fmt;
        pl.rowPitch = pitches[i].pitch;
        const VkResult r = vkCreateImage(dev, &ii, NULL, &img);
        right += r == (pitches[i].ok ? VK_SUCCESS : VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT);
        if (r == VK_SUCCESS) vkDestroyImage(dev, img, NULL);
    }
    STEP(right == npitch, "pitch_alignment");
    ii.format = fmt;
    pl.rowPitch = pitch;
    STEP(vkCreateImage(dev, &ii, NULL, &img) == VK_SUCCESS, "image");
    VkImageSubresource sr = {VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, 0, 0};
    VkSubresourceLayout got;
    vkGetImageSubresourceLayout(dev, img, &sr, &got);
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, img, &mr);
    STEP(got.offset == 0 && got.rowPitch == pitch && mr.size <= size && (mr.memoryTypeBits >> type & 1u),
         "explicit_pitch");

    /* imports that must fail leave nothing behind and the descriptor with us */
    VkDeviceMemory mem = VK_NULL_HANDLE, mem2 = VK_NULL_HANDLE;
    if (fake) {
        STEP(import(dev, 8, size, type, img, &mem) == VK_ERROR_INVALID_EXTERNAL_HANDLE, "unknown_surface");
        STEP(import(dev, id, size + 65536, type, img, &mem) == VK_ERROR_INVALID_EXTERNAL_HANDLE && fake_refs() == 0,
             "larger_than_surface");
    }
    STEP(import(dev, id, size, type, img, &mem) == VK_SUCCESS && (!fake || fake_refs() == 1), "import");
    STEP(import(dev, id, size, type, img, &mem2) == VK_SUCCESS && (!fake || fake_refs() == 1), "import_again");
    if (fake)
        STEP(import(dev, id, size + 65536, type, img, &(VkDeviceMemory){0}) == VK_ERROR_INVALID_EXTERNAL_HANDLE &&
                 fake_refs() == 1,
             "failed_import_keeps_buffer");
    STEP(vkBindImageMemory(dev, img, mem2, 0) == VK_SUCCESS, "bind");
    vkFreeMemory(dev, mem, NULL); /* the first one goes, the second keeps the buffer */
    STEP(!fake || fake_refs() == 1, "free_first");

    void *p = NULL;
    STEP(vkMapMemory(dev, mem2, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS && p, "map");
    memset(p, 0x5a, (size_t)size);
    VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, mem2, 0, VK_WHOLE_SIZE};
    STEP(vkFlushMappedMemoryRanges(dev, 1, &range) == VK_SUCCESS, "clean_before_gpu");

    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0};
    VkCommandPool pool = VK_NULL_HANDLE;
    STEP(vkCreateCommandPool(dev, &cpi, NULL, &pool) == VK_SUCCESS, "command_pool");
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    STEP(vkAllocateCommandBuffers(dev, &cai, &cb) == VK_SUCCESS && vkBeginCommandBuffer(cb, &cbi) == VK_SUCCESS,
         "begin");
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
                               VK_QUEUE_FAMILY_IGNORED, img, all};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
                         &ib);
    const VkClearColorValue red = {.float32 = {1.0f, 0.0f, 0.0f, 1.0f}};
    vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_GENERAL, &red, 1, &all);
    /* out of the GPU's own caches into memory */
    ib.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    ib.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 0, NULL, 1, &ib);
    STEP(vkEndCommandBuffer(cb) == VK_SUCCESS, "end");
    /* the clear writes to the surface's address with its pitch (RB_A2D_DEST_BUFFER_BASE, _PITCH in 64 bytes) */
    if (fake) STEP(count_words(fake_iova(), (uint32_t)pitch / 64) > 0, "clear_targets_surface");

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0, 0, &queue);
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
    VkFence fence = VK_NULL_HANDLE;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
    STEP(vkCreateFence(dev, &fci, NULL, &fence) == VK_SUCCESS && vkQueueSubmit(queue, 1, &si, fence) == VK_SUCCESS,
         "submit_clear");
    STEP(vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull) == VK_SUCCESS, "clear_fence");
    STEP(vkInvalidateMappedMemoryRanges(dev, 1, &range) == VK_SUCCESS, "invalidate_after_gpu");
    if (!fake) {
        /* through our mapping and through the surface's own */
        IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL);
        const unsigned char *maps[2] = {p, IOSurfaceGetBaseAddress(surf)};
        uint32_t bad = 0, padding = 0;
        for (int m = 0; m < 2; ++m)
            for (int y = 0; y < H; ++y) {
                const uint32_t *row = (const uint32_t *)(maps[m] + (size_t)y * pitch);
                for (int x = 0; x < W; ++x) bad += row[x] != 0xffff0000u;
                for (int x = W; x < (int)(pitch / 4); ++x) padding += row[x] != 0x5a5a5a5au;
            }
        IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
        printf("clear: %u wrong pixels, %u changed words of row padding\n", bad, padding);
        STEP(bad == 0, "clear_readback");
    }

    vkDestroyFence(dev, fence, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkFreeMemory(dev, mem2, NULL); /* before the image, which Vulkan allows */
    vkDestroyImage(dev, img, NULL);
    STEP(!fake || fake_refs() == 0, "free_last");
    /* and once more after everything was closed */
    STEP(import(dev, id, size, type, VK_NULL_HANDLE, &mem) == VK_SUCCESS && (!fake || fake_refs() == 1), "reimport");
    vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    if (surf) CFRelease(surf);
    STEP(!fake || fake_refs() == 0, "nothing_left");
    printf("PASS turnip_surface\n");
    return 0;
}
