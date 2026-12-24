/* mc_bench, shared by mc_bench.c (the frame and the figures) and mc_gpu.c (the device and what stays). */
#ifndef MC_GPU_H
#define MC_GPU_H
#define VK_USE_PLATFORM_METAL_EXT
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef __APPLE__
#undef VK_USE_PLATFORM_METAL_EXT
#endif
#include <vulkan/vulkan.h>
#include "mc_window.h"
#include "mc_world.h"


#define INSTANCE_FUNCTIONS(F)                                                                                 \
    F(EnumeratePhysicalDevices) F(GetPhysicalDeviceProperties) F(GetPhysicalDeviceMemoryProperties)          \
    F(CreateDevice) F(GetDeviceProcAddr) F(GetPhysicalDeviceQueueFamilyProperties)
#define FUNCTIONS(F)                                                                                          \
    F(AllocateCommandBuffers) F(AllocateDescriptorSets) F(AllocateMemory) F(BeginCommandBuffer)              \
    F(BindBufferMemory) F(BindImageMemory) F(CmdBeginRendering) F(CmdBindDescriptorSets)                     \
    F(CmdBindIndexBuffer) F(CmdBindPipeline) F(CmdBindVertexBuffers) F(CmdCopyBuffer)                        \
    F(CmdCopyBufferToImage) F(CmdCopyImageToBuffer) F(CmdDraw) F(CmdDrawIndexed) F(CmdDrawIndexedIndirect)  \
    F(CmdEndRendering) F(CmdPipelineBarrier2) F(CmdPushConstants) F(CmdResetQueryPool) F(CmdSetScissor)      \
    F(CmdSetViewport) F(CmdWriteTimestamp2) F(CreateBuffer) F(CreateCommandPool) F(CreateDescriptorPool)     \
    F(CreateDescriptorSetLayout) F(CreateFence) F(CreateGraphicsPipelines) F(CreateImage)                    \
    F(CreateImageView) F(CreatePipelineLayout) F(CreateQueryPool) F(CreateSampler) F(CreateSemaphore)        \
    F(CreateShaderModule) F(DeviceWaitIdle) F(EndCommandBuffer) F(GetBufferMemoryRequirements)               \
    F(GetDeviceQueue) F(GetImageMemoryRequirements) F(GetQueryPoolResults) F(MapMemory) F(QueueSubmit)       \
    F(ResetCommandBuffer) F(ResetFences) F(UpdateDescriptorSets) F(WaitForFences)
#define F(n) extern PFN_vk##n n;
INSTANCE_FUNCTIONS(F)
FUNCTIONS(F)
#undef F

#define CHECK(call)                                                                                           \
    do {                                                                                                      \
        const VkResult r_ = (call);                                                                           \
        if (r_ != VK_SUCCESS) fprintf(stderr, "%s: VkResult %d\n", #call, r_), exit(1);                       \
    } while (0)
#define FAIL(...) (fprintf(stderr, __VA_ARGS__), fputc('\n', stderr), exit(1))

enum { FLIGHT = 2, IMAGES = 16, MAX_FRAMES = 40000, QUERIES = 6 };
enum { CPU_WAIT, CPU_ACQUIRE, CPU_CULL, CPU_UPDATE, CPU_RECORD, CPU_SUBMIT, CPU_PRESENT, CPU_STAGES };

typedef struct {
    int distance, caves, rebuilds, particles, width, height, indirect, window, fullscreen, interval, frames,
        split, check_every, verify, broken, hidden;
    double seconds;
    const char *dump, *load;
} mc_options;
typedef struct {
    VkBuffer buffer;
    void *mapped;
    VkDeviceSize size;
} buf;
typedef struct {
    VkImage image;
    VkImageView view;
} img;
typedef struct {
    float view_projection[16], camera[4], fog[4], range[4];
} frame_uniform;
typedef struct {
    float key;
    uint32_t section;
} item;
struct frame {
    VkCommandBuffer commands;
    VkFence fence;
    VkSemaphore acquired;
    buf uniform, staging, particles, indirect;
    VkDescriptorSet set;
    VkQueryPool queries;
    int timed; /* its queries hold a frame that counts */
};

extern mc_options opt;
extern VkDevice device;
extern VkQueue queue;
extern float tick_ns;
extern mc_world world;
extern buf vertex_buffers[64], indices, origins, readback;
extern img atlas, color, depth, offscreen;
extern VkPipelineLayout scene_layout, post_layout;
extern VkPipeline solid, cutout, translucent, post;
extern VkDescriptorSet post_set;
extern VkSwapchainKHR swapchain;
extern img swap[IMAGES];
extern VkSemaphore rendered[IMAGES];
extern PFN_vkAcquireNextImageKHR acquire_image;
extern PFN_vkQueuePresentKHR queue_present;
extern struct frame frames[FLIGHT];
extern const float sky[3];

/* opens the driver; with a CAMetalLayer also a surface and its swapchain */
void open_device(const char *driver, void *layer);
void upload_static(void); /* the world's buffers and the atlas */
void make_resources(void);
void memory_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 from, VkAccessFlags2 written, VkPipelineStageFlags2 to,
                    VkAccessFlags2 read);
void image_barrier(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                   VkPipelineStageFlags2 src, VkAccessFlags2 written, VkPipelineStageFlags2 dst, VkAccessFlags2 read);
#endif
