/* Render pipelines. Most of Metal's state is dynamic in Vulkan; what is not makes a variant (mvk_variant_key). */
#include "mvk.h"
#include <dispatch/dispatch.h>
#include <os/log.h>
#include <stdatomic.h>
#include <time.h>
#include "vk_internal_exts.h"
#include "compiler/nir/nir.h"

/* Variants are compiled when their pipeline is made, by the thread that makes it or a worker, as an application
 * expects of Metal; no lock is held meanwhile. The translator, NIR and Turnip's compiler keep their state per call. */
enum { WORKERS = 3, COMPILES = 32 };
static struct {
    pthread_mutex_t lock; /* every pipeline's variants and their states */
    pthread_cond_t built;
    pthread_once_t once;
    dispatch_queue_t worker[WORKERS];
    unsigned next;
    struct mvk_variant *now[COMPILES]; /* being compiled */
    _Atomic(pthread_t) drawing; /* the last thread that drew */
} compiler = {.lock = PTHREAD_MUTEX_INITIALIZER, .built = PTHREAD_COND_INITIALIZER, .once = PTHREAD_ONCE_INIT};

static const struct mf_air_constants *constants(const struct mfcs_constants *in,
                                                struct mf_air_constants *out) {
    if (!in || !(in->set[0] | in->set[1])) return NULL;
    memset(out, 0, sizeof *out);
    for (unsigned i = 0; i < MF_AIR_MAX_FUNCTION_CONSTANTS; i++)
        if (in->set[i / 64] >> i % 64 & 1) mf_air_constant_set(out, i, in->bytes[i], MF_AIR_FC_BYTES);
    return out;
}
static bool translate(struct mfrp_pipeline *p, const struct mfrp_pipeline_desc *d, char *err,
                      size_t err_size) {
    struct mf_air_varyings *vary = calloc(1, sizeof *vary);
    struct mf_air_constants c;
    if (!vary) return mvk_fail(err, err_size, "no memory");
    for (unsigned i = 0; d->has_vertex_desc && i < MFRP_MAX_ATTRS; i++)
        if (d->attr[i].format && d->attr[i].buffer < MFCS_MAX_BUFFERS)
            vary->vertex_buffers |= 1u << d->attr[i].buffer;
    /* one table for both: it says which varying of the vertex function is which of the fragment function */
    p->stage[0].nir =
        mf_air_to_nir_linked(NULL, d->vs_bitcode, d->vs_size, d->vs_name, constants(d->vs_constants, &c),
                             (const struct mf_air_linked_function *)d->vs_linked, d->vs_linked_count, vary,
                             &p->stage[0].info, err, err_size);
    if (p->stage[0].nir && d->fs_bitcode && d->rasterization_enabled)
        p->stage[1].nir =
            mf_air_to_nir_linked(NULL, d->fs_bitcode, d->fs_size, d->fs_name, constants(d->fs_constants, &c),
                                 (const struct mf_air_linked_function *)d->fs_linked, d->fs_linked_count,
                                 vary, &p->stage[1].info, err, err_size);
    mvk_stage_scan(&p->stage[0]);
    mvk_stage_scan(&p->stage[1]);
    free(vary);
    return p->stage[0].nir && (p->stage[1].nir || !d->fs_bitcode || !d->rasterization_enabled);
}
/* Blending in Metal's XR format is done by the shader in part (air_vk_encode_xr), which does not know what is there. */
static bool blend_xr(struct mfrp_pipeline *p, unsigned target, char *err, size_t err_size) {
    const struct mfrp_color_desc *c = &p->d.color[target];
    p->xr.color |= (uint8_t)(1u << target);
    if (!c->blend) return true;
    /* bits; not the source's colour times the destination: the GPU takes what the shader puts out for it */
    static const uint16_t src = 0x73f, dst = 0x333;
    if (c->op_rgb || c->src_rgb > 10 || c->dst_rgb > 9 || !(src >> c->src_rgb & 1) || !(dst >> c->dst_rgb & 1))
        return mvk_fail(err, err_size, "colour attachment %u: blending %u, %u, %u in format %u is not supported",
                        target, c->src_rgb, c->dst_rgb, c->op_rgb, c->pixel_format);
    p->xr.blend[target].on = 1;
    p->xr.blend[target].src = c->src_rgb;
    p->xr.blend[target].dst = c->dst_rgb;
    return true;
}
static bool check(struct mfrp_pipeline *p, char *err, size_t err_size) {
    const struct mfrp_pipeline_desc *d = &p->d;
    const struct mf_air_info *vs = &p->stage[0].info, *fs = &p->stage[1].info;
    if (vs->stage != MESA_SHADER_VERTEX || (p->stage[1].nir && fs->stage != MESA_SHADER_FRAGMENT))
        return mvk_fail(err, err_size, "not a vertex and a fragment function");
    if (d->sample_count > 1) return mvk_fail(err, err_size, "multisampling is not supported yet");
    if (vs->writes_layer) return mvk_fail(err, err_size, "layered rendering is not supported yet");
    if (p->stage[0].nir->info.writes_memory && d->rasterization_enabled && vs->vs_output_mask)
        return mvk_fail(err, err_size,
                        "a vertex function without a position can only be used with rasterization off");
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) {
        const struct mfrp_color_desc *c = &d->color[i];
        if (!c->pixel_format) continue;
        const struct mvk_format *f = mvk_format(c->pixel_format);
        if (!f || f->aspect != VK_IMAGE_ASPECT_COLOR_BIT || f->block != 1)
            return mvk_fail(err, err_size, "colour attachment %u: pixel format %u is not supported", i,
                            c->pixel_format);
        if (c->src_rgb > 18 || c->dst_rgb > 18 || c->src_a > 18 || c->dst_a > 18 || c->op_rgb > 4 ||
            c->op_a > 4)
            return mvk_fail(err, err_size, "colour attachment %u: unknown blend factor or operation", i);
        if (c->pixel_format == MVK_XR && !blend_xr(p, i, err, err_size)) return false;
    }
    for (unsigned i = 0; i < 8; i++)
        if (fs->fb_fetch_mask >> i & 1 && (i >= MFRP_MAX_RTS || !d->color[i].pixel_format))
            return mvk_fail(err, err_size, "reads colour attachment %u, which the pipeline does not have", i);
    if (d->depth_format && d->stencil_format && d->depth_format != d->stencil_format)
        return mvk_fail(err, err_size, "depth and stencil in different textures (%u, %u) are not supported",
                        d->depth_format, d->stencil_format);
    if (d->depth_format &&
        (!mvk_format(d->depth_format) || !(mvk_format(d->depth_format)->aspect & VK_IMAGE_ASPECT_DEPTH_BIT)))
        return mvk_fail(err, err_size, "depth format %u is not supported", d->depth_format);
    if (d->stencil_format && (!mvk_format(d->stencil_format) ||
                              !(mvk_format(d->stencil_format)->aspect & VK_IMAGE_ASPECT_STENCIL_BIT)))
        return mvk_fail(err, err_size, "stencil format %u is not supported", d->stencil_format);
    if (!vs->vertex_input_mask) return true;
    if (!d->has_vertex_desc)
        return mvk_fail(err, err_size, "[[stage_in]] attributes, but the pipeline has no vertex descriptor");
    for (unsigned i = 0; i < MFRP_MAX_ATTRS; i++) {
        if (!(vs->vertex_input_mask >> i & 1)) continue;
        const struct mfrp_vertex_attr *a = &d->attr[i];
        if (!mvk_vertex_format(a->format, 0) || !mvk_format_fetched(mvk_vertex_format(a->format, 1)) ||
            a->buffer >= MFCS_MAX_BUFFERS)
            return mvk_fail(err, err_size, "vertex attribute %u: format %u is not supported", i, a->format);
        if (d->layout[a->buffer].step_function > 2)
            return mvk_fail(err, err_size, "vertex attribute %u: per-patch data is not supported", i);
        p->vertex_buffers |= 1u << a->buffer;
    }
    return true;
}
static void destroy_now(struct mfrp_pipeline *p) {
    pthread_mutex_lock(&compiler.lock);
    while (p->building)
        pthread_cond_wait(&compiler.built, &compiler.lock);
    pthread_mutex_unlock(&compiler.lock);
    MVK_COUNT(destroyed, 1);
    for (struct mvk_variant *v = p->variants, *n; v; v = n) {
        n = v->next;
        vk.DestroyPipeline(gpu.dev, v->pipeline, NULL);
        vk.DestroyPipelineLayout(gpu.dev, v->layout, NULL);
        vk.DestroyDescriptorSetLayout(gpu.dev, v->set[0].dsl, NULL);
        vk.DestroyDescriptorSetLayout(gpu.dev, v->set[1].dsl, NULL);
        free(v->why);
        free(v);
    }
    ralloc_free(p->stage[0].nir);
    ralloc_free(p->stage[1].nir);
    free(p);
}
void mfrp_pipeline_destroy(struct mfrp_pipeline *p) {
    if (!p) return;
    pthread_mutex_lock(&compiler.lock);
    p->destroyed = true;
    const bool unused = !p->users;
    pthread_mutex_unlock(&compiler.lock);
    if (unused) destroy_now(p);
}
bool mvk_use_pipeline(struct mvk_use *u, struct mfrp_pipeline *p) {
    for (const struct mvk_drawn_with *d = u->pipelines; d; d = d->next)
        if (d->pipeline == p) return true;
    struct mvk_drawn_with *d = malloc(sizeof *d);
    if (!d) return false;
    *d = (struct mvk_drawn_with){u->pipelines, p};
    u->pipelines = d;
    pthread_mutex_lock(&compiler.lock);
    p->users++;
    pthread_mutex_unlock(&compiler.lock);
    return true;
}
void mvk_pipelines_release(struct mvk_use *u) {
    for (struct mvk_drawn_with *d = u->pipelines, *n; d; d = n) {
        n = d->next;
        pthread_mutex_lock(&compiler.lock);
        const bool last = !--d->pipeline->users && d->pipeline->destroyed;
        pthread_mutex_unlock(&compiler.lock);
        if (last) destroy_now(d->pipeline);
        free(d);
    }
    u->pipelines = NULL;
}
static uint64_t hash(uint64_t h, const void *data, size_t size) { /* FNV-1a */
    for (const uint8_t *p = data; size--; p++)
        h = (h ^ *p) * 0x100000001b3;
    return h;
}
static uint64_t hash_function(uint64_t h, const void *bitcode, size_t size, const char *name,
                              const struct mfcs_constants *c) {
    h = hash(h, &bitcode, sizeof bitcode); /* libraries stay where they are; a copy only costs time */
    h = hash(h, &size, sizeof size);
    if (name) h = hash(h, name, strlen(name) + 1);
    for (unsigned i = 0; c && i < MF_AIR_MAX_FUNCTION_CONSTANTS; i++)
        if (c->set[i / 64] >> i % 64 & 1) h = hash(hash(h, &i, sizeof i), c->bytes[i], sizeof c->bytes[i]);
    return h;
}
static void compile_first(struct mfrp_pipeline *p);
struct mfrp_pipeline *mfrp_pipeline_create(const struct mfrp_pipeline_desc *d, char *err, size_t err_size) {
    if (!mvk_open(err, err_size)) return NULL;
    struct mfrp_pipeline *p = calloc(1, sizeof *p);
    if (!p) return mvk_fail(err, err_size, "no memory"), NULL;
    snprintf(p->name, sizeof p->name, "%s / %s", d->vs_name, d->fs_bitcode && d->fs_name ? d->fs_name : "-");
    p->d = *d;
    p->functions = hash_function(0xcbf29ce484222325, d->vs_bitcode, d->vs_size, d->vs_name, d->vs_constants);
    p->functions = hash_function(p->functions, d->fs_bitcode, d->fs_size, d->fs_name, d->fs_constants);
    /* the caller's memory */
    p->d.vs_bitcode = p->d.fs_bitcode = p->d.vs_name = p->d.fs_name = NULL;
    p->d.vs_linked = p->d.fs_linked = NULL;
    p->d.vs_constants = p->d.fs_constants = NULL;
    char why[400] = "";
    if (translate(p, d, why, sizeof why) && check(p, why, sizeof why)) {
        compile_first(p);
        return p;
    }
    mvk_fail(err, err_size, "%s: %s", p->name, why);
    mfrp_pipeline_destroy(p);
    return NULL;
}

