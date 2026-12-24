/* mc_bench: the device, the window's swapchain, and what stays from frame to frame. */
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include "mc_gpu.h"
#include "fill_vert.spv.inc"
#include "mc_post_frag.spv.inc"
#include "mc_scene_frag.spv.inc"
#include "mc_scene_vert.spv.inc"

#define F(n) PFN_vk##n n;
INSTANCE_FUNCTIONS(F)
FUNCTIONS(F)
#undef F

VkDevice device;
VkQueue queue;
float tick_ns;
mc_world world;
buf vertex_buffers[64], indices, origins, readback;
img atlas, color, depth, offscreen;
VkPipelineLayout scene_layout, post_layout;
VkPipeline solid, cutout, translucent, post;
VkDescriptorSet post_set;
VkSwapchainKHR swapchain;
img swap[IMAGES];
VkSemaphore rendered[IMAGES];
PFN_vkAcquireNextImageKHR acquire_image;
PFN_vkQueuePresentKHR queue_present;
struct frame frames[FLIGHT];

static VkPhysicalDevice physical;
static VkPhysicalDeviceMemoryProperties memories;
static VkCommandPool pool;
static VkSampler atlas_sampler, scene_sampler;
static VkDescriptorSetLayout scene_set_layout, post_set_layout;

static uint32_t memory_of(uint32_t bits, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags better) {
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < memories.memoryTypeCount; i++) {
            const VkMemoryPropertyFlags want = pass ? wanted : wanted | better;
            if (bits >> i & 1 && (memories.memoryTypes[i].propertyFlags & want) == want) return i;
        }
    FAIL("no memory type with 0x%x", wanted);
}
static VkDeviceMemory allocate(VkMemoryRequirements r, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags better) {
    const VkMemoryAllocateInfo info = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, r.size,
                                       memory_of(r.memoryTypeBits, wanted, better)};
    VkDeviceMemory memory;
    CHECK(AllocateMemory(device, &info, NULL, &memory));
    return memory;
}
enum { DEVICE, HOST, BACK };
static buf make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, int where) {
    const VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size ? size : 16, .usage = usage};
    buf b = {.size = size};
    CHECK(CreateBuffer(device, &info, NULL, &b.buffer));
    VkMemoryRequirements r;
    GetBufferMemoryRequirements(device, b.buffer, &r);
    const VkDeviceMemory memory =
        where == DEVICE ? allocate(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)
                        : allocate(r, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                   where == BACK ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : 0);
    CHECK(BindBufferMemory(device, b.buffer, memory, 0));
    if (where != DEVICE) CHECK(MapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    return b;
}
static VkImageView view_of(VkImage image, VkFormat format, VkImageAspectFlags aspect, uint32_t levels) {
    const VkImageViewCreateInfo info = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = image, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format, .subresourceRange = {aspect, 0, levels, 0, 1}};
    VkImageView view;
    CHECK(CreateImageView(device, &info, NULL, &view));
    return view;
}
static img make_image(VkFormat format, uint32_t width, uint32_t height, uint32_t levels, VkImageUsageFlags usage,
                      VkImageAspectFlags aspect) {
    const VkImageCreateInfo info = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format,
        .extent = {width, height, 1}, .mipLevels = levels, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = usage};
    img i;
    CHECK(CreateImage(device, &info, NULL, &i.image));
    VkMemoryRequirements r;
    GetImageMemoryRequirements(device, i.image, &r);
    CHECK(BindImageMemory(device, i.image, allocate(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0), 0));
    i.view = view_of(i.image, format, aspect, levels);
    return i;
}

void memory_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 from, VkAccessFlags2 written,
                           VkPipelineStageFlags2 to, VkAccessFlags2 read) {
    const VkMemoryBarrier2 b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, from, written, to, read};
    const VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &b};
    CmdPipelineBarrier2(cb, &d);
}
void image_barrier(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
                          VkImageLayout to, VkPipelineStageFlags2 src, VkAccessFlags2 written,
                          VkPipelineStageFlags2 dst, VkAccessFlags2 read) {
    const VkImageMemoryBarrier2 b = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, NULL, src, written, dst, read, from, to,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, 1}};
    const VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                                .pImageMemoryBarriers = &b};
    CmdPipelineBarrier2(cb, &d);
}

