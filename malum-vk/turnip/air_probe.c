/* Task D2: the Metal plug-in's embedded kernels through runtime/air2nir.c (unchanged) and then to the A690 twice:
 * straight through ir3, and as NIR into a Turnip that is linked into the same program (no SPIR-V). Prints the size
 * of each result. Buffer-only kernels are also dispatched on the host fake, which executes nothing: this shows that
 * the pieces fit together, not that an A690 computes the right values. Built and run by build_air_probe.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan.h>
#include "vk_internal_exts.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "freedreno_dev_info.h"
#include "ir3/ir3_compiler.h"
#include "ir3/ir3_nir.h"
#include "ir3/ir3_shader.h"
#include "air2nir.h"
#include "mfcs_fill_buffer_air.h"
#include "mfcs_copy_bytes_air.h"
#include "mfcs_mip_air.h"
#include "mfcs_mip3d_air.h"
static struct ir3_compiler *g_c;
static int failures;
/* The only thing air2nir.c needs from the V3D back end. */
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *d) {
    (void)d;
    return ir3_get_compiler_options(g_c);
}
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
/* Vulkan bindings in set 0: UBO n -> n, SSBO n -> 32+n, texture -> 64+n, sampler -> 96+n, image -> 128+n */
enum { B_UBO = 0, B_SSBO = 32, B_TEX = 64, B_SMP = 96, B_IMG = 128, B_MAX = 160 };
static uint8_t used[B_MAX];
static VkDescriptorType dtype[B_MAX];
static nir_def *desc(nir_builder *b, unsigned bind, VkDescriptorType t) {
    used[bind] = 1;
    dtype[bind] = t;
    nir_def *i = nir_vulkan_resource_index(b, 3, 32, nir_imm_int(b, 0), .desc_set = 0, .binding = bind,
                                           .desc_type = t);
    return nir_trim_vector(b, nir_load_vulkan_descriptor(b, 3, 32, i, .desc_type = t), 2);
}
static nir_deref_instr *res(nir_builder *b, unsigned bind, const struct glsl_type *ty, nir_variable_mode m,
                            VkDescriptorType t) {
    used[bind] = 1;
    dtype[bind] = t;
    nir_foreach_variable_with_modes(v, b->shader,
                                    m) if (v->data.binding == bind) return nir_build_deref_var(b, v);
    nir_variable *v = nir_variable_create(b->shader, m, ty, "res");
    v->data.descriptor_set = 0;
    v->data.binding = bind;
    return nir_build_deref_var(b, v);
}
static bool bind_vk(nir_builder *b, nir_instr *in, void *d) {
    (void)d;
    b->cursor = nir_before_instr(in);
    if (in->type == nir_instr_type_intrinsic) {
        nir_intrinsic_instr *i = nir_instr_as_intrinsic(in);
        unsigned s = 0;
        switch (i->intrinsic) {
        case nir_intrinsic_load_ubo:
            nir_src_rewrite(&i->src[0],
                            desc(b, B_UBO + nir_src_as_uint(i->src[0]), VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER));
            return true;
        case nir_intrinsic_store_ssbo:
            s = 1; /* fallthrough */
        case nir_intrinsic_load_ssbo:
        case nir_intrinsic_get_ssbo_size:
        case nir_intrinsic_ssbo_atomic:
            nir_src_rewrite(&i->src[s],
                            desc(b, B_SSBO + nir_src_as_uint(i->src[s]), VK_DESCRIPTOR_TYPE_STORAGE_BUFFER));
            return true;
        case nir_intrinsic_image_store: {
            unsigned n = nir_src_as_uint(i->src[0]);
            nir_deref_instr *dr = res(
                b, B_IMG + n,
                glsl_image_type(nir_intrinsic_image_dim(i), nir_intrinsic_image_array(i), GLSL_TYPE_FLOAT),
                nir_var_image, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
            i->intrinsic = nir_intrinsic_image_deref_store;
            nir_src_rewrite(&i->src[0], &dr->def);
            return true;
        }
        default:
            return false;
        }
    }
    if (in->type != nir_instr_type_tex) return false;
    nir_tex_instr *t = nir_instr_as_tex(in);
    if (nir_tex_instr_src_index(t, nir_tex_src_texture_deref) >= 0) return false;
    const struct glsl_type *ty =
        glsl_texture_type(t->sampler_dim, t->is_array, glsl_get_base_type(glsl_float_type()));
    nir_deref_instr *dt =
        res(b, B_TEX + t->texture_index, ty, nir_var_uniform, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    nir_tex_instr_add_src(t, nir_tex_src_texture_deref, &dt->def);
    if (nir_tex_instr_need_sampler(t)) {
        nir_deref_instr *ds = res(b, B_SMP + t->sampler_index, glsl_bare_sampler_type(), nir_var_uniform,
                                  VK_DESCRIPTOR_TYPE_SAMPLER);
        nir_tex_instr_add_src(t, nir_tex_src_sampler_deref, &ds->def);
    }
    t->texture_index = t->sampler_index = 0;
    return true;
}
static void prep(nir_shader *s) {
    if (!s->info.shared_memory_explicit_layout)
        NIR_PASS(_, s, nir_lower_vars_to_explicit_types, nir_var_mem_shared,
                 glsl_get_natural_size_align_bytes);
    NIR_PASS(_, s, nir_lower_explicit_io, nir_var_mem_shared, nir_address_format_32bit_offset);
}
static void direct(nir_shader *s, const char *name) {
    double t0 = now();
    prep(s);
    NIR_PASS(_, s, nir_lower_vars_to_ssa);
    NIR_PASS(_, s, nir_lower_system_values);
    NIR_PASS(_, s, nir_lower_compute_system_values, NULL);
    nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
    const struct ir3_shader_nir_options no = {0};
    ir3_finalize_nir(g_c, &no, s);
    const struct ir3_shader_options so = {0};
    struct ir3_shader *sh = ir3_shader_from_nir(g_c, s, &so);
    const struct ir3_shader_key k = {0};
    struct ir3_shader_variant *v = ir3_shader_get_variant(sh, &k, false, false, NULL, NULL);
    if (!v) {
        printf("ir3    %-24s FAILED\n", name);
        failures++;
        return;
    }
    printf("ir3    %-24s %4u instructions, constlen %u, %.1f ms\n", name, v->info.instrs_count, v->constlen,
           now() - t0);
}
#define CHECK(c)                                                                                             \
    do {                                                                                                     \
        VkResult r_ = (c);                                                                                   \
        if (r_ != VK_SUCCESS) {                                                                              \
            printf("FAILED %s: %d\n", #c, r_);                                                               \
            failures++;                                                                                      \
            return;                                                                                          \
        }                                                                                                    \
    } while (0)
static VkInstance inst;
static VkPhysicalDevice pd;
static VkDevice dev;
static VkQueue q;
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance, const char *);
#define I(n) PFN_##n n = (PFN_##n)vk_icdGetInstanceProcAddr(inst, #n)
static PFN_vkGetDeviceProcAddr gdpa;
#define D(n) PFN_##n n = (PFN_##n)gdpa(dev, #n)
static void vk_open(void) {
    I(vkCreateInstance);
    VkApplicationInfo a = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    CHECK(vkCreateInstance(
        &(VkInstanceCreateInfo){VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &a}, NULL,
        &inst));
    I(vkEnumeratePhysicalDevices);
    I(vkCreateDevice);
    I(vkGetDeviceProcAddr);
    gdpa = vkGetDeviceProcAddr;
    uint32_t n = 1;
    CHECK(vkEnumeratePhysicalDevices(inst, &n, &pd));
    float p = 1;
    VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                  .pQueuePriorities = &p};
    const char *ext[] = {"VK_KHR_pipeline_executable_properties", "VK_KHR_push_descriptor"};
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pe = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR,
        .pipelineExecutableInfo = 1};
    CHECK(vkCreateDevice(
        pd,
        &(VkDeviceCreateInfo){VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &pe, 0, 1, &qi, 0, NULL, 2, ext, NULL},
        NULL, &dev));
    D(vkGetDeviceQueue);
    vkGetDeviceQueue(dev, 0, 0, &q);
}
static void turnip(nir_shader *s, const char *name) {
    double t0 = now();
    memset(used, 0, sizeof used);
    prep(s);
    nir_shader_instructions_pass(s, bind_vk, nir_metadata_control_flow, NULL);
    nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
    nir_validate_shader(s, "bind_vk");
    D(vkCreateDescriptorSetLayout);
    D(vkCreatePipelineLayout);
    D(vkCreateComputePipelines);
    D(vkGetPipelineExecutableStatisticsKHR);
    VkDescriptorSetLayoutBinding bi[B_MAX];
    uint32_t n = 0;
    bool buffers = true;
    for (unsigned i = 0; i < B_MAX; i++)
        if (used[i]) {
            bi[n++] = (VkDescriptorSetLayoutBinding){i, dtype[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
            buffers &= i < B_TEX;
        }
    VkDescriptorSetLayout dl;
    VkPipelineLayout pl;
    VkPipeline p;
    CHECK(vkCreateDescriptorSetLayout(
        dev,
        &(VkDescriptorSetLayoutCreateInfo){VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL,
                                           VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, n, bi},
        NULL, &dl));
    CHECK(vkCreatePipelineLayout(dev,
                                 &(VkPipelineLayoutCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                               .setLayoutCount = 1, .pSetLayouts = &dl},
                                 NULL, &pl));
    VkPipelineShaderStageNirCreateInfoMESA ni = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_NIR_CREATE_INFO_MESA,
                                                 NULL, s};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR,
                                      .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, &ni, 0,
                                                VK_SHADER_STAGE_COMPUTE_BIT, VK_NULL_HANDLE, "main", NULL},
                                      .layout = pl};
    CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &p));
    double t1 = now();
    VkPipelineExecutableStatisticKHR st[64];
    uint32_t ns = 64;
    for (int i = 0; i < 64; i++)
        st[i] = (VkPipelineExecutableStatisticKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
    vkGetPipelineExecutableStatisticsKHR(
        dev, &(VkPipelineExecutableInfoKHR){VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, NULL, p, 0}, &ns,
        st);
    unsigned instrs = 0;
    for (uint32_t i = 0; i < ns; i++)
        if (!strcmp(st[i].name, "Instruction Count")) instrs = st[i].value.u64;
    printf("turnip %-24s %4u instructions, %u bindings, %.1f ms", name, instrs, n, t1 - t0);
    if (!buffers) {
        printf(", pipeline only\n");
        return;
    }
    D(vkCreateBuffer);
    D(vkGetBufferMemoryRequirements);
    D(vkAllocateMemory);
    D(vkBindBufferMemory);
    D(vkCreateCommandPool);
    D(vkAllocateCommandBuffers);
    D(vkBeginCommandBuffer);
    D(vkCmdBindPipeline);
    D(vkCmdPushDescriptorSetKHR);
    D(vkCmdDispatch);
    D(vkEndCommandBuffer);
    D(vkQueueSubmit);
    D(vkCreateFence);
    D(vkWaitForFences);
    VkBuffer b;
    VkMemoryRequirements mr;
    VkDeviceMemory m;
    CHECK(vkCreateBuffer(dev,
                         &(VkBufferCreateInfo){VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 65536,
                                               .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT},
                         NULL, &b));
    vkGetBufferMemoryRequirements(dev, b, &mr);
    CHECK(vkAllocateMemory(
        dev, &(VkMemoryAllocateInfo){VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, 0}, NULL, &m));
    CHECK(vkBindBufferMemory(dev, b, m, 0));
    VkCommandPool cp;
    VkCommandBuffer cb;
    VkFence f;
    CHECK(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo){VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO},
                              NULL, &cp));
    CHECK(vkAllocateCommandBuffers(
        dev,
        &(VkCommandBufferAllocateInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cp,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1},
        &cb));
    CHECK(vkBeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    VkDescriptorBufferInfo di = {b, 0, 65536};
    VkWriteDescriptorSet w[B_MAX];
    for (uint32_t i = 0; i < n; i++)
        w[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = bi[i].binding,
                                      .descriptorCount = 1, .descriptorType = bi[i].descriptorType,
                                      .pBufferInfo = &di};
    vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, n, w);
    vkCmdDispatch(cb, 4, 1, 1);
    CHECK(vkEndCommandBuffer(cb));
    CHECK(vkCreateFence(dev, &(VkFenceCreateInfo){VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, NULL, &f));
    CHECK(vkQueueSubmit(
        q, 1, &(VkSubmitInfo){VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb},
        f));
    CHECK(vkWaitForFences(dev, 1, &f, 1, 2000000000ull));
    printf(", dispatched (fake GPU, nothing executed)\n");
}
int main(void) {
    static const struct fd_dev_id id = {690, 0xffff06090000ull};
    const struct ir3_compiler_options o = {0};
    glsl_type_singleton_init_or_ref();
    g_c = ir3_compiler_create(NULL, &id, fd_dev_info_raw(&id), &o);
    if (!g_c) return 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    vk_open();
    const struct {
        const void *p;
        size_t n;
        const char *name;
    } k[] = {{kMfcsFillAir, sizeof kMfcsFillAir, MFCS_FILL_KERNEL},
             {kMfcsCopyAir, sizeof kMfcsCopyAir, MFCS_COPY_KERNEL},
             {kMfcsMipAir, sizeof kMfcsMipAir, MFCS_MIP_KERNEL},
             {kMfcsMip3DAir, sizeof kMfcsMip3DAir, MFCS_MIP3D_KERNEL}};
    for (int i = 0; i < 4; i++)
        for (int r = 0; r < 2; r++) {
            struct mf_air_varyings v = {0};
            struct mf_air_info inf;
            char e[256] = "";
            nir_shader *s = mf_air_to_nir(NULL, k[i].p, k[i].n, k[i].name, NULL, &v, &inf, e, sizeof e);
            if (!s) {
                printf("air2nir %s: %s\n", k[i].name, e);
                failures++;
                continue;
            }
            if (r)
                turnip(s, k[i].name);
            else
                direct(s, k[i].name);
        }
    return failures != 0;
}