/* --- variants ------------------------------------------------------------ */
static VkBlendFactor factor(uint8_t m) {
    static const VkBlendFactor f[] = {VK_BLEND_FACTOR_ZERO,
                                      VK_BLEND_FACTOR_ONE,
                                      VK_BLEND_FACTOR_SRC_COLOR,
                                      VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
                                      VK_BLEND_FACTOR_SRC_ALPHA,
                                      VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                      VK_BLEND_FACTOR_DST_COLOR,
                                      VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
                                      VK_BLEND_FACTOR_DST_ALPHA,
                                      VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
                                      VK_BLEND_FACTOR_SRC_ALPHA_SATURATE,
                                      VK_BLEND_FACTOR_CONSTANT_COLOR,
                                      VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
                                      VK_BLEND_FACTOR_CONSTANT_ALPHA,
                                      VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
                                      VK_BLEND_FACTOR_SRC1_COLOR,
                                      VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
                                      VK_BLEND_FACTOR_SRC1_ALPHA,
                                      VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA};
    return f[m];
}
static VkColorComponentFlags write_mask(uint8_t m) {
    return (m & 8 ? VK_COLOR_COMPONENT_R_BIT : 0) | (m & 4 ? VK_COLOR_COMPONENT_G_BIT : 0) |
           (m & 2 ? VK_COLOR_COMPONENT_B_BIT : 0) | (m & 1 ? VK_COLOR_COMPONENT_A_BIT : 0);
}
static uint32_t vertex_input(const struct mfrp_pipeline *p, VkVertexInputAttributeDescription *a) {
    uint32_t n = 0;
    nir_foreach_variable_with_modes(v, p->stage[0].nir, nir_var_shader_in) {
        const int i = v->data.location - VERT_ATTRIB_GENERIC0;
        if (i < 0 || i >= MFRP_MAX_ATTRS || !(p->stage[0].info.vertex_input_mask >> i & 1)) continue;
        const enum glsl_base_type t = glsl_get_base_type(v->type);
        const unsigned wants = glsl_base_type_is_integer(t) ? glsl_unsigned_base_type_of(t) != t ? 2 : 1 : 0;
        const struct mfrp_vertex_attr *d = &p->d.attr[i];
        a[n++] = (VkVertexInputAttributeDescription){(uint32_t)i, d->buffer,
                                                     mvk_vertex_format(d->format, wants), d->offset};
    }
    return n;
}
static bool build(const struct mfrp_pipeline *p, struct mvk_variant *v, nir_shader *nir[2], char *err,
                  size_t err_size) {
    const struct mfrp_pipeline_desc *d = &p->d;
    static const VkShaderStageFlagBits stages[2] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
    VkPipelineShaderStageNirCreateInfoMESA nc[2];
    VkPipelineShaderStageCreateInfo st[2];
    uint32_t count = 0;
    for (unsigned i = 0; i < 2; i++) {
        VkDescriptorSetLayoutBinding b[AIR_VK_BINDINGS];
        uint32_t n = 0;
        if (p->stage[i].nir) {
            nir[i] = nir_shader_clone(NULL, p->stage[i].nir);
            air_vk_encode_srgb(nir[i], v->key.srgb[i]);
            struct air_vk_xr xr = p->xr;
            xr.read = xr.write = v->key.xr[i];
            air_vk_encode_xr(nir[i], &xr);
            if (!air_vk_lower(nir[i], i, 1, v->key.storage[i], &v->set[i].layout))
                return mvk_fail(err, err_size, "%s", v->set[i].layout.unsupported);
            n = air_vk_bindings(&v->set[i].layout, stages[i], b);
            nc[count] = (VkPipelineShaderStageNirCreateInfoMESA){
                VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, NULL, nir[i]};
            st[count] = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                          &nc[count],
                                                          0,
                                                          stages[i],
                                                          VK_NULL_HANDLE,
                                                          "main",
                                                          NULL};
            count++;
        }
        MVK_TRY(vk.CreateDescriptorSetLayout(
                    gpu.dev,
                    &(VkDescriptorSetLayoutCreateInfo){VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                       .bindingCount = n, .pBindings = b},
                    NULL, &v->set[i].dsl),
                err, err_size);
    }
    const VkDescriptorSetLayout dsl[2] = {v->set[0].dsl, v->set[1].dsl};
    MVK_TRY(
        vk.CreatePipelineLayout(gpu.dev,
                                &(VkPipelineLayoutCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                              .setLayoutCount = 2, .pSetLayouts = dsl},
                                NULL, &v->layout),
        err, err_size);

    VkVertexInputAttributeDescription va[MFRP_MAX_ATTRS];
    VkVertexInputBindingDescription vb[MFCS_MAX_BUFFERS];
    VkVertexInputBindingDivisorDescriptionEXT vd[MFCS_MAX_BUFFERS];
    uint32_t bindings = 0, divisors = 0;
    for (uint32_t i = 0; i < MFCS_MAX_BUFFERS; i++) {
        if (!(p->vertex_buffers >> i & 1)) continue;
        const bool instance = d->layout[i].step_function == 2;
        vb[bindings++] = (VkVertexInputBindingDescription){
            i, 0, instance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
        if (instance && d->layout[i].step_rate > 1)
            vd[divisors++] = (VkVertexInputBindingDivisorDescriptionEXT){i, d->layout[i].step_rate};
    }
    const VkPipelineVertexInputDivisorStateCreateInfoEXT dv = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT, NULL, divisors, vd};
    const VkPipelineVertexInputStateCreateInfo vi = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        divisors ? &dv : NULL,
        0,
        bindings,
        vb,
        vertex_input(p, va),
        va};
    static const VkPrimitiveTopology class[] = {VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
                                                VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
                                                VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    const VkPipelineInputAssemblyStateCreateInfo ia = {
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = class[v->key.topology]};
    const VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                  .viewportCount = 1, .scissorCount = 1};
    const VkPipelineRasterizationStateCreateInfo rs = {
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .depthClampEnable = v->key.depth_clamp,
        .rasterizerDiscardEnable = !d->rasterization_enabled,
        .polygonMode = v->key.lines ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL, .lineWidth = 1};
    const VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                     .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
                                                     .alphaToCoverageEnable = d->alpha_to_coverage,
                                                     .alphaToOneEnable = d->alpha_to_one};
    const VkPipelineDepthStencilStateCreateInfo ds = {
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState ba[MFRP_MAX_RTS];
    VkFormat cf[MFRP_MAX_RTS];
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) {
        const struct mfrp_color_desc *c = &d->color[i];
        cf[i] = c->pixel_format ? mvk_format(c->pixel_format)->vk : VK_FORMAT_UNDEFINED;
        /* A target the function does not write keeps its contents. */
        const bool writes = p->stage[1].nir && p->stage[1].info.render_target_mask >> i & 1;
        ba[i] = (VkPipelineColorBlendAttachmentState){
            c->blend != 0,      factor(c->src_rgb),
            factor(c->dst_rgb), (VkBlendOp)c->op_rgb, /* the same numbers */
            factor(c->src_a),   factor(c->dst_a),
            (VkBlendOp)c->op_a, writes ? write_mask(c->write_mask) : 0};
        if (c->pixel_format == MVK_XR) {
            ba[i].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            if (c->dst_rgb > 7) ba[i].dstColorBlendFactor = c->dst_rgb == 8 ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
        }
    }
    const VkPipelineColorBlendStateCreateInfo bs = {
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .flags = v->set[1].layout.color_reads
                     ? VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT
                     : 0,
        .attachmentCount = MFRP_MAX_RTS, .pAttachments = ba};
    static const VkDynamicState dynamic[] = {
        VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
        VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_DEPTH_BOUNDS,
        VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
        VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_CULL_MODE,
        VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
        VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_OP,
        VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
        VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
        /* last: only with vertex buffers */
        VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
    const VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                 .dynamicStateCount =
                                                     sizeof dynamic / sizeof *dynamic - (bindings ? 0 : 1),
                                                 .pDynamicStates = dynamic};
    const VkPipelineRenderingCreateInfo rc = {
        VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = MFRP_MAX_RTS,
        .pColorAttachmentFormats = cf,
        .depthAttachmentFormat = d->depth_format ? mvk_format(d->depth_format)->vk : VK_FORMAT_UNDEFINED,
        .stencilAttachmentFormat =
            d->stencil_format ? mvk_format(d->stencil_format)->vk : VK_FORMAT_UNDEFINED};
    const VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                             &rc,
                                             .stageCount = count,
                                             .pStages = st,
                                             .pVertexInputState = &vi,
                                             .pInputAssemblyState = &ia,
                                             .pViewportState = &vp,
                                             .pRasterizationState = &rs,
                                             .pMultisampleState = &ms,
                                             .pDepthStencilState = &ds,
                                             .pColorBlendState = &bs,
                                             .pDynamicState = &dy,
                                             .layout = v->layout};
    MVK_TRY(vk.CreateGraphicsPipelines(gpu.dev, mvk_cache(), 1, &gi, NULL, &v->pipeline), err, err_size);
    mvk_cache_changed();
    return true;
}
/* Under the lock: the variant for the key, a new one in the state MVK_QUEUED if there is none. NULL: no memory. */
static struct mvk_variant *find(struct mfrp_pipeline *p, const struct mvk_variant_key *key) {
    struct mvk_variant *v = p->variants;
    while (v && memcmp(&v->key, key, sizeof *key))
        v = v->next;
    if (v || !(v = calloc(1, sizeof *v))) return v;
    memcpy(&v->key, key, sizeof *key);
    v->owner = p;
    v->next = p->variants;
    p->variants = v;
    return v;
}
/* Compiles a queued variant, unless another thread has begun to. Holds the lock on entry and on return. */
static void compile(struct mvk_variant *v) {
    if (v->state != MVK_QUEUED) return;
    struct mfrp_pipeline *p = v->owner;
    v->state = MVK_BUILDING;
    p->building++;
    /* The same shaders with another format or blending: Turnip has them in its cache once the first is done. */
    unsigned slot;
    for (;;) {
        bool same = false;
        slot = COMPILES;
        for (unsigned i = 0; i < COMPILES; i++) {
            const struct mvk_variant *o = compiler.now[i];
            if (!o) slot = i;
            else same |= o->owner->functions == p->functions && !memcmp(&o->key, &v->key, sizeof v->key);
        }
        if (!same && slot < COMPILES) break;
        pthread_cond_wait(&compiler.built, &compiler.lock);
    }
    compiler.now[slot] = v;
    pthread_mutex_unlock(&compiler.lock);
    nir_shader *nir[2] = {NULL, NULL};
    char why[300] = "";
    const uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    const bool ok = build(p, v, nir, why, sizeof why);
    ralloc_free(nir[0]);
    ralloc_free(nir[1]);
    const uint64_t ms = (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 1000000;
    if (ms >= 100)
        os_log(OS_LOG_DEFAULT, "[malum:vk] %{public}s compiled in %llu ms (%x %x, %x %x, %x %x, %u)%{public}s", p->name,
               ms, v->key.storage[0], v->key.storage[1], v->key.srgb[0], v->key.srgb[1], v->key.xr[0], v->key.xr[1],
               v->key.topology,
               pthread_equal(pthread_self(), compiler.drawing) ? ", the drawing thread waited" : "");
    pthread_mutex_lock(&compiler.lock);
    compiler.now[slot] = NULL;
    if (!ok) v->why = strdup(why);
    v->state = ok ? MVK_READY : MVK_FAILED;
    p->building--;
    pthread_cond_broadcast(&compiler.built);
}
static void work(void *variant) {
    struct mvk_variant *v = variant;
    pthread_mutex_lock(&compiler.lock);
    compile(v);
    v->owner->building--; /* the queue's own reference */
    pthread_cond_broadcast(&compiler.built);
    pthread_mutex_unlock(&compiler.lock);
}
static void start_workers(void) {
    dispatch_queue_attr_t a =
        dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
    for (unsigned i = 0; i < WORKERS; i++)
        compiler.worker[i] = dispatch_queue_create("com.malum.MalumV3DMetal.compiler", a);
}
/* under the lock */
static void enqueue(struct mvk_variant *v) {
    if (v->state != MVK_QUEUED || v->sent) return;
    pthread_once(&compiler.once, start_workers);
    v->sent = true;
    v->owner->building++;
    dispatch_async_f(compiler.worker[compiler.next++ % WORKERS], v, work);
}
/* The variant nearly every draw needs. CoreAnimation makes its specialised pipelines on a thread of their own, and
 * draws with a general one until they are returned: there, compile it now. The thread that draws does not wait. */
static void compile_first(struct mfrp_pipeline *p) {
    struct mvk_variant_key key;
    memset(&key, 0, sizeof key);
    key.topology = 2;
    pthread_t drawing = compiler.drawing;
    pthread_mutex_lock(&compiler.lock);
    struct mvk_variant *v = find(p, &key);
    if (v && drawing && !pthread_equal(drawing, pthread_self()))
        compile(v);
    else if (v)
        enqueue(v);
    pthread_mutex_unlock(&compiler.lock);
}
static int answer(const struct mfrp_pipeline *p, const struct mvk_variant *v, char *err, size_t err_size) {
    if (!v || v->state == MVK_FAILED)
        return mvk_fail(err, err_size, "%s: %s", p->name, v && v->why ? v->why : "no memory"), -1;
    return v->state == MVK_READY;
}
const struct mvk_variant *mvk_variant_get(struct mfrp_pipeline *p, const struct mvk_variant_key *key,
                                          char *err, size_t err_size) {
    compiler.drawing = pthread_self();
    pthread_mutex_lock(&compiler.lock);
    struct mvk_variant *v = find(p, key);
    if (v) compile(v);
    while (v && v->state == MVK_BUILDING)
        pthread_cond_wait(&compiler.built, &compiler.lock);
    const int r = answer(p, v, err, err_size);
    pthread_mutex_unlock(&compiler.lock);
    return r > 0 ? v : NULL;
}
/* --- questions the plug-in asks ------------------------------------------ */
int mfrp_pipeline_writes_memory(const struct mfrp_pipeline *p) {
    return p->stage[0].nir->info.writes_memory || (p->stage[1].nir && p->stage[1].nir->info.writes_memory);
}
static int indirect(const struct mf_air_indirect *e, unsigned count, unsigned i, unsigned *slot,
                    unsigned *buffer, unsigned *id) {
    if (i >= count) return 0;
    e += i;
    *slot = e->slot;
    *buffer = e->buffer;
    *id = e->id;
    return 1;
}
int mfrp_pipeline_indirect(const struct mfrp_pipeline *p, unsigned stage, unsigned i, unsigned *slot,
                           unsigned *buffer, unsigned *id) {
    if (stage > 1 || !p->stage[stage].nir) return 0;
    const struct mf_air_info *info = &p->stage[stage].info;
    return indirect(info->indirect, info->indirect_count, i, slot, buffer, id);
}
int mfrp_pipeline_indirect_texture(const struct mfrp_pipeline *p, unsigned stage, unsigned i, unsigned *slot,
                                   unsigned *buffer, unsigned *id) {
    if (stage > 1 || !p->stage[stage].nir) return 0;
    const struct mf_air_info *info = &p->stage[stage].info;
    return indirect(info->indirect_texture, info->indirect_texture_count, i, slot, buffer, id);
}
