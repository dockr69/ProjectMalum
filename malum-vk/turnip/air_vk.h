/* From air2nir.c's NIR, which numbers its resources by Metal slot, to NIR that Turnip takes as a pipeline stage:
 * every slot becomes a descriptor, and the two V3D-only operations become Vulkan ones. */
#ifndef MALUM_AIR_VK_H
#define MALUM_AIR_VK_H
#include <stdbool.h>
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif
struct nir_shader;
struct nir_shader_compiler_options;
/* Bindings within a stage's set: Metal slot n of a kind is binding base + n. */
enum {
    AIR_VK_UBO = 0,
    AIR_VK_SSBO = 32,
    AIR_VK_TEXTURE = 64,
    AIR_VK_SAMPLER = 96, /* 16 argument samplers, then the function's constexpr ones */
    AIR_VK_IMAGE = 128,
    AIR_VK_COLOR = 160, /* [[color(n)]] inputs: input attachments */
    AIR_VK_BINDINGS = 168
};
struct air_vk_layout {
    uint8_t used[AIR_VK_BINDINGS];
    VkDescriptorType type[AIR_VK_BINDINGS];
    uint32_t color_reads;    /* render targets read: the pass needs local read or a self-dependency */
    const char *unsupported; /* set when air_vk_lower returns false */
};
/* 'set': the descriptor set of this stage. 'samples': the pass's sample count, compiled in.
 * 'storage': the constant buffer slots to read as storage buffers. The caller sets a slot whose buffer is bound
 * at an offset that is not a multiple of minUniformBufferOffsetAlignment (64). Slots that the function indexes at
 * run time, or reads past maxUniformBufferRange (64 KiB), become storage buffers without being asked for. */
bool air_vk_lower(struct nir_shader *s, uint32_t set, uint32_t samples, uint32_t storage,
                  struct air_vk_layout *out);
/* Fills 'b' (AIR_VK_BINDINGS entries) with the layout's bindings; returns how many. */
uint32_t air_vk_bindings(const struct air_vk_layout *l, VkShaderStageFlags stage,
                         VkDescriptorSetLayoutBinding *b);
/* The NIR options of this device's compiler. NIR handed to a pipeline must have been built with them. */
const struct nir_shader_compiler_options *air_vk_nir_options(VkDevice dev);
#ifdef __cplusplus
}
#endif
#endif
