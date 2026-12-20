/* Loads a Turnip ICD (argv[1]) the way the Vulkan loader would and walks it through instance, physical device,
 * device, memory (allocate, map, write, read back), and an empty queue submission with a fence. Prints one
 * "PASS <step>" per step; exits non-zero at the first failure. Built against Mesa's Vulkan headers. */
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

    vkDestroyFence(dev, fence, NULL);
    vkFreeMemory(dev, mem, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    printf("PASS turnip_smoke\n");
    return 0;
}