static void submit_and_wait(VkCommandBuffer cb) {
    static VkFence fence;
    if (!fence) {
        const VkFenceCreateInfo info = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        CHECK(CreateFence(device, &info, NULL, &fence));
    }
    const VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    CHECK(QueueSubmit(queue, 1, &s, fence));
    CHECK(WaitForFences(device, 1, &fence, VK_TRUE, 10000000000ull));
    CHECK(ResetFences(device, 1, &fence));
}

/* ---- device, window, resources ---- */

void open_device(const char *path, void *layer) {
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    void *driver = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!driver) FAIL("%s", dlerror());
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(driver, "vk_icdGetInstanceProcAddr");
    if (!gipa) gipa = (PFN_vkGetInstanceProcAddr)dlsym(driver, "vkGetInstanceProcAddr");
    if (!gipa) FAIL("no Vulkan in %s", path);
    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    const VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    const char *const extensions[] = {"VK_KHR_surface", "VK_EXT_metal_surface"};
    const VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                     .enabledExtensionCount = layer ? 2 : 0, .ppEnabledExtensionNames = extensions};
    VkInstance instance;
    CHECK(create_instance(&ii, NULL, &instance));
#define F(n)                                                        \
    n = (PFN_vk##n)gipa(instance, "vk" #n);                         \
    if (!n) FAIL("no vk" #n);
    INSTANCE_FUNCTIONS(F)
#undef F
    uint32_t n = 1;
    const VkResult found = EnumeratePhysicalDevices(instance, &n, &physical);
    if ((found != VK_SUCCESS && found != VK_INCOMPLETE) || !n) FAIL("no GPU");
    VkPhysicalDeviceProperties properties;
    GetPhysicalDeviceProperties(physical, &properties);
    GetPhysicalDeviceMemoryProperties(physical, &memories);
    tick_ns = properties.limits.timestampPeriod;
    printf("%s\n", properties.deviceName);
#ifdef __APPLE__
    if (layer) {
        PFN_vkCreateMetalSurfaceEXT create = (PFN_vkCreateMetalSurfaceEXT)gipa(instance, "vkCreateMetalSurfaceEXT");
        const VkMetalSurfaceCreateInfoEXT info = {VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT,
                                                  .pLayer = layer};
        if (!create) FAIL("the driver has no Metal surfaces");
        CHECK(create(instance, &info, NULL, &surface));
    }
#else
    (void)surface;
#endif
    const float priority = 1;
    const VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                       .pQueuePriorities = &priority};
    const VkPhysicalDeviceFeatures features = {.multiDrawIndirect = 1, .drawIndirectFirstInstance = 1};
    VkPhysicalDeviceVulkan13Features v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .synchronization2 = 1, .dynamicRendering = 1};
    const char *const swapchain_extension = "VK_KHR_swapchain";
    const VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v13, .queueCreateInfoCount = 1,
                                   .pQueueCreateInfos = &q, .enabledExtensionCount = layer ? 1 : 0,
                                   .ppEnabledExtensionNames = &swapchain_extension, .pEnabledFeatures = &features};
    CHECK(CreateDevice(physical, &di, NULL, &device));
