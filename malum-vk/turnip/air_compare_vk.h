/* What the graphics and the compute half of air_compare share on the Vulkan side */
#ifndef MALUM_AIR_COMPARE_VK_H
#define MALUM_AIR_COMPARE_VK_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "vk_internal_exts.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "air2nir.h"
#include "air_vk.h"
#include "air_compare.h"

extern VkDevice dev;
extern VkQueue queue;
extern VkCommandPool pool;
extern PFN_vkGetDeviceProcAddr gdpa;
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance, const char *);
#define I(n) PFN_##n n = (PFN_##n)vk_icdGetInstanceProcAddr(inst, #n)
#define D(n) PFN_##n n = (PFN_##n)gdpa(dev, #n)
#define MUST(c)                                                                                              \
    do {                                                                                                     \
        const VkResult r_ = (c);                                                                             \
        if (r_ != VK_SUCCESS) {                                                                              \
            fprintf(stderr, "%s: %d\n", #c, r_);                                                             \
            exit(2);                                                                                         \
        }                                                                                                    \
    } while (0)


struct img {
    VkImage i;
    VkImageView v;
};
void vk_open(void);
#endif
