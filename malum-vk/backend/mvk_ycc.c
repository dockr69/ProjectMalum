/* Video: Y'CbCr in two planes (Metal's formats 500, 502, 503, and 505 with 10 bits), which decoders write and
 * QuartzCore draws. Apple's GPUs convert each texel first - its own Y', the chroma interpolated at its centre - and
 * filter the RGB (mfws.c fetch_ycc2p). So a kernel makes an RGB image of the picture, and functions sample that. */
#include "mvk.h"
#include "vk_internal_exts.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"

enum { GROUP = 8 };
struct constants {
    uint32_t luma[4], chroma[4]; /* first byte, bytes per row, width, height */
    float rgb[12];               /* from codes, not from 0 .. 1 */
};
static struct {
    pthread_mutex_t lock;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkPipeline pipeline[2]; /* 8 bits, 10 bits */
} made = {.lock = PTHREAD_MUTEX_INITIALIZER};

bool mvk_ycc(const struct mfcs_texture *t) {
    return t->pixel_format == 500 || t->pixel_format == 502 || t->pixel_format == 503 || t->pixel_format == 505;
}
/* 'n' codes from the byte 'at' on, which are in one word */
static nir_def *codes(nir_builder *b, nir_def *memory, nir_def *at, unsigned n, bool ten) {
    nir_def *word = nir_load_ssbo(b, 1, 32, memory, nir_iand_imm(b, at, ~3u), .align_mul = 4);
    word = nir_ushr(b, word, nir_ishl_imm(b, nir_iand_imm(b, at, 3), 3));
    nir_def *c[2];
    for (unsigned i = 0; i < n; i++)
        c[i] = nir_u2f32(b, nir_iand_imm(b, nir_ushr_imm(b, word, ten ? 16 * i + 6 : 8 * i), ten ? 1023 : 255));
    return nir_vec(b, c, n);
}
/* Plain instructions: the drivers do not lower the larger ones in a shader that comes as NIR */
static nir_def *mix(nir_builder *b, nir_def *from, nir_def *to, nir_def *part) {
    return nir_fadd(b, from, nir_fmul(b, nir_fsub(b, to, from), part));
}
static nir_def *channel_of(nir_builder *b, nir_def *row, nir_def *y, nir_def *c) {
    nir_def *sum = nir_fadd(b, nir_fmul(b, nir_channel(b, row, 0), y), nir_channel(b, row, 3));
    for (unsigned i = 0; i < 2; i++)
        sum = nir_fadd(b, sum, nir_fmul(b, nir_channel(b, row, 1 + i), nir_channel(b, c, i)));
    return nir_fmin(b, nir_fmax(b, sum, nir_imm_float(b, 0)), nir_imm_float(b, 1));
}
static nir_shader *kernel(bool ten) {
    nir_builder builder = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, air_vk_nir_options(gpu.dev),
                                                         ten ? "video, 10 bits" : "video"),
                *b = &builder;
    b->shader->info.workgroup_size[0] = b->shader->info.workgroup_size[1] = GROUP;
    b->shader->info.workgroup_size[2] = 1;
    nir_def *index = nir_vulkan_resource_index(b, 3, 32, nir_imm_int(b, 0), .desc_set = 0, .binding = 0,
                                               .desc_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    nir_def *memory = nir_trim_vector(
        b, nir_load_vulkan_descriptor(b, 3, 32, index, .desc_type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), 2);
    nir_variable *out = nir_variable_create(b->shader, nir_var_image,
                                            glsl_image_type(GLSL_SAMPLER_DIM_2D, false, GLSL_TYPE_FLOAT), "rgb");
    out->data.descriptor_set = 0;
    out->data.binding = 1;
    out->data.image.format = ten ? PIPE_FORMAT_R16G16B16A16_FLOAT : PIPE_FORMAT_R8G8B8A8_UNORM;
    /* Lavapipe does not add .base */
#define CONSTANT(n, field)                                                                                   \
    nir_load_push_constant(b, n, 32, nir_imm_int(b, offsetof(struct constants, field)), .base = 0,            \
                           .range = sizeof(struct constants))
    nir_def *luma = CONSTANT(4, luma), *chroma = CONSTANT(4, chroma);
    nir_def *at = nir_trim_vector(b, nir_load_global_invocation_id(b, 32), 2);
    /* groups reach past the picture: what they read is in it, what they write there is nowhere */
    nir_def *p = nir_umin(b, at, nir_iadd_imm(b, nir_channels(b, luma, 12), -1));
    nir_def *row = nir_iadd(b, nir_channel(b, luma, 0), nir_imul(b, nir_channel(b, p, 1), nir_channel(b, luma, 1)));
    nir_def *y = codes(b, memory, nir_iadd(b, row, nir_ishl_imm(b, nir_channel(b, p, 0), ten)), 1, ten);

    nir_def *size = nir_channels(b, chroma, 12);
    nir_def *c = nir_fmul(b, nir_fadd_imm(b, nir_u2f32(b, p), 0.5),
                          nir_fdiv(b, nir_u2f32(b, size), nir_u2f32(b, nir_channels(b, luma, 12))));
    c = nir_fadd_imm(b, c, -0.5);
    nir_def *first = nir_ffloor(b, c), *part = nir_fsub(b, c, first), *corner[2], *sample[2][2];
    for (unsigned i = 0; i < 2; i++)
        corner[i] = nir_imin(b, nir_imax_imm(b, nir_iadd_imm(b, nir_f2i32(b, first), i), 0), nir_iadd_imm(b, size, -1));
    for (unsigned j = 0; j < 2; j++)
        for (unsigned i = 0; i < 2; i++) {
            nir_def *to = nir_imul(b, nir_channel(b, corner[j], 1), nir_channel(b, chroma, 1));
            to = nir_iadd(b, to, nir_ishl_imm(b, nir_channel(b, corner[i], 0), ten ? 2 : 1));
            sample[j][i] = codes(b, memory, nir_iadd(b, to, nir_channel(b, chroma, 0)), 2, ten);
        }
    nir_def *x = nir_channel(b, part, 0);
    c = mix(b, mix(b, sample[0][0], sample[0][1], x), mix(b, sample[1][0], sample[1][1], x),
            nir_channel(b, part, 1));

    nir_def *r = channel_of(b, CONSTANT(4, rgb[0]), y, c), *g = channel_of(b, CONSTANT(4, rgb[4]), y, c),
            *l = channel_of(b, CONSTANT(4, rgb[8]), y, c);
#undef CONSTANT
    nir_def *zero = nir_imm_int(b, 0);
    nir_image_deref_store(b, &nir_build_deref_var(b, out)->def, nir_vec4(b, nir_channel(b, at, 0), nir_channel(b, at, 1), zero, zero),
                          zero, nir_vec4(b, r, g, l, nir_imm_float(b, 1)), zero, .image_dim = GLSL_SAMPLER_DIM_2D,
                          .format = out->data.image.format, .access = ACCESS_NON_READABLE,
                          .src_type = nir_type_float32);
    nir_shader_gather_info(b->shader, nir_shader_get_entrypoint(b->shader));
    return b->shader;
}
static bool layouts(void) {
    const VkDescriptorSetLayoutBinding b[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    const VkDescriptorSetLayoutCreateInfo dc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2,
                                                .pBindings = b};
    if (!made.dsl && vk.CreateDescriptorSetLayout(gpu.dev, &dc, NULL, &made.dsl) != VK_SUCCESS)
        return made.dsl = VK_NULL_HANDLE, false;
    const VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(struct constants)};
    const VkPipelineLayoutCreateInfo lc = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                           .pSetLayouts = &made.dsl, .pushConstantRangeCount = 1,
                                           .pPushConstantRanges = &range};
    if (!made.layout && vk.CreatePipelineLayout(gpu.dev, &lc, NULL, &made.layout) != VK_SUCCESS)
        return made.layout = VK_NULL_HANDLE, false;
    return true;
}
/* They live as long as the process. */
static VkPipeline pipeline(bool ten) {
    pthread_mutex_lock(&made.lock);
    if (!made.pipeline[ten] && layouts()) {
        nir_shader *s = kernel(ten);
        const VkPipelineShaderStageNirCreateInfoMESA nc = {
            VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, NULL, s};
        const VkComputePipelineCreateInfo ci = {
            VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &nc, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                      VK_NULL_HANDLE, "main", NULL},
            .layout = made.layout};
        if (vk.CreateComputePipelines(gpu.dev, mvk_cache(), 1, &ci, NULL, &made.pipeline[ten]) == VK_SUCCESS)
            mvk_cache_changed();
        else
            made.pipeline[ten] = VK_NULL_HANDLE;
        ralloc_free(s);
    }
    const VkPipeline p = made.pipeline[ten];
    pthread_mutex_unlock(&made.lock);
    return p;
}
/* Rows of whole codes, all of them in the buffer */
static bool inside(uint64_t first, uint64_t pitch, uint32_t width, uint32_t height, unsigned bytes, unsigned align,
                   uint64_t size) {
    return width && height && pitch >= (uint64_t)width * bytes && !(first % align) && !(pitch % align) &&
           first + pitch * (height - 1) + (uint64_t)width * bytes <= size;
}
struct mvk_image *mvk_ycc_image(struct mvk_images *list, struct mvk_use *u, VkCommandBuffer copy,
                                const struct mfcs_texture *t, const struct mvk_bo *bo, VkImageUsageFlags usage,
                                char *err, size_t err_size) {
#define FAIL(...) return mvk_fail(err, err_size, __VA_ARGS__), NULL
    const struct mfcs_chroma *c = &t->chroma;
    const bool ten = t->pixel_format == 505;
    const unsigned bytes = ten ? 2 : 1;
    uint64_t base;
    if (usage != VK_IMAGE_USAGE_SAMPLED_BIT) FAIL("video (pixel format %u) can only be read", t->pixel_format);
    if (t->kind != MFCS_TEX_2D || t->levels > 1 || t->layers > 1) FAIL("video with levels or layers");
    if (!mvk_bo_at(bo, t->va, &base)) FAIL("video of %u x %u: not at its address", t->width, t->height);
    const uint64_t luma = base + t->offset, chroma = base + c->offset;
    if (t->width > 16384 || t->height > 16384 || c->width > t->width || c->height > t->height || chroma > UINT32_MAX ||
        luma > UINT32_MAX || !inside(luma, t->pitch, t->width, t->height, bytes, bytes, bo->size) ||
        !inside(chroma, c->pitch, c->width, c->height, 2 * bytes, 2 * bytes, bo->size))
        FAIL("video of %u x %u, format %u, with %u x %u chroma samples: not in its memory", t->width, t->height,
             t->pixel_format, c->width, c->height);
    const VkPipeline p = pipeline(ten);
    const VkDescriptorSet set = p ? mvk_set_get(u, made.dsl) : VK_NULL_HANDLE;
    struct mvk_object *o = set ? mvk_use_object(u) : NULL;
    struct mvk_image *i = calloc(1, sizeof *i);
    const struct mvk_format *f = mvk_format(ten ? 115 : 70);
    const VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                  .imageType = VK_IMAGE_TYPE_2D,
                                  .format = f->vk,
                                  .extent = {t->width, t->height, 1},
                                  .mipLevels = 1,
                                  .arrayLayers = 1,
                                  .samples = VK_SAMPLE_COUNT_1_BIT,
                                  .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT};
    VkImageView view = VK_NULL_HANDLE;
    if (o && i && mvk_image_make(&ci, f->aspect, copy, o)) {
        *i = (struct mvk_image){NULL, *t, f, ci.usage, o->image, bo->buffer, base, false, false};
        view = mvk_image_view(u, i, MF_AIR_TEX_2D, 0);
    }
    if (!view) {
        free(i);
        FAIL("no memory for a video of %u x %u", t->width, t->height);
    }
    i->usage = usage; /* nobody else writes it */
    i->next = list->first;
    list->first = i;

    mvk_batch_buffer_read(bo);
    mvk_use_range(u, bo->buffer, luma, luma + (uint64_t)t->pitch * t->height, false);
    mvk_use_range(u, bo->buffer, chroma, chroma + (uint64_t)c->pitch * c->height, false);
    struct constants k = {{(uint32_t)luma, t->pitch, t->width, t->height}, {(uint32_t)chroma, c->pitch, c->width, c->height}, {0}};
    for (unsigned n = 0; n < 12; n++) /* the video range of 10 bits is four times that of 8 */
        k.rgb[n] = n % 4 == 3 ? c->rgb[n] : c->rgb[n] / (ten ? 1020.f : 255.f);
    const VkDescriptorBufferInfo from = {bo->buffer, 0, VK_WHOLE_SIZE};
    const VkDescriptorImageInfo to = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL};
    const VkWriteDescriptorSet w[] = {
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &from, NULL},
        {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &to, NULL, NULL}};
    vk.UpdateDescriptorSets(gpu.dev, 2, w, 0, NULL);
    vk.CmdBindPipeline(copy, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vk.CmdBindDescriptorSets(copy, VK_PIPELINE_BIND_POINT_COMPUTE, made.layout, 0, 1, &set, 0, NULL);
    vk.CmdPushConstants(copy, made.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof k, &k);
    vk.CmdDispatch(copy, (t->width + GROUP - 1) / GROUP, (t->height + GROUP - 1) / GROUP, 1);
    return i;
#undef FAIL
}
