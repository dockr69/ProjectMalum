/* What the GPU and the memory deliver: gpu_bench DRIVER. DRIVER is a Vulkan ICD (the board's
 * libvulkan_freedreno.dylib) or the Vulkan loader, so that the same program measures the same GPU under Linux.
 * A job is timed from its submission to its fence and sized to 0.05 to 0.1 s; the best of three counts. */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>
#include "alu_comp.spv.inc"
#include "fill_frag.spv.inc"
#include "fill_vert.spv.inc"

#define FUNCTIONS(F)                                                                                        \
    F(AllocateCommandBuffers) F(AllocateDescriptorSets) F(AllocateMemory) F(BeginCommandBuffer)             \
    F(BindBufferMemory) F(BindImageMemory) F(CmdBeginRendering) F(CmdBindDescriptorSets) F(CmdBindPipeline) \
    F(CmdCopyBuffer) F(CmdCopyBufferToImage) F(CmdCopyImageToBuffer) F(CmdDispatch) F(CmdDraw)              \
    F(CmdEndRendering) F(CmdFillBuffer) F(CmdPipelineBarrier2) F(CreateBuffer) F(CreateCommandPool)         \
    F(CreateComputePipelines) F(CreateDescriptorPool) F(CreateDescriptorSetLayout) F(CreateFence)           \
    F(CreateGraphicsPipelines) F(CreateImage) F(CreateImageView) F(CreatePipelineLayout)                    \
    F(CreateShaderModule) F(EndCommandBuffer) F(GetBufferMemoryRequirements) F(GetDeviceQueue)              \
    F(GetImageMemoryRequirements) F(QueueSubmit) F(ResetCommandPool) F(ResetFences)                         \
    F(UpdateDescriptorSets) F(WaitForFences)
#define F(n) static PFN_vk##n n;
FUNCTIONS(F)
#undef F

enum { BYTES = 64 << 20, WIDTH = 1920, HEIGHT = 1080, GROUPS = 1024, ITERATIONS = 1024 };
static VkDevice dev;
static VkQueue queue;
static VkCommandPool pool;
static VkCommandBuffer commands;
static VkFence fence;
static uint32_t memory_type;
static VkBuffer a, b;
static VkImage picture;
static VkImageView view;
static VkPipeline alu, filling;
static VkPipelineLayout alu_layout;
static VkExtent2D extent = {WIDTH, HEIGHT}; /* of the picture */
static VkDescriptorSet alu_set;