#define F(f)                                                    \
    f = (PFN_vk##f)GetDeviceProcAddr(device, "vk" #f);          \
    if (!f) FAIL("no vk" #f);
    FUNCTIONS(F)
#undef F
    if (layer) {
        acquire_image = (PFN_vkAcquireNextImageKHR)GetDeviceProcAddr(device, "vkAcquireNextImageKHR");
        queue_present = (PFN_vkQueuePresentKHR)GetDeviceProcAddr(device, "vkQueuePresentKHR");
        PFN_vkCreateSwapchainKHR create =
            (PFN_vkCreateSwapchainKHR)GetDeviceProcAddr(device, "vkCreateSwapchainKHR");
        PFN_vkGetSwapchainImagesKHR images =
            (PFN_vkGetSwapchainImagesKHR)GetDeviceProcAddr(device, "vkGetSwapchainImagesKHR");
        const VkSwapchainCreateInfoKHR info = {
            VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface, .minImageCount = 3,
            .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
            .imageExtent = {(uint32_t)opt.width, (uint32_t)opt.height}, .imageArrayLayers = 1,
            .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
            .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
            .presentMode = opt.interval ? VK_PRESENT_MODE_FIFO_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR, .clipped = 1};
        CHECK(create(device, &info, NULL, &swapchain));
        uint32_t count = IMAGES;
        VkImage handles[IMAGES];
        CHECK(images(device, swapchain, &count, handles));
        const VkSemaphoreCreateInfo semaphore = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        for (uint32_t i = 0; i < count; i++) {
            swap[i] = (img){handles[i],
                            view_of(handles[i], VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT, 1)};
            CHECK(CreateSemaphore(device, &semaphore, NULL, &rendered[i]));
        }
    }
    GetDeviceQueue(device, 0, 0, &queue);
    const VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    CHECK(CreateCommandPool(device, &pi, NULL, &pool));
}

static VkCommandBuffer command_buffer(void) {
    const VkCommandBufferAllocateInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                              VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    CHECK(AllocateCommandBuffers(device, &info, &cb));
    return cb;
}

/* the world's buffers and the atlas, through a staging buffer */
void upload_static(void) {
    const VkBufferUsageFlags into = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    const VkCommandBuffer cb = command_buffer();
    const VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    const buf staging = make_buffer(MC_CHUNK_VERTICES * sizeof(mc_vertex), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HOST);
    if (world.buffers > 64) FAIL("world too large");
    for (uint32_t i = 0; i < world.buffers; i++) {
        const VkBufferCopy copy = {0, 0, world.used[i] * sizeof(mc_vertex)};
        vertex_buffers[i] = make_buffer(copy.size, into | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, DEVICE);
        memcpy(staging.mapped, world.vertices[i], copy.size);
        CHECK(BeginCommandBuffer(cb, &begin));
        CmdCopyBuffer(cb, staging.buffer, vertex_buffers[i].buffer, 1, &copy);
        CHECK(EndCommandBuffer(cb));
        submit_and_wait(cb);
    }

    uint32_t quads = world.largest;
    if (quads < (uint32_t)opt.particles) quads = (uint32_t)opt.particles;
    indices = make_buffer((VkDeviceSize)quads * 6 * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, HOST);
    for (uint32_t q = 0; q < quads; q++) {
        static const uint32_t corner[6] = {0, 1, 2, 2, 3, 0};
        for (int i = 0; i < 6; i++) ((uint32_t *)indices.mapped)[q * 6 + i] = q * 4 + corner[i];
    }
    origins = make_buffer((world.count + 1) * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, HOST);
    memset(origins.mapped, 0, (world.count + 1) * 16);
    for (uint32_t i = 0; i < world.count; i++)
        memcpy((float *)origins.mapped + i * 4, world.sections[i].origin, 12);

    uint32_t *level[MC_MIPS];
    mc_atlas(level);
    atlas = make_image(VK_FORMAT_R8G8B8A8_UNORM, MC_ATLAS, MC_ATLAS, MC_MIPS,
                       VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    VkBufferImageCopy copies[MC_MIPS];
    VkDeviceSize at = 0;
    for (uint32_t m = 0; m < MC_MIPS; m++) {
        const uint32_t width = MC_ATLAS >> m;
        memcpy((char *)staging.mapped + at, level[m], (size_t)width * width * 4);
        copies[m] = (VkBufferImageCopy){.bufferOffset = at, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1},
                                        .imageExtent = {width, width, 1}};
        at += (VkDeviceSize)width * width * 4;
        free(level[m]);
    }
    CHECK(BeginCommandBuffer(cb, &begin));
    image_barrier(cb, atlas.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT);
    CmdCopyBufferToImage(cb, staging.buffer, atlas.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, MC_MIPS, copies);
    image_barrier(cb, atlas.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_READ_BIT);
    CHECK(EndCommandBuffer(cb));
    submit_and_wait(cb);
}

static VkShaderModule module(const uint32_t *code, size_t size) {
    const VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size,
                                           .pCode = code};
    VkShaderModule m;
    CHECK(CreateShaderModule(device, &info, NULL, &m));
    return m;
}

