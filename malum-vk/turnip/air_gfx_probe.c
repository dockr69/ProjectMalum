/* Task D4: every function of a directory of extracted AIR modules (tools/metallib.py extract-all) through
 * runtime/air2nir.c, air_vk.c and Turnip, as a graphics or compute pipeline. A vertex function is paired with a
 * constant-colour fragment stage, a fragment function with a vertex stage that writes what it reads. Counts what
 * translates and what Turnip compiles; whether the code computes the right thing takes an A690.
 *
 * Usage: air_gfx_probe [-v] [-4] [-c] [-s] [-p I/N] DIR...   -4: with 4 samples; -c: also with function constants set;
 * -s: all constant buffers as storage buffers; -p: only every Nth function, from the Ith on.    Exit status 1 if Turnip refuses a function that the translator took. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "vk_internal_exts.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "air2nir.h"
#include "air_vk.h"

static VkInstance inst;
static VkPhysicalDevice pd;
static VkDevice dev;
static PFN_vkGetDeviceProcAddr gdpa;
static bool verbose, with_variants;
static uint32_t samples = 1, storage, part, parts = 1;
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance, const char *);
#define I(n) PFN_##n n = (PFN_##n)vk_icdGetInstanceProcAddr(inst, #n)
#define D(n) PFN_##n n = (PFN_##n)gdpa(dev, #n)

/* All that air2nir.c needs from the V3D back end. */
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *d) {
    (void)d;
    return air_vk_nir_options(dev);
}
static bool vk_open(void) {
    I(vkCreateInstance);
    VkApplicationInfo a = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &a};
    if (vkCreateInstance(&ii, NULL, &inst)) return false;
    I(vkEnumeratePhysicalDevices);
    I(vkGetPhysicalDeviceFeatures2);
    I(vkCreateDevice);
    I(vkGetDeviceProcAddr);
    gdpa = vkGetDeviceProcAddr;
    uint32_t n = 1;
    if (vkEnumeratePhysicalDevices(inst, &n, &pd) < 0 || !n) return false;
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pe = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT ro = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT, &pe};
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR lr = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR, &ro};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &lr};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    vkGetPhysicalDeviceFeatures2(pd, &f);
    if (!lr.dynamicRenderingLocalRead || !ro.rasterizationOrderColorAttachmentAccess ||
        !f12.shaderOutputLayer) {
        printf("a needed feature is missing\n");
        return false;
    }
    f.features.robustBufferAccess = 0;
    float p = 1;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                  .pQueuePriorities = &p};
    const char *ext[] = {"VK_KHR_pipeline_executable_properties", "VK_KHR_dynamic_rendering_local_read",
                         "VK_EXT_rasterization_order_attachment_access", "VK_EXT_shader_stencil_export"};
    VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f, 0, 1, &qi, 0, NULL, 4, ext, NULL};
    return vkCreateDevice(pd, &di, NULL, &dev) == VK_SUCCESS;
}

