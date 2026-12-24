/* air_compare's Vulkan device (Lavapipe) and what it draws with */
#include "air_compare_vk.h"
#include <math.h>
#include "util/half_float.h"

static VkInstance inst;
static VkPhysicalDevice pd;
VkDevice dev;
VkQueue queue;
VkCommandPool pool;
PFN_vkGetDeviceProcAddr gdpa;
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *d) {
    (void)d;
    return air_vk_nir_options(dev);
}
float cmp_texel(unsigned slot, unsigned x, unsigned y, unsigned z, unsigned c) {
    const float a = 6.2831853f / CMP_TEX;
    const float v =
        sinf(a * (float)x + (float)(c + slot)) * cosf(a * (float)y + (float)c * 0.5f + (float)z * 0.3f);
    return _mesa_half_to_float(_mesa_float_to_half(0.5f + (c == 3 ? 0.4f : 0.45f) * v));
}
void vk_open(void) {
    I(vkCreateInstance);
    VkApplicationInfo a = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    MUST(vkCreateInstance(
        &(VkInstanceCreateInfo){VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &a}, NULL,
        &inst));
    I(vkEnumeratePhysicalDevices);
    I(vkGetPhysicalDeviceFeatures2);
    I(vkCreateDevice);
    I(vkGetDeviceProcAddr);
    gdpa = vkGetDeviceProcAddr;
    uint32_t n = 1;
    MUST(vkEnumeratePhysicalDevices(inst, &n, &pd));
    VkPhysicalDeviceHostImageCopyFeaturesEXT hc = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_IMAGE_COPY_FEATURES_EXT};
    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT ro = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT, &hc};
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR lr = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR, &ro};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &lr};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    vkGetPhysicalDeviceFeatures2(pd, &f);
    float p = 1;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                  .pQueuePriorities = &p};
    const char *ext[] = {"VK_KHR_dynamic_rendering_local_read",
                         "VK_EXT_rasterization_order_attachment_access", "VK_EXT_host_image_copy"};
    MUST(vkCreateDevice(
        pd, &(VkDeviceCreateInfo){VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f, 0, 1, &qi, 0, NULL, 3, ext, NULL},
        NULL, &dev));
    D(vkGetDeviceQueue);
    D(vkCreateCommandPool);
    vkGetDeviceQueue(dev, 0, 0, &queue);
    MUST(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo){VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO},
                             NULL, &pool));
}
/* Buffers, images and the rest live until the process ends; a run makes a few thousand small ones. */
VkBuffer buffer(const void *data, void **map) {
    D(vkCreateBuffer);
    D(vkGetBufferMemoryRequirements);
    D(vkAllocateMemory);
    D(vkBindBufferMemory);
    D(vkMapMemory);
    VkBuffer b;
    VkMemoryRequirements mr;
    VkDeviceMemory m;
    void *p;
    MUST(vkCreateBuffer(dev,
                        &(VkBufferCreateInfo){VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = CMP_BUF,
                                              .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                                       VK_BUFFER_USAGE_VERTEX_BUFFER_BIT},
                        NULL, &b));
    vkGetBufferMemoryRequirements(dev, b, &mr);
    MUST(vkAllocateMemory(
        dev, &(VkMemoryAllocateInfo){VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, 0}, NULL, &m));
    MUST(vkBindBufferMemory(dev, b, m, 0));
    MUST(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, &p));
    memcpy(p, data, CMP_BUF);
    if (map) *map = p;
    return b;
}
struct img image(unsigned dim, VkFormat f, unsigned size, unsigned levels, VkImageUsageFlags usage,
                 const void *data) {
    D(vkCreateImage);
    D(vkGetImageMemoryRequirements);
    D(vkAllocateMemory);
    D(vkBindImageMemory);
    D(vkCreateImageView);
    D(vkTransitionImageLayoutEXT);
    D(vkCopyMemoryToImageEXT);
    const bool d3 = dim == MF_AIR_TEX_3D;
    const uint32_t layers = dim == MF_AIR_TEX_CUBE ? 6 : dim == MF_AIR_TEX_2D_ARRAY ? 4 : 1;
    const VkImageViewType vt[] = {[MF_AIR_TEX_2D] = VK_IMAGE_VIEW_TYPE_2D,
                                  [MF_AIR_TEX_1D] = VK_IMAGE_VIEW_TYPE_1D,
                                  [MF_AIR_TEX_CUBE] = VK_IMAGE_VIEW_TYPE_CUBE,
                                  [MF_AIR_TEX_2D_ARRAY] = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                  [MF_AIR_TEX_3D] = VK_IMAGE_VIEW_TYPE_3D};
    const VkExtent3D ex = {size, dim == MF_AIR_TEX_1D ? 1 : size, d3 ? size : 1};
    struct img r;
    MUST(vkCreateImage(dev,
                       &(VkImageCreateInfo){VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                            .flags = layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                                            .imageType = d3                     ? VK_IMAGE_TYPE_3D
                                                         : dim == MF_AIR_TEX_1D ? VK_IMAGE_TYPE_1D
                                                                                : VK_IMAGE_TYPE_2D,
                                            .format = f, .extent = ex, .mipLevels = levels,
                                            .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT,
                                            .usage = usage | VK_IMAGE_USAGE_HOST_TRANSFER_BIT_EXT},
                       NULL, &r.i));
    VkMemoryRequirements mr;
    VkDeviceMemory m;
    vkGetImageMemoryRequirements(dev, r.i, &mr);
    MUST(vkAllocateMemory(
        dev, &(VkMemoryAllocateInfo){VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, 0}, NULL, &m));
    MUST(vkBindImageMemory(dev, r.i, m, 0));
    const VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers};
    MUST(
        vkCreateImageView(dev,
                          &(VkImageViewCreateInfo){VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = r.i,
                                                   .viewType = vt[dim], .format = f, .subresourceRange = all},
                          NULL, &r.v));
    MUST(vkTransitionImageLayoutEXT(
        dev, 1,
        &(VkHostImageLayoutTransitionInfoEXT){VK_STRUCTURE_TYPE_HOST_IMAGE_LAYOUT_TRANSITION_INFO_EXT, NULL,
                                              r.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, all}));
    /* more than one level: 16 bytes per texel, one after the other */
    for (unsigned l = 0; l < levels; l++) {
        const VkExtent3D le = {MAX2(ex.width >> l, 1), MAX2(ex.height >> l, 1), MAX2(ex.depth >> l, 1)};
        VkMemoryToImageCopyEXT c = {VK_STRUCTURE_TYPE_MEMORY_TO_IMAGE_COPY_EXT, NULL, data, 0, 0,
                                    {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, layers},  {0},  le};
        MUST(vkCopyMemoryToImageEXT(
            dev, &(VkCopyMemoryToImageInfoEXT){VK_STRUCTURE_TYPE_COPY_MEMORY_TO_IMAGE_INFO_EXT, NULL, 0, r.i,
                                               VK_IMAGE_LAYOUT_GENERAL, 1, &c}));
        data = (const uint8_t *)data + 16ul * le.width * le.height;
    }
    return r;
}
VkImageView texture(unsigned slot, unsigned dim) {
    const unsigned z = dim == MF_AIR_TEX_3D         ? CMP_TEX
                       : dim == MF_AIR_TEX_CUBE     ? 6
                       : dim == MF_AIR_TEX_2D_ARRAY ? 4
                                                    : 1;
    static uint16_t px[CMP_TEX][CMP_TEX][CMP_TEX][4];
    for (unsigned k = 0; k < z; k++)
        for (unsigned y = 0; y < CMP_TEX; y++)
            for (unsigned x = 0; x < CMP_TEX; x++)
                for (unsigned c = 0; c < 4; c++)
                    px[k][y][x][c] = _mesa_float_to_half(cmp_texel(slot, x, y, k, c));
    return image(dim, VK_FORMAT_R16G16B16A16_SFLOAT, CMP_TEX, 1, VK_IMAGE_USAGE_SAMPLED_BIT, px).v;
}
/* bits: AIR's packed constexpr sampler (decoded as mfcs's decode_inline_sampler does), 0: an argument sampler */
VkSampler sampler(uint64_t bits) {
    D(vkCreateSampler);
    static const VkSamplerAddressMode ad[8] = {
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_REPEAT,          VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,   VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    static const VkBorderColor bc[4] = {
        VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK};
    if (!bits) bits = 1 | 1 << 3 | 1 << 6 | 1 << 9 | 1 << 11;
    VkSamplerCreateInfo i = {
        VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = bits >> 9 & 1,
        .minFilter = bits >> 11 & 1,           .addressModeU = ad[bits & 7],
        .addressModeV = ad[bits >> 3 & 7],     .addressModeW = ad[bits >> 6 & 7],
        .borderColor = bc[bits >> 56 & 3],     .unnormalizedCoordinates = bits >> 15 & 1};
    VkSampler s;
    MUST(vkCreateSampler(dev, &i, NULL, &s));
    return s;
}