static VkPipeline pipeline(int layer) { /* layer < 0: the last pass */
    static const VkBool32 yes = VK_TRUE, no = VK_FALSE;
    const VkSpecializationMapEntry entry = {0, 0, 4};
    const VkSpecializationInfo special = {1, &entry, 4, layer == MC_CUTOUT ? &yes : &no};
    const VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT,
         layer < 0 ? module(fill_vert_spv, sizeof fill_vert_spv)
                   : module(mc_scene_vert_spv, sizeof mc_scene_vert_spv), "main", NULL},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
         layer < 0 ? module(mc_post_frag_spv, sizeof mc_post_frag_spv)
                   : module(mc_scene_frag_spv, sizeof mc_scene_frag_spv), "main", layer < 0 ? NULL : &special}};
    const VkVertexInputBindingDescription binding = {0, sizeof(mc_vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attributes[5] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(mc_vertex, position)},
        {1, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(mc_vertex, color)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(mc_vertex, uv)},
        {3, 0, VK_FORMAT_R16G16_UNORM, offsetof(mc_vertex, light)},
        {4, 0, VK_FORMAT_R8G8B8A8_SNORM, offsetof(mc_vertex, normal)}};
    const VkPipelineVertexInputStateCreateInfo vertices = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, .vertexBindingDescriptionCount = layer < 0 ? 0 : 1,
        .pVertexBindingDescriptions = &binding, .vertexAttributeDescriptionCount = layer < 0 ? 0 : 5,
        .pVertexAttributeDescriptions = attributes};
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                        .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo raster = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1,
        .cullMode = layer == MC_SOLID ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE};
    const VkPipelineMultisampleStateCreateInfo samples = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                          .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineDepthStencilStateCreateInfo depths = {
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = layer >= 0,
        .depthWriteEnable = layer >= 0 && layer != MC_TRANSLUCENT, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL};
    const VkPipelineColorBlendAttachmentState over = {
        layer == MC_TRANSLUCENT, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 0xf};
    const VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                       .attachmentCount = 1, .pAttachments = &over};
    const VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipelineDynamicStateCreateInfo dynamics = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                       .dynamicStateCount = 2, .pDynamicStates = dynamic};
    const VkFormat format = VK_FORMAT_B8G8R8A8_UNORM;
    const VkPipelineRenderingCreateInfo rendering = {
        VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &format,
        .depthAttachmentFormat = layer < 0 ? VK_FORMAT_UNDEFINED : VK_FORMAT_D32_SFLOAT};
    const VkGraphicsPipelineCreateInfo info = {
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering, .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vertices, .pInputAssemblyState = &assembly, .pViewportState = &viewport,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pDepthStencilState = &depths,
        .pColorBlendState = &blend, .pDynamicState = &dynamics,
        .layout = layer < 0 ? post_layout : scene_layout};
    VkPipeline made;
    CHECK(CreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, NULL, &made));
    return made;
}