/* The other stage of a pipeline with one Metal function */
static nir_shader *partner(nir_shader *s) {
    if (s->info.stage == MESA_SHADER_VERTEX) {
        nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, s->options, "constant colour");
        nir_variable *o = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "color");
        o->data.location = FRAG_RESULT_DATA0;
        nir_store_var(&b, o, nir_imm_vec4(&b, 1, 0, 1, 1), 0xf);
        return b.shader;
    }
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, s->options, "writes the inputs");
    nir_variable *o = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "position");
    o->data.location = VARYING_SLOT_POS;
    nir_store_var(&b, o, nir_imm_vec4(&b, 0, 0, 0, 1), 0xf);
    nir_def *id = nir_load_vertex_id(&b);
    nir_foreach_variable_with_modes(v, s, nir_var_shader_in) {
        if (v->data.location < VARYING_SLOT_VAR0) continue;
        const struct glsl_type *t = glsl_without_array(v->type);
        if (t != v->type) continue;
        nir_variable *w = nir_variable_create(b.shader, nir_var_shader_out, t, v->name);
        w->data.location = v->data.location;
        w->data.location_frac = v->data.location_frac;
        w->data.interpolation = v->data.interpolation;
        const unsigned nc = glsl_get_components(t);
        nir_def *x = nir_u2uN(&b, id, glsl_get_bit_size(t));
        nir_store_var(&b, w, nir_replicate(&b, x, nc), BITFIELD_MASK(nc));
    }
    return b.shader;
}
static VkFormat io_format(const struct glsl_type *t) {
    switch (glsl_get_base_type(glsl_without_array(t))) {
    case GLSL_TYPE_UINT:
    case GLSL_TYPE_UINT16:
    case GLSL_TYPE_UINT8:
        return VK_FORMAT_R32G32B32A32_UINT;
    case GLSL_TYPE_INT:
    case GLSL_TYPE_INT16:
    case GLSL_TYPE_INT8:
        return VK_FORMAT_R32G32B32A32_SINT;
    default:
        return VK_FORMAT_R16G16B16A16_SFLOAT;
    }
}
struct result {
    VkResult r;
    const char *why;
    unsigned instrs, bindings;
};
static unsigned instructions(VkPipeline p, bool fragment) {
    D(vkGetPipelineExecutablePropertiesKHR);
    D(vkGetPipelineExecutableStatisticsKHR);
    VkPipelineExecutablePropertiesKHR ep[8];
    uint32_t ne = 8;
    for (int i = 0; i < 8; i++)
        ep[i] = (VkPipelineExecutablePropertiesKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR};
    vkGetPipelineExecutablePropertiesKHR(
        dev, &(VkPipelineInfoKHR){VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, NULL, p}, &ne, ep);
    for (uint32_t e = 0; e < ne; e++) {
        if (fragment != !!(ep[e].stages & VK_SHADER_STAGE_FRAGMENT_BIT)) continue;
        VkPipelineExecutableStatisticKHR st[64];
        uint32_t ns = 64;
        for (int i = 0; i < 64; i++)
            st[i] = (VkPipelineExecutableStatisticKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
        vkGetPipelineExecutableStatisticsKHR(
            dev, &(VkPipelineExecutableInfoKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, NULL, p, e},
            &ns, st);
        for (uint32_t i = 0; i < ns; i++)
            if (!strcmp(st[i].name, "Instruction Count")) return st[i].value.u64;
    }
    return 0;
}
/* Consumes neither shader. */
static struct result compile(nir_shader *s) {
    struct result res = {VK_ERROR_UNKNOWN};
    const bool cs = s->info.stage == MESA_SHADER_COMPUTE, fs = s->info.stage == MESA_SHADER_FRAGMENT;
    D(vkCreateDescriptorSetLayout);
    D(vkDestroyDescriptorSetLayout);
    D(vkCreatePipelineLayout);
    D(vkDestroyPipelineLayout);
    D(vkCreateComputePipelines);
    D(vkCreateGraphicsPipelines);
    D(vkDestroyPipeline);
    nir_shader *o = cs ? NULL : partner(s);
    /* What the pipeline must state about the inputs and outputs, before they are lowered */
    VkVertexInputAttributeDescription at[32];
    uint32_t na = 0, ncol = 1;
    VkFormat cf[8] = {VK_FORMAT_R16G16B16A16_SFLOAT};
    bool ds = false;
    if (s->info.stage == MESA_SHADER_VERTEX) nir_foreach_variable_with_modes(v, s, nir_var_shader_in) {
            const uint32_t loc = v->data.location - VERT_ATTRIB_GENERIC0;
            VkFormat f = io_format(v->type);
            at[na++] = (VkVertexInputAttributeDescription){
                loc, 0, f == VK_FORMAT_R16G16B16A16_SFLOAT ? VK_FORMAT_R32G32B32A32_SFLOAT : f, 16 * loc};
        }
    if (fs) nir_foreach_variable_with_modes(v, s, nir_var_shader_out) {
            if (v->data.location < FRAG_RESULT_DATA0) {
                ds = true;
                continue;
            }
            const uint32_t rt = v->data.location - FRAG_RESULT_DATA0;
            for (; ncol <= rt; ncol++)
                cf[ncol] = VK_FORMAT_R16G16B16A16_SFLOAT;
            cf[rt] = io_format(v->type);
        }
    struct air_vk_layout l;
    if (!air_vk_lower(s, 0, samples, storage, &l)) {
        res.why = l.unsupported;
        return res;
    }
    for (; l.color_reads >> ncol; ncol++)
        cf[ncol] = VK_FORMAT_R16G16B16A16_SFLOAT;
    if (o) nir_shader_gather_info(o, nir_shader_get_entrypoint(o));
    VkDescriptorSetLayoutBinding bi[AIR_VK_BINDINGS];
    const VkShaderStageFlagBits stage = cs   ? VK_SHADER_STAGE_COMPUTE_BIT
                                        : fs ? VK_SHADER_STAGE_FRAGMENT_BIT
                                             : VK_SHADER_STAGE_VERTEX_BIT;
    res.bindings = air_vk_bindings(&l, stage, bi);
    VkDescriptorSetLayout dl;
    VkPipelineLayout pl;
    VkPipeline p = VK_NULL_HANDLE;
    VkDescriptorSetLayoutCreateInfo dci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                           .bindingCount = res.bindings, .pBindings = bi};
    if (vkCreateDescriptorSetLayout(dev, &dci, NULL, &dl)) return res;
    VkPipelineLayoutCreateInfo pci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &dl};
    if (vkCreatePipelineLayout(dev, &pci, NULL, &pl)) return res;
    VkPipelineShaderStageNirCreateInfoMESA nc[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, NULL, s},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA, NULL, o}};
    VkPipelineShaderStageCreateInfo st[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &nc[0], 0, stage, VK_NULL_HANDLE, "main"},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &nc[1], 0,
         fs ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT, VK_NULL_HANDLE, "main"}};
    if (cs) {
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                          .flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR,
                                          .stage = st[0], .layout = pl};
        res.r = vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p);
    } else {
        VkVertexInputBindingDescription vb = {0, 512, VK_VERTEX_INPUT_RATE_VERTEX};
        VkPipelineVertexInputStateCreateInfo vi = {
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
            .vertexBindingDescriptionCount = na > 0, .pVertexBindingDescriptions = &vb,
            .vertexAttributeDescriptionCount = na, .pVertexAttributeDescriptions = at};
        VkPipelineInputAssemblyStateCreateInfo ia = {
            VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
            .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                .viewportCount = 1, .scissorCount = 1};
        VkPipelineRasterizationStateCreateInfo rs = {
            VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                   .rasterizationSamples = (VkSampleCountFlagBits)samples};
        VkPipelineDepthStencilStateCreateInfo dss = {
            VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = ds,
            .depthWriteEnable = ds, .depthCompareOp = VK_COMPARE_OP_ALWAYS};
        VkPipelineColorBlendAttachmentState ba[8];
        for (int i = 0; i < 8; i++)
            ba[i] = (VkPipelineColorBlendAttachmentState){.colorWriteMask = 0xf};
        VkPipelineColorBlendStateCreateInfo bs = {
            VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = ncol,
            .pAttachments = ba,
            .flags = l.color_reads
                         ? VK_PIPELINE_COLOR_BLEND_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_BIT_EXT
                         : 0};
        const VkDynamicState dy[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                                .dynamicStateCount = 2, .pDynamicStates = dy};
        VkPipelineRenderingCreateInfo rc = {
            VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = ncol,
            .pColorAttachmentFormats = cf,
            .depthAttachmentFormat = ds ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_UNDEFINED,
            .stencilAttachmentFormat = ds ? VK_FORMAT_D32_SFLOAT_S8_UINT : VK_FORMAT_UNDEFINED};
        VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                           &rc,
                                           .flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR,
                                           .stageCount = 2,
                                           .pStages = st,
                                           .pVertexInputState = &vi,
                                           .pInputAssemblyState = &ia,
                                           .pViewportState = &vp,
                                           .pRasterizationState = &rs,
                                           .pMultisampleState = &ms,
                                           .pDepthStencilState = &dss,
                                           .pColorBlendState = &bs,
                                           .pDynamicState = &dyn,
                                           .layout = pl};
        res.r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &p);
    }
    if (res.r == VK_SUCCESS) res.instrs = instructions(p, fs);
    vkDestroyPipeline(dev, p, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyDescriptorSetLayout(dev, dl, NULL);
    ralloc_free(o);
    return res;
}
static int by_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
struct count {
    unsigned taken, good, fetch, stage[3];
};
/* One function with one set of constants. False when the translator refuses it. */
static bool one(const void *bc, size_t size, const char *name, const struct mf_air_constants *fc,
                const char *what, struct mf_air_info *info, struct count *c) {
    char err[256] = "";
    struct mf_air_varyings v = {0};
    nir_shader *s = mf_air_to_nir(NULL, bc, size, name, fc, &v, info, err, sizeof err);
    if (!s) {
        printf("  not translated  %-44s %s: %s\n", name, what, err);
        return false;
    }
    c->taken++;
    c->stage[info->stage == MESA_SHADER_VERTEX ? 0 : info->stage == MESA_SHADER_FRAGMENT ? 1 : 2]++;
    c->fetch += info->fb_fetch_mask != 0;
    if (verbose) printf("  %s %s\n", name, what);
    const struct result r = compile(s);
    ralloc_free(s);
    if (r.r == VK_SUCCESS && r.instrs) {
        c->good++;
        if (verbose) printf("      %u instructions, %u bindings\n", r.instrs, r.bindings);
    } else
        printf("  TURNIP FAILED   %-44s %s: %s (%d)\n", name, what, r.why ? r.why : "pipeline", r.r);
    return true;
}
static uint32_t next_random(uint32_t *x) {
    *x ^= *x << 13;
    *x ^= *x >> 17;
    return *x ^= *x << 5;
}
/* Every constant the function declares set to 1 alone and with each other one, then 32 fixed random sets of values
 * 0 to 7. Which sets the system asks for is not known here, and some of these it never will. */
