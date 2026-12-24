/* libvulkan.1.dylib for Mesa's Zink without a Vulkan loader: it forwards to one driver.
 *
 * Zink opens "@rpath/libvulkan.1.dylib" and asks it for vkGetInstanceProcAddr. A driver (ICD) does not export
 * that name, and the board has no Khronos loader. This library loads the driver named by MALUM_GL_ICD, or
 * libvulkan_freedreno.dylib next to itself, and passes every lookup through. There are no layers. */
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

#define EXPORT __attribute__((visibility("default")))

static PFN_vkGetInstanceProcAddr driver_gipa;
static PFN_vkGetDeviceProcAddr driver_gdpa; /* a driver returns it only for an instance */
static pthread_once_t once = PTHREAD_ONCE_INIT;

static void open_driver(void) {
    char path[PATH_MAX];
    const char *icd = getenv("MALUM_GL_ICD");
    Dl_info self;
    if (!icd) {
        const char *slash = dladdr((const void *)open_driver, &self) ? strrchr(self.dli_fname, '/') : NULL;
        if (!slash) return;
        snprintf(path, sizeof path, "%.*s/libvulkan_freedreno.dylib", (int)(slash - self.dli_fname), self.dli_fname);
        icd = path;
    }
    void *driver = dlopen(icd, RTLD_NOW | RTLD_LOCAL);
    if (!driver) {
        fprintf(stderr, "[malum:gl] %s\n", dlerror());
        return;
    }
    VkResult (*negotiate)(uint32_t *) =
        (VkResult(*)(uint32_t *))dlsym(driver, "vk_icdNegotiateLoaderICDInterfaceVersion");
    uint32_t version = 5;
    if (negotiate && negotiate(&version) != VK_SUCCESS) return;
    driver_gipa = (PFN_vkGetInstanceProcAddr)dlsym(driver, "vk_icdGetInstanceProcAddr");
    if (!driver_gipa) fprintf(stderr, "[malum:gl] %s is not a Vulkan driver\n", icd);
}

/* the loader's job, not the driver's: there are no layers */
static VKAPI_ATTR VkResult VKAPI_CALL no_layers(uint32_t *count, VkLayerProperties *properties) {
    (void)properties;
    *count = 0;
    return VK_SUCCESS;
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name) {
    pthread_once(&once, open_driver);
    if (!driver_gipa) return NULL;
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction)vkGetInstanceProcAddr;
    if (!strcmp(name, "vkEnumerateInstanceLayerProperties")) return (PFN_vkVoidFunction)no_layers;
    if (instance && !driver_gdpa)
        driver_gdpa = (PFN_vkGetDeviceProcAddr)driver_gipa(instance, "vkGetDeviceProcAddr");
    return driver_gipa(instance, name);
}

EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name) {
    return driver_gdpa ? driver_gdpa(device, name) : NULL;
}