#define CHECK(call)                                                                                          \
    do {                                                                                                     \
        const VkResult r_ = (call);                                                                          \
        if (r_ != VK_SUCCESS) fprintf(stderr, "%s: VkResult %d\n", #call, r_), exit(1);                      \
    } while (0)

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static VkDeviceMemory allocate(VkMemoryRequirements r) {
    if (!(r.memoryTypeBits >> memory_type & 1)) fprintf(stderr, "no memory type for this\n"), exit(1);
    const VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, r.size, memory_type};
    VkDeviceMemory m;
    CHECK(AllocateMemory(dev, &ai, NULL, &m));
    return m;
}
static VkBuffer buffer(void) {
    const VkBufferCreateInfo ci = {
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = BYTES,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer out;
    CHECK(CreateBuffer(dev, &ci, NULL, &out));
    VkMemoryRequirements r;
    GetBufferMemoryRequirements(dev, out, &r);
    CHECK(BindBufferMemory(dev, out, allocate(r), 0));
    return out;
}
static void make_picture(VkFormat format, VkImageTiling tiling) {
    const VkImageCreateInfo ci = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = format, .tiling = tiling,
        .extent = {extent.width, extent.height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    CHECK(CreateImage(dev, &ci, NULL, &picture));
    VkMemoryRequirements r;
    GetImageMemoryRequirements(dev, picture, &r);
    CHECK(BindImageMemory(dev, picture, allocate(r), 0));
    const VkImageViewCreateInfo vi = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = picture, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    CHECK(CreateImageView(dev, &vi, NULL, &view));
}
/* all that came before is done and visible; 'fresh': an image to take into use */
static void barrier(VkCommandBuffer cb, VkImage fresh) {
    const VkMemoryBarrier2 all = {
        VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    const VkImageMemoryBarrier2 layout = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = fresh,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    const VkDependencyInfo d = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
                                .pMemoryBarriers = &all, .imageMemoryBarrierCount = fresh ? 1 : 0,
                                .pImageMemoryBarriers = &layout};
    CmdPipelineBarrier2(cb, &d);
}

typedef void (*record)(VkCommandBuffer, unsigned times);
/* seconds from submission to fence for a command buffer that does the work 'times' times */
static double run(record work, unsigned times) {
    const VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(ResetCommandPool(dev, pool, 0));
    CHECK(BeginCommandBuffer(commands, &begin));
    if (work) work(commands, times);
    CHECK(EndCommandBuffer(commands));
    CHECK(ResetFences(dev, 1, &fence));
    const VkSubmitInfo s = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &commands};
    const double start = now();
    CHECK(QueueSubmit(queue, 1, &s, fence));
    CHECK(WaitForFences(dev, 1, &fence, VK_TRUE, 10000000000ull));
    return now() - start;
}
/* seconds one repetition takes, with at most 'most' repetitions a job */
static double each(const char *what, record work, unsigned most) {
    printf("%-34s", what);
    fflush(stdout); /* a hang shows where */
    unsigned times = 1;
    for (double t = run(work, times); t < 0.05 && times < most; t = run(work, times)) {
        times *= t < 0.005 ? 8 : 2;
        if (times > most) times = most;
    }
    double best = run(work, times);
    for (unsigned i = 0; i < 2; i++) {
        const double t = run(work, times);
        if (t < best) best = t;
    }
    return best / times;
}

static void fill(VkCommandBuffer cb, unsigned times) {
    for (unsigned i = 0; i < times; i++) CmdFillBuffer(cb, a, 0, BYTES, i), barrier(cb, 0);
}
static void copy(VkCommandBuffer cb, unsigned times) {
    const VkBufferCopy all = {0, 0, BYTES};
    for (unsigned i = 0; i < times; i++) CmdCopyBuffer(cb, a, b, 1, &all), barrier(cb, 0);
}
static const VkBufferImageCopy whole = {
    .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {WIDTH, HEIGHT, 1}};
static void to_image(VkCommandBuffer cb, unsigned times) {
    barrier(cb, picture);
    for (unsigned i = 0; i < times; i++)
        CmdCopyBufferToImage(cb, a, picture, VK_IMAGE_LAYOUT_GENERAL, 1, &whole), barrier(cb, 0);
}
static void to_memory(VkCommandBuffer cb, unsigned times) {
    for (unsigned i = 0; i < times; i++)
        CmdCopyImageToBuffer(cb, picture, VK_IMAGE_LAYOUT_GENERAL, b, 1, &whole), barrier(cb, 0);
}
static void compute(VkCommandBuffer cb, unsigned times) {
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, alu);
    CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, alu_layout, 0, 1, &alu_set, 0, NULL);
    for (unsigned i = 0; i < times; i++) CmdDispatch(cb, GROUPS, 1, 1), barrier(cb, 0);
}
/* 'times' blended triangles over the whole picture, one over the other */
static void blend(VkCommandBuffer cb, unsigned times) {
    const VkRenderingAttachmentInfo c = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    const VkRenderingInfo r = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, extent},
                               .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &c};
    barrier(cb, picture);
    CmdBeginRendering(cb, &r);
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, filling);
    for (unsigned i = 0; i < times; i++) CmdDraw(cb, 3, 1, 0, 0);
    CmdEndRendering(cb);
}