static unsigned variants(const void *bc, size_t size, const char *name, const struct mf_air_info *base,
                         struct count *c) {
    unsigned idx[MF_AIR_MAX_FUNCTION_CONSTANTS], n = 0, refused = 0;
    for (unsigned i = 0; i < MF_AIR_MAX_FUNCTION_CONSTANTS; i++)
        if (base->function_constants[i / 64] >> (i % 64) & 1) idx[n++] = i;
    struct mf_air_info info;
    char what[64];
    const uint32_t on = 1;
    for (unsigned i = 0; i < n; i++)
        for (unsigned j = i; j < n; j++) {
            struct mf_air_constants fc = {0};
            mf_air_constant_set(&fc, idx[i], &on, 4);
            mf_air_constant_set(&fc, idx[j], &on, 4);
            snprintf(what, sizeof what, "constants %u, %u", idx[i], idx[j]);
            refused += !one(bc, size, name, &fc, what, &info, c);
        }
    uint32_t seed = 0x690;
    for (unsigned k = 0; n && k < 32; k++) {
        struct mf_air_constants fc = {0};
        for (unsigned i = 0; i < n; i++) {
            const uint32_t v = next_random(&seed) >> 8 & 7;
            if (next_random(&seed) >> 8 & 1) mf_air_constant_set(&fc, idx[i], &v, 4);
        }
        snprintf(what, sizeof what, "random set %u", k);
        refused += !one(bc, size, name, &fc, what, &info, c);
    }
    return refused;
}
static int survey(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) {
        perror(dir);
        return 1;
    }
    char *names[1024];
    unsigned n = 0, refused = 0, special = 0;
    struct count c = {0}, vc = {0};
    for (struct dirent *e; (e = readdir(d)) && n < 1024;) {
        const size_t len = strlen(e->d_name);
        if (len > 3 && !strcmp(e->d_name + len - 3, ".bc")) names[n++] = strndup(e->d_name, len - 3);
    }
    closedir(d);
    qsort(names, n, sizeof *names, by_name);
    for (unsigned i = part; i < n; i += parts) {
        char path[2048];
        snprintf(path, sizeof path, "%s/%s.bc", dir, names[i]);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        const size_t size = ftell(f);
        rewind(f);
        void *bc = malloc(size);
        struct mf_air_info info;
        if (fread(bc, 1, size, f) == size && one(bc, size, names[i], NULL, "defaults", &info, &c) &&
            with_variants && (info.function_constants[0] | info.function_constants[1])) {
            special++;
            refused += variants(bc, size, names[i], &info, &vc);
        }
        fclose(f);
        free(bc);
    }
    printf("%s: %u functions, %u translated (%u vertex, %u fragment, %u compute; %u read the framebuffer), "
           "%u compiled by Turnip\n",
           dir, n, c.taken, c.stage[0], c.stage[1], c.stage[2], c.fetch, c.good);
    if (with_variants)
        printf("    %u functions have constants: %u variants translated, %u refused by the translator, "
               "%u compiled by Turnip\n",
               special, vc.taken, refused, vc.good);
    return c.good != c.taken || vc.good != vc.taken || !n;
}
/* Which descriptor a constant buffer gets: by slot, one read each at 'off', or at run time for off < 0 */
static bool descriptor_types(void) {
    const struct {
        int64_t off;
        uint32_t asked;
        VkDescriptorType want;
    } k[] = {{0, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},     {65520, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER},
             {65524, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER}, {1 << 20, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},
             {-1, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER},    {0, 1u << 5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER}};
    nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_VERTEX, mf_nir_options(NULL), "constants");
    nir_variable *o = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "position");
    o->data.location = VARYING_SLOT_POS;
    nir_def *sum = nir_imm_vec4(&b, 0, 0, 0, 0);
    uint32_t asked = 0;
    for (unsigned i = 0; i < ARRAY_SIZE(k); i++) {
        nir_def *off =
            k[i].off < 0 ? nir_imul_imm(&b, nir_load_vertex_id(&b), 16) : nir_imm_int(&b, k[i].off);
        sum =
            nir_fadd(&b, sum, nir_load_ubo(&b, 4, 32, nir_imm_int(&b, i), off, .align_mul = 4, .range = ~0u));
        asked |= k[i].asked;
    }
    nir_store_var(&b, o, sum, 0xf);
    struct air_vk_layout l;
    bool ok = air_vk_lower(b.shader, 0, 1, asked, &l);
    for (unsigned i = 0; i < ARRAY_SIZE(k); i++)
        if (!l.used[AIR_VK_UBO + i] || l.type[AIR_VK_UBO + i] != k[i].want) {
            printf("constant buffer %u: wrong descriptor type\n", i);
            ok = false;
        }
    ralloc_free(b.shader);
    return ok;
}
int main(int argc, char **argv) {
    int bad = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    glsl_type_singleton_init_or_ref();
    if (!vk_open()) {
        printf("no device\n");
        return 1;
    }
    if (!descriptor_types()) return 1;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "-v"))
            verbose = true;
        else if (!strcmp(argv[i], "-4"))
            samples = 4;
        else if (!strcmp(argv[i], "-c"))
            with_variants = true;
        else if (!strcmp(argv[i], "-s"))
            storage = ~0u;
        else if (!strcmp(argv[i], "-p") && i + 1 < argc) {
            if (sscanf(argv[++i], "%u/%u", &part, &parts) != 2 || !parts) return 1;
        } else
            bad |= survey(argv[i]);
    return bad;
}
