/* Loads a Turnip ICD (argv[1]) the way the Vulkan loader would and walks it through instance, physical device,
 * device, memory (allocate, map, write, read back), an empty queue submission with a fence, and a command buffer
 * that fills a buffer (vkCmdFillBuffer) read back by the CPU. Prints one "PASS <step>" per step; exits non-zero at
 * the first failure. --no-gpu: the GPU does not execute (host fake CP): the fill is submitted and its fence
 * waited for, the contents are not checked. Built against Mesa's Vulkan headers. */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#define STEP(cond, name)                                                                                     \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            fprintf(stderr, "FAIL %s (line %d)\n", name, __LINE__);                                          \
            return 1;                                                                                        \
        }                                                                                                    \
        printf("PASS %s\n", name);                                                                           \
    } while (0)

typedef VkResult (*PFN_negotiate)(uint32_t *);

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const int gpu_executes = !(argc > 2 && strcmp(argv[2], "--no-gpu") == 0);
    void *icd = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!icd) fprintf(stderr, "%s\n", dlerror());
    STEP(icd != NULL, "dlopen");
    PFN_negotiate negotiate = (PFN_negotiate)dlsym(icd, "vk_icdNegotiateLoaderICDInterfaceVersion");
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(icd, "vk_icdGetInstanceProcAddr");
    uint32_t iface = 5;
    STEP(negotiate && gipa && negotiate(&iface) == VK_SUCCESS, "icd_interface");

    PFN_vkCreateInstance create_instance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "turnip_smoke", 1, NULL, 0, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    VkInstance inst = VK_NULL_HANDLE;
    STEP(create_instance && create_instance(&ici, NULL, &inst) == VK_SUCCESS, "instance");
#define I(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
    I(vkEnumeratePhysicalDevices);
    I(vkGetPhysicalDeviceProperties);
    I(vkGetPhysicalDeviceMemoryProperties);
    I(vkCreateDevice);
    I(vkGetDeviceProcAddr);
    I(vkDestroyInstance);
    uint32_t n = 1;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    STEP(vkEnumeratePhysicalDevices(inst, &n, &pd) == VK_SUCCESS && n == 1, "physical_device");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    printf("device: %s (0x%x)\n", props.deviceName, props.deviceID);
    STEP(strstr(props.deviceName, "690") != NULL, "is_a690");

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 0, NULL, NULL};
    VkDevice dev = VK_NULL_HANDLE;
    STEP(vkCreateDevice(pd, &dci, NULL, &dev) == VK_SUCCESS, "device");
#define D(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name)
    D(vkAllocateMemory);
    D(vkMapMemory);
    D(vkUnmapMemory);
    D(vkFreeMemory);
    D(vkGetDeviceQueue);
    D(vkCreateFence);
    D(vkQueueSubmit);
    D(vkWaitForFences);
    D(vkDestroyFence);
    D(vkDestroyDevice);
    D(vkCreateBuffer);
    D(vkGetBufferMemoryRequirements);
    D(vkBindBufferMemory);
    D(vkDestroyBuffer);
    D(vkCreateCommandPool);
    D(vkDestroyCommandPool);
    D(vkAllocateCommandBuffers);
    D(vkBeginCommandBuffer);
    D(vkCmdFillBuffer);
    D(vkCmdPipelineBarrier);
    D(vkEndCommandBuffer);
    D(vkResetFences);

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) {
            type = i;
            break;
        }
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, 65536, type};
    VkDeviceMemory mem = VK_NULL_HANDLE;
    STEP(type != UINT32_MAX && vkAllocateMemory(dev, &mai, NULL, &mem) == VK_SUCCESS, "allocate");
    void *p = NULL;
    STEP(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS && p, "map");
    memset(p, 0x5a, 65536);
    vkUnmapMemory(dev, mem);
    void *q = NULL;
    STEP(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &q) == VK_SUCCESS && ((unsigned char *)q)[65535] == 0x5a,
         "remap_keeps_contents");
    vkUnmapMemory(dev, mem);

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(dev, 0, 0, &queue);
    VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0};
    VkFence fence = VK_NULL_HANDLE;
    STEP(vkCreateFence(dev, &fci, NULL, &fence) == VK_SUCCESS, "fence");
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 0, NULL, 0, NULL};
    STEP(vkQueueSubmit(queue, 1, &si, fence) == VK_SUCCESS, "submit");
    STEP(vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull) == VK_SUCCESS, "fence_signaled");

    /* a command buffer the GPU runs: fill 64 KiB with a pattern, make it visible to the host */
    VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 65536, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    VkBuffer buf = VK_NULL_HANDLE;
    STEP(vkCreateBuffer(dev, &bci, NULL, &buf) == VK_SUCCESS, "buffer");
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    STEP((mr.memoryTypeBits >> type & 1u) && mr.size <= 65536 && vkBindBufferMemory(dev, buf, mem, 0) == VK_SUCCESS,
         "bind");
    VkCommandPoolCreateInfo cpi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, 0, 0};
    VkCommandPool pool = VK_NULL_HANDLE;
    STEP(vkCreateCommandPool(dev, &cpi, NULL, &pool) == VK_SUCCESS, "command_pool");
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb = VK_NULL_HANDLE;
    STEP(vkAllocateCommandBuffers(dev, &cai, &cb) == VK_SUCCESS, "command_buffer");
    VkCommandBufferBeginInfo cbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    STEP(vkBeginCommandBuffer(cb, &cbi) == VK_SUCCESS, "begin");
    vkCmdFillBuffer(cb, buf, 0, 65536, 0xc0ffee42u);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT,
                          VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                         NULL);
    STEP(vkEndCommandBuffer(cb) == VK_SUCCESS, "end");
    STEP(vkResetFences(dev, 1, &fence) == VK_SUCCESS, "reset_fence");
    VkSubmitInfo fill = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
    STEP(vkQueueSubmit(queue, 1, &fill, fence) == VK_SUCCESS, "submit_fill");
    STEP(vkWaitForFences(dev, 1, &fence, VK_TRUE, 2000000000ull) == VK_SUCCESS, "fill_fence");
    if (gpu_executes) {
        void *r = NULL;
        STEP(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, &r) == VK_SUCCESS, "map_result");
        const uint32_t *w = r;
        uint32_t good = 0;
        for (uint32_t i = 0; i < 65536 / 4; ++i) good += w[i] == 0xc0ffee42u;
        printf("fill: %u of 16384 words written (first 0x%08x, last 0x%08x)\n", good, w[0], w[16383]);
        STEP(good == 16384, "fill_readback");
        vkUnmapMemory(dev, mem);
    }
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyBuffer(dev, buf, NULL);

    vkDestroyFence(dev, fence, NULL);
    vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    printf("PASS turnip_smoke\n");
    return 0;
}
