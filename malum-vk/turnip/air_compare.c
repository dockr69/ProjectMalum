/* Runs the vertex, fragment and compute functions of a system shader library on the CPU, through the same translation Turnip gets
 * (air2nir.c, air_vk.c), and compares the pixels with Apple's Metal on the same input. This tests everything above
 * Turnip's compiler; only an A690 can test what is below it.
 *
 * Usage: air_compare [-v] [-s] [-p I/N] LIBRARY.metallib AIRDIR [FUNCTION...]     Exit status 1 if any picture differs.
 * -s: constant buffers as storage buffers. -p: only every Nth function, from the Ith on. */
#include "air_compare_vk.h"
#include <dirent.h>
#include <math.h>

bool verbose;
uint32_t storage;

static nir_shader *vertex(nir_shader *fs) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, fs->options, "vertex");
    nir_def *id = nir_load_vertex_id(&b);
    nir_def *u = nir_bcsel(&b, nir_ieq_imm(&b, id, 1), nir_imm_float(&b, 2), nir_imm_float(&b, 0));
    nir_def *v = nir_bcsel(&b, nir_ieq_imm(&b, id, 2), nir_imm_float(&b, 2), nir_imm_float(&b, 0));
    nir_variable *o = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "position");
    o->data.location = VARYING_SLOT_POS;
    nir_store_var(&b, o,
                  nir_vec4(&b, nir_fadd_imm(&b, nir_fmul_imm(&b, u, 2), -1),
                           nir_fadd_imm(&b, nir_fmul_imm(&b, v, 2), -1), nir_imm_float(&b, 0.5),
                           nir_imm_float(&b, 1)),
                  0xf);
    nir_foreach_variable_with_modes(in, fs, nir_var_shader_in) {
        if (in->data.location < VARYING_SLOT_VAR0) continue;
        nir_variable *w = nir_variable_create(b.shader, nir_var_shader_out, in->type, in->name);
        w->data.location = in->data.location;
        w->data.interpolation = in->data.interpolation;
        nir_def *c[4];
        const unsigned n = glsl_get_vector_elements(in->type);
        for (unsigned k = 0; k < n; k++) {
            float base, du, dv;
            cmp_varying(in->data.location - VARYING_SLOT_VAR0, k, &base, &du, &dv);
            c[k] = nir_fadd_imm(&b, nir_fadd(&b, nir_fmul_imm(&b, u, du), nir_fmul_imm(&b, v, dv)), base);
            c[k] = nir_f2fN(&b, c[k], glsl_get_bit_size(in->type));
        }
        nir_store_var(&b, w, nir_vec(&b, c, n), BITFIELD_MASK(n));
    }
    nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
    return b.shader;
}
/* The counterpart of show_function */
static nir_shader *show(const struct cmp_case *c, nir_shader *vs) {
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, vs->options, "show");
    nir_def *v[4 * CMP_TARGETS];
    unsigned n[CMP_VARYINGS] = {0};
    for (unsigned i = 0; i < ARRAY_SIZE(v); i++)
        v[i] = nir_imm_float(&b, 2);
    nir_def *pos = nir_load_frag_coord(&b);
    v[4 * CMP_TARGETS - 4] = nir_channel(&b, pos, 2);
    v[4 * CMP_TARGETS - 3] = nir_channel(&b, pos, 3);
    for (unsigned i = 0; i < c->varyings;
         i++) /* the declared types: an output nobody writes has no variable */
        n[i] = cmp_components(c->varying[i]);
    nir_foreach_variable_with_modes(o, vs, nir_var_shader_out) {
        if (o->data.location < VARYING_SLOT_VAR0) continue;
        nir_variable *in = nir_variable_create(b.shader, nir_var_shader_in, o->type, o->name);
        in->data.location = o->data.location;
        in->data.interpolation = o->data.interpolation;
        nir_def *x = nir_f2f32(&b, nir_load_var(&b, in));
        for (unsigned k = 0; k < x->num_components; k++) {
            const int at = cmp_place(c, n, o->data.location - VARYING_SLOT_VAR0, k);
            if (at >= 0) v[at] = nir_channel(&b, x, k);
        }
    }
    for (unsigned i = 0; i < CMP_TARGETS; i++) {
        nir_variable *o = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "target");
        o->data.location = FRAG_RESULT_DATA0 + i;
        nir_store_var(&b, o, nir_vec(&b, v + 4 * i, 4), 0xf);
    }
    nir_shader_gather_info(b.shader, nir_shader_get_entrypoint(b.shader));
    return b.shader;
}
/* Lavapipe's vertex stage mixes 16- and 32-bit masks in control flow, which LLVM's AArch64 back end cannot compile.
 * Only here: 16-bit arithmetic of vertex functions is done in 32 bits. Turnip gets the function as it is. */
