/* Kernels in air_compare: one dispatch in Metal and one on Lavapipe, then every written texture and buffer. */
#include "air_compare_vk.h"
#include <math.h>
#include "util/half_float.h"

static void dispatch(VkPipeline p, VkPipelineLayout pl, VkDescriptorSet ds, bool uneven,
                     const uint32_t *local) {
    D(vkAllocateCommandBuffers);
    D(vkBeginCommandBuffer);
    D(vkCmdBindPipeline);
    D(vkCmdBindDescriptorSets);
    D(vkCmdPushConstants);
    D(vkCmdDispatch);
    D(vkEndCommandBuffer);
    D(vkQueueSubmit);
    D(vkQueueWaitIdle);
    VkCommandBuffer cb;
    MUST(vkAllocateCommandBuffers(
        dev, &(VkCommandBufferAllocateInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, 0, 1},
        &cb));
    MUST(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
    if (uneven)
        vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 12,
                           (uint32_t[]){local[0] * 2 - 4, local[1] + 3, 1});
    vkCmdDispatch(cb, 2, 2, 1);
    MUST(vkEndCommandBuffer(cb));
    MUST(vkQueueSubmit(
        queue, 1,
        &(VkSubmitInfo){VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb},
        VK_NULL_HANDLE));
    MUST(vkQueueWaitIdle(queue));
}
static bool run(struct cmp_case *c, nir_shader *s, const struct mf_air_info *info, float *image_out,
                uint8_t (*data)[CMP_BUF], uint32_t *buffers) {
    D(vkCreateDescriptorSetLayout);
    D(vkCreatePipelineLayout);
    D(vkCreateComputePipelines);
    D(vkCreateDescriptorPool);
    D(vkAllocateDescriptorSets);
    D(vkUpdateDescriptorSets);
    D(vkCreateImageView);
    D(vkCopyImageToMemoryEXT);
    struct air_vk_dispatch d = {.local = {c->local[0], c->local[1], 1}, .uneven = c->uneven};
    memcpy(d.imageblock, c->tile, sizeof d.imageblock);
    memcpy(d.threadgroup_length, c->threadgroup_length, sizeof d.threadgroup_length);
    struct air_vk_layout l;
    const char *why = NULL;
    if (!air_vk_lower_compute(s, info, &d, &why) || !air_vk_lower(s, 0, 1, storage & 0x7fffffff, &l)) {
        snprintf(c->why, sizeof c->why, "%s", why ? why : l.unsupported);
        return false;
    }
    if (l.simd) {
        snprintf(c->why, sizeof c->why, "SIMD-group functions: %u lanes, not Lavapipe's", l.simd);
        return false;
    }
    VkDescriptorSetLayoutBinding bi[AIR_VK_BINDINGS];
    const uint32_t n = air_vk_bindings(&l, VK_SHADER_STAGE_COMPUTE_BIT, bi);
    VkDescriptorSetLayout dl;
    VkPipelineLayout pl;
    VkPipeline p;
    VkDescriptorPool dp;
    VkDescriptorSet ds;
    MUST(vkCreateDescriptorSetLayout(
        dev,
        &(VkDescriptorSetLayoutCreateInfo){VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = n, .pBindings = bi},
        NULL, &dl));
    MUST(vkCreatePipelineLayout(
        dev,
        &(VkPipelineLayoutCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &dl, .pushConstantRangeCount = 1,
                                      .pPushConstantRanges =
                                          &(VkPushConstantRange){VK_SHADER_STAGE_COMPUTE_BIT, 0, 12}},
        NULL, &pl));
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64},
                                    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 32},
                                    {VK_DESCRIPTOR_TYPE_SAMPLER, 32},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16 * AIR_VK_LEVELS}};
    MUST(vkCreateDescriptorPool(dev,
                                &(VkDescriptorPoolCreateInfo){VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                              .maxSets = 1, .poolSizeCount = 5,
                                                              .pPoolSizes = sizes},
                                NULL, &dp));
    MUST(vkAllocateDescriptorSets(
        dev, &(VkDescriptorSetAllocateInfo){VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dl},
        &ds));
    struct img out[16] = {0};
    static float px[CMP_PIXELS][4];
    for (unsigned i = 0; i < 16; i++) {
        if (!(c->writes >> i & 1)) continue;
        for (unsigned k = 0; k < CMP_PIXELS * 4; k++)
            px[k / 4][k % 4] =
                k / 4 < CMP_OUT * CMP_OUT ? cmp_texel(i, k / 4 % CMP_OUT, k / 4 / CMP_OUT, 0, k % 4) : 0.25f;
        out[i] = image(MF_AIR_TEX_2D, VK_FORMAT_R32G32B32A32_SFLOAT, CMP_OUT, CMP_LEVELS,
                       VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, px);
    }
    /* A slot read as a constant buffer and as a device buffer is one buffer. */
    VkBuffer buf[32] = {0};
    void *map[32] = {0};
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t b = bi[i].binding < AIR_VK_SHADOW ? bi[i].binding
                                                         : bi[i].binding - AIR_VK_SHADOW + AIR_VK_SAMPLER,
                       slot = b & 31;
        VkDescriptorImageInfo ii[AIR_VK_LEVELS] = {{VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL}};
        VkDescriptorBufferInfo bu = {VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
        if (b < AIR_VK_TEXTURE) {
            if (!buf[slot]) buf[slot] = buffer(c->buffer[slot], &map[slot]);
            bu.buffer = buf[slot];
        } else if (b < AIR_VK_SAMPLER)
            ii[0].imageView = out[slot].v ? out[slot].v : texture(slot, info->texture_dim[slot]);
        else if (b < AIR_VK_IMAGE)
            ii[0].sampler = sampler(slot < MF_AIR_INLINE_SAMPLER_BASE
                                        ? 0
                                        : info->inline_sampler_bits[slot - MF_AIR_INLINE_SAMPLER_BASE]);
        else {
            if (slot >= 16 || !out[slot].i) {
                snprintf(c->why, sizeof c->why, "image %u is not one Metal lets it write", slot);
                return false;
            }
            for (unsigned k = 0; k < bi[i].descriptorCount; k++) {
                ii[k].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
                MUST(vkCreateImageView(
                    dev,
                    &(VkImageViewCreateInfo){
                        VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = out[slot].i,
                        .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R32G32B32A32_SFLOAT,
                        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, MIN2(k, CMP_LEVELS - 1), 1, 0, 1}},
                    NULL, &ii[k].imageView));
            }
        }
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                  NULL,
                                  ds,
                                  bi[i].binding,
                                  0,
                                  bi[i].descriptorCount,
                                  bi[i].descriptorType,
                                  ii,
                                  &bu,
                                  NULL};
        vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    VkPipelineShaderStageNirCreateInfoMESA nc = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
                                                 NULL, s};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &nc, 0,
                                                VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, "main"},
                                      .layout = pl};
    MUST(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
    dispatch(p, pl, ds, c->uneven, c->local);
    for (unsigned i = 0; i < CMP_SLOTS; i++)
        if (map[i]) memcpy(data[i], map[i], CMP_BUF), *buffers |= 1u << i;
    for (unsigned i = 0; i < 16; i++)
        for (unsigned v = 0, at = 0; out[i].i && v < CMP_LEVELS; at += (CMP_OUT >> v) * (CMP_OUT >> v), v++) {
            VkImageToMemoryCopyEXT r = {
                VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY_EXT, NULL, image_out + (i * CMP_PIXELS + at) * 4, 0, 0,
                {VK_IMAGE_ASPECT_COLOR_BIT, v, 0, 1},       {0},  {CMP_OUT >> v, CMP_OUT >> v, 1}};
            MUST(vkCopyImageToMemoryEXT(
                dev, &(VkCopyImageToMemoryInfoEXT){VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT, NULL, 0,
                                                   out[i].i, VK_IMAGE_LAYOUT_GENERAL, 1, &r}));
        }
    return true;
}
static bool close_to(float a, float b) {
    return a == b || (isnan(a) && isnan(b)) || fabsf(a - b) <= 0.01f + 0.01f * fabsf(b);
}
/* Nobody says what type a word of a buffer has: equal bits, or close as a float or as two halves. The magnitudes keep
 * small integers, which are tiny floats, from passing as close. */