static VkShaderModule module(const uint32_t *code, size_t size) {
    const VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = size,
                                         .pCode = code};
    VkShaderModule m;
    CHECK(CreateShaderModule(dev, &ci, NULL, &m));
    return m;
}
static void make_compute(void) {
    const VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                                  VK_SHADER_STAGE_COMPUTE_BIT};
    const VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                .bindingCount = 1, .pBindings = &binding};
    VkDescriptorSetLayout l;
    CHECK(CreateDescriptorSetLayout(dev, &li, NULL, &l));
    const VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                           .pSetLayouts = &l};
    CHECK(CreatePipelineLayout(dev, &pl, NULL, &alu_layout));
    const VkComputePipelineCreateInfo ci = {
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                  module(alu_comp_spv, sizeof alu_comp_spv), "main"},
        .layout = alu_layout};
    CHECK(CreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &alu));
    const VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    const VkDescriptorPoolCreateInfo di = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                           .poolSizeCount = 1, .pPoolSizes = &size};
    VkDescriptorPool p;
    CHECK(CreateDescriptorPool(dev, &di, NULL, &p));
    const VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, p, 1, &l};
    CHECK(AllocateDescriptorSets(dev, &ai, &alu_set));
    const VkDescriptorBufferInfo out = {b, 0, GROUPS * 64 * 16};
    const VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, alu_set, 0, 0, 1,
                                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &out, NULL};
    UpdateDescriptorSets(dev, 1, &w, 0, NULL);
}
static void make_filling(VkFormat format, VkBool32 blends) {
    const VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout;
    CHECK(CreatePipelineLayout(dev, &pl, NULL, &layout));
    const VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT,
         module(fill_vert_spv, sizeof fill_vert_spv), "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
         module(fill_frag_spv, sizeof fill_frag_spv), "main"}};
    const VkViewport v = {0, 0, (float)extent.width, (float)extent.height, 0, 1};
    const VkRect2D scissor = {{0, 0}, extent};
    const VkPipelineColorBlendAttachmentState over = {
        blends, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD,
        VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_ZERO, VK_BLEND_OP_ADD, 0xf};
    const VkPipelineRenderingCreateInfo rc = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                              .colorAttachmentCount = 1, .pColorAttachmentFormats = &format};
    const VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    const VkPipelineInputAssemblyStateCreateInfo ia = {
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0,
                                                  1, &v, 1, &scissor};
    const VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                       .lineWidth = 1};
    const VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                     .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    const VkPipelineColorBlendStateCreateInfo bs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                    .attachmentCount = 1, .pAttachments = &over};
    const VkGraphicsPipelineCreateInfo gi = {
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rc, .stageCount = 2, .pStages = stages,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
        .pMultisampleState = &ms, .pColorBlendState = &bs, .layout = layout};
    CHECK(CreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &filling));
}

/* what the CPU pays for copying a picture and for cleaning one out of its caches */
static void cpu(void) {
    const size_t size = WIDTH * HEIGHT * 4;
    char *from = malloc(size), *to = malloc(size);
    if (!from || !to) return;
    memset(from, 1, size), memset(to, 2, size);
    double best = 1;
    for (unsigned i = 0; i < 20; i++) {
        from[i] = (char)i;
        const double start = now();
        memcpy(to, from, size);
        const double t = now() - start;
        if (t < best) best = t;
    }
    printf("%-34s%8.2f ms (check %d)\n", "CPU, copy of 1920x1080", best * 1e3, to[7]);
#ifdef __aarch64__
    best = 1;
    for (unsigned i = 0; i < 20; i++) {
        memset(from, (int)i, size);
        const double start = now();
        for (uintptr_t p = (uintptr_t)from; p < (uintptr_t)from + size; p += 64)
            __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
        __asm__ volatile("dsb sy" ::: "memory");
        const double t = now() - start;
        if (t < best) best = t;
    }
    printf("%-34s%8.2f ms\n", "CPU, flush of 1920x1080", best * 1e3);
#endif
    free(from), free(to);
}

static void open_gpu(const char *path) {
    void *driver = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!driver) fprintf(stderr, "%s\n", dlerror()), exit(1);
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(driver, "vk_icdGetInstanceProcAddr");
    if (!gipa) gipa = (PFN_vkGetInstanceProcAddr)dlsym(driver, "vkGetInstanceProcAddr");
    if (!gipa) fprintf(stderr, "no Vulkan in %s\n", path), exit(1);
    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    const VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    const VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst;
    CHECK(create_instance(&ii, NULL, &inst));