void make_resources(void) {
    const uint32_t w = (uint32_t)opt.width, h = (uint32_t)opt.height;
    color = make_image(VK_FORMAT_B8G8R8A8_UNORM, w, h, 1,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    depth = make_image(VK_FORMAT_D32_SFLOAT, w, h, 1, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                       VK_IMAGE_ASPECT_DEPTH_BIT);
    if (!swapchain)
        offscreen = make_image(VK_FORMAT_B8G8R8A8_UNORM, w, h, 1,
                               VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                               VK_IMAGE_ASPECT_COLOR_BIT);
    readback = make_buffer((VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, BACK);

    VkSamplerCreateInfo sampler = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST,
                                   .minFilter = VK_FILTER_NEAREST, .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
                                   .maxLod = MC_MIPS - 1};
    CHECK(CreateSampler(device, &sampler, NULL, &atlas_sampler));
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    CHECK(CreateSampler(device, &sampler, NULL, &scene_sampler));

    const VkDescriptorSetLayoutBinding scene[3] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT}};
    const VkDescriptorSetLayoutBinding last = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                               VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo set = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3,
                                           .pBindings = scene};
    CHECK(CreateDescriptorSetLayout(device, &set, NULL, &scene_set_layout));
    set.bindingCount = 1, set.pBindings = &last;
    CHECK(CreateDescriptorSetLayout(device, &set, NULL, &post_set_layout));
    const VkPushConstantRange push = {VK_SHADER_STAGE_VERTEX_BIT, 0, 4};
    VkPipelineLayoutCreateInfo layout = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &scene_set_layout, .pushConstantRangeCount = 1,
                                         .pPushConstantRanges = &push};
    CHECK(CreatePipelineLayout(device, &layout, NULL, &scene_layout));
    layout.pSetLayouts = &post_set_layout, layout.pushConstantRangeCount = 0;
    CHECK(CreatePipelineLayout(device, &layout, NULL, &post_layout));
    solid = pipeline(MC_SOLID), cutout = pipeline(MC_CUTOUT), translucent = pipeline(MC_TRANSLUCENT);
    post = pipeline(-1);

    const VkDescriptorPoolSize sizes[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, FLIGHT},
                                           {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, FLIGHT},
                                           {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, FLIGHT + 1}};
    const VkDescriptorPoolCreateInfo dp = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = FLIGHT + 1,
                                           .poolSizeCount = 3, .pPoolSizes = sizes};
    VkDescriptorPool descriptors;
    CHECK(CreateDescriptorPool(device, &dp, NULL, &descriptors));
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, descriptors, 1,
                                      &post_set_layout};
    CHECK(AllocateDescriptorSets(device, &da, &post_set));
    const VkDescriptorImageInfo scene_image = {scene_sampler, color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, post_set, 0, 0, 1,
                                  VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &scene_image};
    UpdateDescriptorSets(device, 1, &write, 0, NULL);

    da.pSetLayouts = &scene_set_layout;
    for (int i = 0; i < FLIGHT; i++) {
        struct frame *f = &frames[i];
        f->commands = command_buffer();
        const VkFenceCreateInfo fence = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        CHECK(CreateFence(device, &fence, NULL, &f->fence));
        const VkSemaphoreCreateInfo semaphore = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        CHECK(CreateSemaphore(device, &semaphore, NULL, &f->acquired));
        const VkQueryPoolCreateInfo queries = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                               .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = QUERIES};
        CHECK(CreateQueryPool(device, &queries, NULL, &f->queries));
        f->uniform = make_buffer(sizeof(frame_uniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, HOST);
        f->staging = make_buffer((VkDeviceSize)opt.rebuilds * world.largest * 4 * sizeof(mc_vertex),
                                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT, HOST);
        /* the particles, after them the probes */
        f->particles = make_buffer((VkDeviceSize)(opt.particles + 8) * 4 * sizeof(mc_vertex),
                                   VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, HOST);
        f->indirect = make_buffer((VkDeviceSize)(world.count + 1) * sizeof(VkDrawIndexedIndirectCommand),
                                  VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, HOST);
        CHECK(AllocateDescriptorSets(device, &da, &f->set));
        const VkDescriptorBufferInfo uniform = {f->uniform.buffer, 0, VK_WHOLE_SIZE},
                                     storage = {origins.buffer, 0, VK_WHOLE_SIZE};
        const VkDescriptorImageInfo tiles = {atlas_sampler, atlas.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        const VkWriteDescriptorSet writes[3] = {
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, f->set, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, NULL,
             &uniform},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, f->set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL,
             &storage},
            {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, f->set, 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
             &tiles}};
        UpdateDescriptorSets(device, 3, writes, 0, NULL);
    }
}

