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
struct mf_air_info;
/* Bindings within a stage's set: Metal slot n of a kind is binding base + n. */
enum {
    AIR_VK_UBO = 0,
    AIR_VK_SSBO = 32,
    AIR_VK_TEXTURE = 64,
    AIR_VK_SAMPLER = 96, /* 16 argument samplers, then the function's constexpr ones */
    AIR_VK_IMAGE = 128,
    AIR_VK_COLOR = 160,  /* [[color(n)]] inputs: input attachments */
    AIR_VK_SHADOW = 192, /* the samplers again, where the function compares: Metal has one for both uses */
    AIR_VK_BINDINGS = 224,
    AIR_VK_LEVELS = 16 /* descriptors of an image binding whose function chooses the mip level */
};
struct air_vk_layout {
    uint8_t used[AIR_VK_BINDINGS]; /* descriptors in the binding: 0, 1 or AIR_VK_LEVELS */
    VkDescriptorType type[AIR_VK_BINDINGS];
    uint8_t simd; /* a kernel with SIMD-group functions: it only works with subgroups of exactly this size */
    uint32_t color_reads;    /* render targets read: the pass needs local read or a self-dependency */
    const char *unsupported; /* set when air_vk_lower returns false */
};
/* 'set': the descriptor set of this stage. 'samples': the pass's sample count, compiled in.
 * 'storage': the constant buffer slots to read as storage buffers. The caller sets a slot whose buffer is bound
 * at an offset that is not a multiple of minUniformBufferOffsetAlignment (64). Slots that the function indexes at
 * run time, or reads past maxUniformBufferRange (64 KiB), become storage buffers without being asked for. */
bool air_vk_lower(struct nir_shader *s, uint32_t set, uint32_t samples, uint32_t storage,
                  struct air_vk_layout *out);
/* One size and shape of a kernel's dispatch: a pipeline each */
struct air_vk_dispatch {
    uint32_t local[3];               /* threads per threadgroup */
    uint32_t imageblock[2];          /* setImageblockWidth:height:, 0: as large as the threadgroup */
    uint32_t threadgroup_length[31]; /* setThreadgroupMemoryLength:atIndex: */
    bool
        uneven; /* dispatchThreads: with a grid that is no multiple of 'local'. The caller dispatches the number of
                  * groups rounded up and pushes the grid (3 x uint32_t) as push constant 0. */
};
/* Before air_vk_lower: writes to the textures in 'slots' (a mask) are encoded as sRGB. Vulkan has no storage images
 * of sRGB formats, so the caller binds these as the linear format of the same bits. */
void air_vk_encode_srgb(struct nir_shader *s, uint32_t slots);
/* Before air_vk_lower: Metal's BGR10_XR holds 0 at 384 and 1 at 894 of 1023; Vulkan has no such format. The caller
 * binds the plain 10-bit one, and the shader converts. Blending works on the
 * stored values s x + z: with factors f and g, s (f x + g y) + z = (s f x + z (1 - g)) + g (s y + z). The shader
 * puts out the first term. */
struct air_vk_xr {
    uint32_t read, write; /* textures (masks) */
    uint8_t color;        /* render targets written, and read as [[color(n)]] */
    struct {
        uint8_t on, src, dst; /* MTLBlendFactor, added; the pipeline blends with ONE and dst */
    } blend[8];
};
void air_vk_encode_xr(struct nir_shader *s, const struct air_vk_xr *x);
/* For a kernel, before air_vk_lower. */
bool air_vk_lower_compute(struct nir_shader *s, const struct mf_air_info *info,
                          const struct air_vk_dispatch *d, const char **why);
/* Fills 'b' (AIR_VK_BINDINGS entries) with the layout's bindings; returns how many. */
uint32_t air_vk_bindings(const struct air_vk_layout *l, VkShaderStageFlags stage,
                         VkDescriptorSetLayoutBinding *b);
/* The NIR options of this device's compiler. NIR handed to a pipeline must have been built with them. */
const struct nir_shader_compiler_options *air_vk_nir_options(VkDevice dev);
/* How passes render from now on, to compare: 0 as the driver decides, 1 straight to memory, 2 in tiles. */
void air_vk_render_mode(int mode);
#ifdef __cplusplus
}
#endif
#endif