static bool word_same(uint32_t a, uint32_t b) {
    if (a == b) return true;
    const float fa = uif(a), fb = uif(b);
    if (fabsf(fa) > 1e-6f && fabsf(fb) > 1e-6f && fabsf(fa) < 1e9f && close_to(fa, fb)) return true;
    const float a0 = _mesa_half_to_float(a & 0xffff), b0 = _mesa_half_to_float(b & 0xffff),
                a1 = _mesa_half_to_float(a >> 16), b1 = _mesa_half_to_float(b >> 16);
    return fabsf(a0) > 1e-3f && fabsf(a1) > 1e-3f && close_to(a0, b0) && close_to(a1, b1);
}
enum outcome compare_kernel(struct cmp_case *c, nir_shader *s, const struct mf_air_info *info, uint32_t set) {
    static float mtl[16][CMP_PIXELS][4], vk[16][CMP_PIXELS][4];
    static uint8_t mdata[CMP_SLOTS][CMP_BUF], vdata[CMP_SLOTS][CMP_BUF];
    if (info->tile_rt_mask) {
        snprintf(c->why, sizeof c->why, "tile function");
        return SKIPPED;
    }
    c->local[0] = c->local[1] = CMP_LOCAL;
    if (info->imageblock_pixel_bytes) {
        for (int k = 0; k < 2; k++)
            c->local[k] = c->tile[k] = CMP_TILE;
        /* These have tables for one threadgroup size: 400 entries, and 720 for (16 + 4) x (32 + 4). */
        if (!strncmp(c->name, "variable_blur_copy", 18)) c->local[0] = c->local[1] = 20;
        if (!strncmp(c->name, "variable_blur_down", 18)) c->local[0] = c->tile[0] = 16;
    }
    uint32_t buffers = 0;
    if (!cmp_metal_kernel(c, mtl[0][0], mdata) || !run(c, s, info, vk[0][0], vdata, &buffers)) return SKIPPED;
    unsigned changed = 0, bad = 0;
    char first[128] = "";
    float worst = 0;
    for (unsigned i = 0; i < 16; i++)
        for (unsigned k = 0; (c->writes >> i & 1) && k < CMP_PIXELS * 4; k++) {
            const unsigned t = k / 4;
            const float a = vk[i][t][k % 4], m = mtl[i][t][k % 4],
                        old =
                            t < CMP_OUT * CMP_OUT ? cmp_texel(i, t % CMP_OUT, t / CMP_OUT, 0, k % 4) : 0.25f;
            changed += m != old || a != old;
            if (a != m && !(isnan(a) && isnan(m))) worst = fmaxf(worst, fabsf(a - m));
            if (close_to(a, m)) continue;
            if (!bad++)
                snprintf(first, sizeof first, "texture %u, texel %u.%c is %g, Metal has %g", i, t,
                         "rgba"[k % 4], a, m);
        }
    for (unsigned i = 0; i < CMP_SLOTS; i++)
        for (unsigned k = 0; (buffers >> i & 1) && k < CMP_BUF; k += 4) {
            uint32_t a, m, old;
            memcpy(&a, vdata[i] + k, 4);
            memcpy(&m, mdata[i] + k, 4);
            memcpy(&old, c->buffer[i] + k, 4);
            changed += m != old || a != old;
            if (word_same(a, m)) continue;
            if (!bad++)
                snprintf(first, sizeof first, "buffer %u + %u is %08x (%g), Metal has %08x (%g)", i, k, a,
                         uif(a), m, uif(m));
        }
    if (bad)
        printf("  DIFFERENT  %-40s set %u: %u of %u values, worst %g; %s\n", c->name, set, bad, changed,
               worst, first);
    else if (verbose)
        printf("  same       %-40s set %u: worst %g, %u values written\n", c->name, set, worst, changed);
    return bad ? DIFFERENT : changed ? SAME : EMPTY;
}