#define I(n) const PFN_vk##n n = (PFN_vk##n)gipa(inst, "vk" #n)
    I(EnumeratePhysicalDevices);
    I(GetPhysicalDeviceProperties);
    I(GetPhysicalDeviceMemoryProperties);
    I(CreateDevice);
    I(GetDeviceProcAddr);
    VkPhysicalDevice pd;
    uint32_t n = 1;
    const VkResult found = EnumeratePhysicalDevices(inst, &n, &pd);
    if ((found != VK_SUCCESS && found != VK_INCOMPLETE) || !n) fprintf(stderr, "no GPU\n"), exit(1);
    VkPhysicalDeviceProperties props;
    GetPhysicalDeviceProperties(pd, &props);
    printf("%s\n", props.deviceName);
    VkPhysicalDeviceMemoryProperties m;
    GetPhysicalDeviceMemoryProperties(pd, &m);
    while (memory_type < m.memoryTypeCount &&
           !(m.memoryTypes[memory_type].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
        memory_type++;
    const float priority = 1;
    const VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                       .pQueuePriorities = &priority};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .synchronization2 = 1, .dynamicRendering = 1};
    const VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, .queueCreateInfoCount = 1,
                                   .pQueueCreateInfos = &q};
    CHECK(CreateDevice(pd, &di, NULL, &dev));
#define F(f) f = (PFN_vk##f)GetDeviceProcAddr(dev, "vk" #f);
    FUNCTIONS(F)
#undef F
    GetDeviceQueue(dev, 0, 0, &queue);
    const VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    CHECK(CreateCommandPool(dev, &pi, NULL, &pool));
    const VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                            VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    CHECK(AllocateCommandBuffers(dev, &ai, &commands));
    const VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(CreateFence(dev, &fi, NULL, &fence));
}

/* What a desktop's screen costs: 3840x2160, once over all of it a job as well as many times. Turnip renders straight to
 * memory, as WindowServer's passes do, with TU_DEBUG=sysmem. */
static void desktop(void) {
    static const struct { VkFormat format; const char *name; } f[] = {
        {VK_FORMAT_R16G16B16A16_SFLOAT, "half float"}, {VK_FORMAT_B8G8R8A8_UNORM, "8 bit"},
        {VK_FORMAT_A2B10G10R10_UNORM_PACK32, "10 bit"}};
    extent = (VkExtent2D){3840, 2160};
    for (unsigned i = 0; i < 3; i++)
        for (unsigned linear = 0; linear < 2; linear++) {
            make_picture(f[i].format, linear ? VK_IMAGE_TILING_LINEAR : VK_IMAGE_TILING_OPTIMAL);
            for (unsigned blends = 0; blends < 2; blends++) {
                char what[64];
                make_filling(f[i].format, blends);
                snprintf(what, sizeof what, "4K, %s, %s, %s", f[i].name, linear ? "linear" : "tiled",
                         blends ? "blended" : "opaque");
                const double t = each(what, blend, 32);
                printf("%8.2f ms\n", t * 1e3);
            }
        }
}

int main(int argc, char **argv) {
    if (argc != 2) return fprintf(stderr, "gpu_bench VULKAN_DRIVER_OR_LOADER\n"), 2;
    open_gpu(argv[1]);
    a = buffer(), b = buffer();
    make_picture(VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_TILING_OPTIMAL);
    make_compute();
    make_filling(VK_FORMAT_B8G8R8A8_UNORM, VK_TRUE);

    double t = each("submit and wait, empty", NULL, 1);
    printf("%8.0f us\n", t * 1e6);
    t = each("compute, multiply-add", compute, 4096);
    printf("%8.0f GFLOP/s\n", 8.0 * ITERATIONS * GROUPS * 64 / t / 1e9);
    t = each("fill memory", fill, 512);
    printf("%8.2f GB/s\n", BYTES / t / 1e9);
    t = each("copy memory, read and written", copy, 512);
    printf("%8.2f GB/s\n", 2.0 * BYTES / t / 1e9);
    t = each("1920x1080, memory to image", to_image, 1024);
    printf("%8.2f ms\n", t * 1e3);
    t = each("1920x1080, image to memory", to_memory, 1024);
    printf("%8.2f ms\n", t * 1e3);
    t = each("blended fill", blend, 1024);
    printf("%8.0f Mpixel/s\n", (double)WIDTH * HEIGHT / t / 1e6);
    desktop();
    cpu();
    return 0;
}