static unsigned widen(const nir_instr *in, void *data) {
    (void)data;
    if (in->type == nir_instr_type_phi) return nir_instr_as_phi(in)->def.bit_size == 16 ? 32 : 0;
    if (in->type != nir_instr_type_alu) return 0;
    const nir_alu_instr *a = nir_instr_as_alu(in);
    if (nir_op_infos[a->op].is_conversion || nir_op_is_vec_or_mov(a->op)) return 0;
    return a->def.bit_size == 16 || nir_src_bit_size(a->src[nir_op_infos[a->op].num_inputs - 1].src) == 16
               ? 32
               : 0;
}
static bool vulkan(struct cmp_case *c, nir_shader *own, const struct mf_air_info *info, float *out) {
    D(vkCreateDescriptorSetLayout);
    D(vkCreatePipelineLayout);
    D(vkCreateGraphicsPipelines);
    D(vkCreateDescriptorPool);
    D(vkAllocateDescriptorSets);
    D(vkUpdateDescriptorSets);
    D(vkAllocateCommandBuffers);
    D(vkBeginCommandBuffer);
    D(vkCmdBeginRendering);
    D(vkCmdBindPipeline);
    D(vkCmdBindDescriptorSets);
    D(vkCmdDraw);
    D(vkCmdEndRendering);
    D(vkEndCommandBuffer);
    D(vkQueueSubmit);
    D(vkQueueWaitIdle);
    D(vkCopyImageToMemoryEXT);
    D(vkCmdBindVertexBuffers);
    nir_shader *other = c->vertex ? show(c, own) : vertex(own);
    if (c->vertex) {
        NIR_PASS(_, own, nir_lower_vars_to_ssa);
        NIR_PASS(_, own, nir_lower_bit_size, widen, NULL);
    }
    VkVertexInputAttributeDescription ad[CMP_ATTRIBUTES];
    uint32_t na = 0;
    if (c->vertex) nir_foreach_variable_with_modes(v, own, nir_var_shader_in) {
            const uint32_t at = v->data.location - VERT_ATTRIB_GENERIC0;
            static const VkFormat f[5] = {0, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT,
                                          VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
            ad[na++] =
                (VkVertexInputAttributeDescription){at, 0, f[glsl_get_vector_elements(v->type)], at * 16};
        }
    struct air_vk_layout l;
    if (!air_vk_lower(own, 0, 1, storage, &l)) {
        snprintf(c->why, sizeof c->why, "%s", l.unsupported);
        return false;
    }
    struct img rt[CMP_TARGETS];
    static float px[CMP_SIZE * CMP_SIZE * 4];
    VkFormat cf[CMP_TARGETS];
    for (unsigned i = 0; i < CMP_TARGETS; i++) {
        const unsigned nc = target_components(c, i);
        cf[i] = nc == 1   ? VK_FORMAT_R32_SFLOAT
                : nc == 2 ? VK_FORMAT_R32G32_SFLOAT
                          : VK_FORMAT_R32G32B32A32_SFLOAT;
        for (unsigned y = 0; y < CMP_SIZE; y++)
            for (unsigned x = 0; x < CMP_SIZE; x++)
                for (unsigned k = 0; k < nc; k++)
                    px[(y * CMP_SIZE + x) * nc + k] = cmp_target(i, x, y, k);
        rt[i] = image(MF_AIR_TEX_2D, cf[i], CMP_SIZE, 1,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT, px);
    }
    VkDescriptorSetLayoutBinding bi[AIR_VK_BINDINGS];
    const uint32_t n =
        air_vk_bindings(&l, c->vertex ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT, bi);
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
    MUST(vkCreatePipelineLayout(dev,
                                &(VkPipelineLayoutCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                              .setLayoutCount = 1, .pSetLayouts = &dl},
                                NULL, &pl));
    VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 32},
                                    {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 64},
                                    {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 32},
                                    {VK_DESCRIPTOR_TYPE_SAMPLER, 32},
                                    {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 8}};
    MUST(vkCreateDescriptorPool(dev,
                                &(VkDescriptorPoolCreateInfo){VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                              .maxSets = 1, .poolSizeCount = 5,
                                                              .pPoolSizes = sizes},
                                NULL, &dp));
    MUST(vkAllocateDescriptorSets(
        dev, &(VkDescriptorSetAllocateInfo){VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, dp, 1, &dl},
        &ds));
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t b =
            bi[i].binding < AIR_VK_SHADOW ? bi[i].binding : bi[i].binding - AIR_VK_SHADOW + AIR_VK_SAMPLER;
        VkDescriptorImageInfo ii = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
        VkDescriptorBufferInfo bu = {VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
        if (b < AIR_VK_TEXTURE)
            bu.buffer = buffer(c->buffer[b & 31], NULL);
        else if (b < AIR_VK_SAMPLER)
            ii.imageView = texture(b - AIR_VK_TEXTURE, info->texture_dim[b - AIR_VK_TEXTURE]);
        else if (b < AIR_VK_IMAGE)
            ii.sampler =
                sampler(b < AIR_VK_SAMPLER + MF_AIR_INLINE_SAMPLER_BASE
                            ? 0
                            : info->inline_sampler_bits[b - AIR_VK_SAMPLER - MF_AIR_INLINE_SAMPLER_BASE]);
        else if (b < AIR_VK_COLOR) {
            snprintf(c->why, sizeof c->why, "writes an image");
            return false;
        } else
            ii.imageView = rt[b - AIR_VK_COLOR].v;
        VkWriteDescriptorSet w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                  NULL,
                                  ds,
                                  bi[i].binding,
                                  0,
                                  1,
                                  bi[i].descriptorType,
                                  &ii,
                                  &bu,
                                  NULL};
        vkUpdateDescriptorSets(dev, 1, &w, 0, NULL);
    }
    VkPipelineShaderStageNirCreateInfoMESA nc[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, NULL, c->vertex ? own : other},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, NULL, c->vertex ? other : own}};
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &nc[0], 0,
                                              VK_SHADER_STAGE_VERTEX_BIT, VK_NULL_HANDLE, "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &nc[1], 0,
                                              VK_SHADER_STAGE_FRAGMENT_BIT, VK_NULL_HANDLE, "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        NULL,
        0,
        na > 0,
        &(VkVertexInputBindingDescription){0, CMP_ATTRIBUTES * 16, VK_VERTEX_INPUT_RATE_VERTEX},
        na,
        ad};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    /* Metal's y points up in clip space, Vulkan's down: a viewport of negative height for Metal's positions */
    const VkViewport vp = {0, c->vertex ? CMP_SIZE : 0, CMP_SIZE, c->vertex ? -CMP_SIZE : CMP_SIZE, 0, 1};
    const VkRect2D area = {{0, 0}, {CMP_SIZE, CMP_SIZE}};
    VkPipelineViewportStateCreateInfo vs_ = {
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, &vp, 1, &area};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba[CMP_TARGETS];
    VkRenderingAttachmentInfo at[CMP_TARGETS];
    for (int i = 0; i < CMP_TARGETS; i++) {
        /* A target the function does not write keeps its contents, as it does in Metal. */
        ba[i] = (VkPipelineColorBlendAttachmentState){.colorWriteMask = c->targets >> i & 1 ? 0xf : 0};
        at[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = rt[i].v,
                                            .imageLayout = VK_IMAGE_LAYOUT_GENERAL,
                                            .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                            .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    }
    VkPipelineColorBlendStateCreateInfo bs = {
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = CMP_TARGETS,
        .pAttachments = ba,
        .flags = l.color_reads
                     ? VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT
                     : 0};
    VkPipelineRenderingCreateInfo rc = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = CMP_TARGETS, .pColorAttachmentFormats = cf};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       &rc,
                                       .stageCount = 2,
                                       .pStages = st,
                                       .pVertexInputState = &vi,
                                       .pInputAssemblyState = &ia,
                                       .pViewportState = &vs_,
                                       .pRasterizationState = &rs,
                                       .pMultisampleState = &ms,
                                       .pColorBlendState = &bs,
                                       .layout = pl};
    MUST(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &p));
    ralloc_free(other);
    VkCommandBuffer cb;
    MUST(vkAllocateCommandBuffers(
        dev, &(VkCommandBufferAllocateInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, 0, 1},
        &cb));
    MUST(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}));
    vkCmdBeginRendering(cb, &(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = area,
                                               .layerCount = 1, .colorAttachmentCount = CMP_TARGETS,
                                               .pColorAttachments = at});
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, 0, NULL);
    if (na) {
        static uint8_t data[CMP_BUF];
        memcpy(data, c->vertices, CMP_VERTICES * CMP_ATTRIBUTES * 16);
        vkCmdBindVertexBuffers(cb, 0, 1, (VkBuffer[]){buffer(data, NULL)}, (VkDeviceSize[]){0});
    }
    vkCmdDraw(cb, c->vertex ? CMP_VERTICES : 3, c->vertex ? 2 : 1, 0, 0);
    vkCmdEndRendering(cb);
    MUST(vkEndCommandBuffer(cb));
    MUST(vkQueueSubmit(
        queue, 1,
        &(VkSubmitInfo){VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb},
        VK_NULL_HANDLE));
    MUST(vkQueueWaitIdle(queue));
    for (unsigned i = 0; i < CMP_TARGETS; i++) {
        VkImageToMemoryCopyEXT r = {VK_STRUCTURE_TYPE_IMAGE_TO_MEMORY_COPY_EXT,
                                    NULL,
                                    out + i * CMP_SIZE * CMP_SIZE * 4,
                                    0,
                                    0,
                                    {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    {0},
                                    {CMP_SIZE, CMP_SIZE, 1}};
        MUST(vkCopyImageToMemoryEXT(
            dev, &(VkCopyImageToMemoryInfoEXT){VK_STRUCTURE_TYPE_COPY_IMAGE_TO_MEMORY_INFO_EXT, NULL, 0,
                                               rt[i].i, VK_IMAGE_LAYOUT_GENERAL, 1, &r}));
    }
    return true;
}
static enum outcome one(const char *dir, const char *name, uint32_t value, uint32_t *sets, unsigned *count) {
    static float mtl[CMP_TARGETS * CMP_SIZE * CMP_SIZE * 4], vk[CMP_TARGETS * CMP_SIZE * CMP_SIZE * 4];
    static uint8_t data[CMP_SLOTS][CMP_BUF];
    static struct cmp_case c;
    static float vertices[CMP_VERTICES * CMP_ATTRIBUTES * 4];
    char path[2048];
    snprintf(path, sizeof path, "%s/%s.bc", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return SKIPPED;
    fseek(f, 0, SEEK_END);
    const size_t size = ftell(f);
    rewind(f);
    void *bc = malloc(size);
    if (fread(bc, 1, size, f) != size) exit(2);
    fclose(f);
    memset(&c, 0, sizeof c);
    memset(data, 0, sizeof data);
    for (unsigned i = 0; i < CMP_SLOTS; i++)
        c.buffer[i] = data[i];
    c.name = name;
    c.vertices = vertices;
    c.value = value;
    struct mf_air_info info;
    enum outcome r = SKIPPED;
    if (!cmp_metal_constants(&c)) goto out;
    {
        struct mf_air_varyings vary = {0};
        struct mf_air_constants fc = {0};
        for (unsigned i = 0; i < 128; i++)
            if (c.constant_size[i]) mf_air_constant_set(&fc, i, c.constant[i], c.constant_size[i]);
        nir_shader *s = mf_air_to_nir(NULL, bc, size, name, &fc, &vary, &info, c.why, sizeof c.why);
        if (!s) goto out;
        if (info.stage == MESA_SHADER_COMPUTE) {
            *sets = 6; /* each set with an even grid and with an uneven one */
            c.value = value / 2;
            c.uneven = value & 1;
            if (!cmp_metal_constants(&c)) goto out;
            memset(&fc, 0, sizeof fc);
            for (unsigned i = 0; i < 128; i++)
                if (c.constant_size[i]) mf_air_constant_set(&fc, i, c.constant[i], c.constant_size[i]);
            ralloc_free(s);
            s = mf_air_to_nir(NULL, bc, size, name, &fc, &vary, &info, c.why, sizeof c.why);
            if (s) r = compare_kernel(&c, s, &info, value);
            goto out;
        }
        if (info.stage != MESA_SHADER_FRAGMENT && info.stage != MESA_SHADER_VERTEX) {
            ralloc_free(s);
            free(bc);
            return OTHER_STAGE;
        }
        c.vertex = info.stage == MESA_SHADER_VERTEX;
        if (c.vertex) *sets = 12;
        c.varyings = MIN2(vary.count, CMP_VARYINGS);
        for (unsigned i = 0; i < vary.count && i < CMP_VARYINGS; i++)
            snprintf(c.varying[i], sizeof c.varying[i], "%s", vary.names[i]);
        c.textures = info.texture_mask;
        c.samplers = info.sampler_mask;
        c.targets = c.vertex ? (1u << CMP_TARGETS) - 1 : info.render_target_mask;
        memset(c.components, 0, sizeof c.components);
        nir_foreach_variable_with_modes(o, s, nir_var_shader_out) {
            const int i = o->data.location - FRAG_RESULT_DATA0;
            if (c.vertex || i < 0) continue; /* depth, stencil */
            if (i >= CMP_TARGETS || !glsl_type_is_float_16_32(o->type)) {
                snprintf(c.why, sizeof c.why, "target %d of a type not covered", i);
                ralloc_free(s);
                goto out;
            }
            c.components[i] = glsl_get_vector_elements(o->type);
        }
        memcpy(c.texture_dim, info.texture_dim, sizeof c.texture_dim);
        for (unsigned i = 0; i < 16; i++)
            if (c.textures >> i & 1 && (c.texture_dim[i] == 2 || c.texture_dim[i] > 5)) {
                snprintf(c.why, sizeof c.why, "texture type %u", c.texture_dim[i]);
                ralloc_free(s);
                goto out;
            }
        if (!cmp_metal(&c, mtl) || !vulkan(&c, s, &info, vk)) {
            ralloc_free(s);
            goto out;
        }
        ralloc_free(s);
    }
    unsigned bad = 0, changed = 0, first = 0, edge = 0, overflow = 0;
    float worst = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(vk); i++) {
        const unsigned rt = i / (4 * CMP_SIZE * CMP_SIZE), nc = target_components(&c, rt),
                       k = i % (4 * CMP_SIZE * CMP_SIZE);
        if (k >= nc * CMP_SIZE * CMP_SIZE) continue;
        changed += mtl[i] != cmp_target(rt, k / nc % CMP_SIZE, k / nc / CMP_SIZE, k % nc);
        if (isnan(vk[i]) && isnan(mtl[i])) continue;
        /* stroke_arc_instanced_vert passes FLT_MAX on: Lavapipe's interpolation overflows, Metal's does not. */
        if (c.vertex && fabsf(mtl[i]) > 1e30f && !isfinite(vk[i])) {
            overflow++;
            continue;
        }
        if (vk[i] == mtl[i]) continue;
        /* A vertex function's triangles have edges, where the two rasterisers may disagree: up to
         * 5% of what is drawn, or two pixels of 16 values each. */
        const float before = cmp_target(rt, k / nc % CMP_SIZE, k / nc / CMP_SIZE, k % nc);
        if (c.vertex && (vk[i] == before) != (mtl[i] == before)) {
            edge++;
            continue;
        }
        const float d = fabsf(vk[i] - mtl[i]);
        if (d <= 0.01f + 0.01f * fabsf(mtl[i])) {
            worst = MAX2(worst, d);
            continue;
        }
        if (!bad++) first = i;
        worst = isnan(d) ? INFINITY : MAX2(worst, d);
    }
    r = bad || edge > MAX2(changed / 20, 32) ? DIFFERENT : changed ? SAME : EMPTY;
    if (!bad && r == DIFFERENT)
        printf("  DIFFERENT  %-40s set %u: %u of %u values are drawn by one side only\n", name, value, edge,
               changed);
    else if (bad) {
        const unsigned rt = first / (4 * CMP_SIZE * CMP_SIZE), nc = target_components(&c, rt),
                       k = first % (4 * CMP_SIZE * CMP_SIZE);
        printf("  DIFFERENT  %-40s set %u: %u of %u values, worst %g; target %u (%u, %u).%c is %g, Metal has "
               "%g\n",
               name, value, bad, changed, worst, rt, k / nc % CMP_SIZE, k / nc / CMP_SIZE, "rgba"[k % nc],
               vk[first], mtl[first]);
    } else if (verbose)
        printf("  same       %-40s set %u: worst %g, %u values drawn, %u overflowed%s\n", name, value, worst,
               changed, overflow, changed ? "" : " (NOTHING DRAWN: no evidence)");
out:
    free(bc);
    count[r]++;
    if (r == SKIPPED) printf("  skipped    %-40s set %u: %s\n", name, value, c.why);
    return r;
}
static int by_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "-v")) verbose = true, argc--, argv++;
    if (argc > 1 && !strcmp(argv[1], "-s")) storage = ~0u, argc--, argv++;
    unsigned part = 0, parts = 1;
    if (argc > 2 && !strcmp(argv[1], "-p")) {
        if (sscanf(argv[2], "%u/%u", &part, &parts) != 2 || !parts) return 2;
        argc -= 2, argv += 2;
    }
    if (argc < 3 || !cmp_metal_open(argv[1])) return 2;
    glsl_type_singleton_init_or_ref();
    vk_open();
    char *names[1024];
    unsigned n = 0, count[OUTCOMES] = {0};
    for (int i = 3; i < argc; i++)
        names[n++] = argv[i];
    DIR *d = n ? NULL : opendir(argv[2]);
    for (struct dirent *e; d && (e = readdir(d)) && n < 1024;) {
        const size_t len = strlen(e->d_name);
        if (len > 3 && !strcmp(e->d_name + len - 3, ".bc")) names[n++] = strndup(e->d_name, len - 3);
    }
    qsort(names, n, sizeof *names, by_name);
    for (unsigned i = part; i < n; i += parts) {
        const unsigned before = count[SAME] + count[DIFFERENT] + count[SKIPPED], empty = count[EMPTY];
        uint32_t sets = 3; /* 12 for a vertex function: its triangles may miss the target */
        for (uint32_t v = 0; v < sets; v++)
            if (one(argv[2], names[i], v, &sets, count) == OTHER_STAGE) break;
        if (count[EMPTY] != empty && count[SAME] + count[DIFFERENT] + count[SKIPPED] == before)
            printf("  no evidence  %-40s nothing drawn with any set\n", names[i]);
    }
    printf("%s: %u same, %u different, %u skipped, %u drew nothing\n", argv[1], count[SAME], count[DIFFERENT],
           count[SKIPPED], count[EMPTY]);
    return count[DIFFERENT] || !count[SAME];
}
