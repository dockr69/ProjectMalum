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
#include "air_vk.h"
#include "mfcs_fill_buffer_air.h"
#include "mfcs_copy_bytes_air.h"
#include "mfcs_mip_air.h"
#include "mfcs_mip3d_air.h"
static struct ir3_compiler *g_c;
static int failures;
static VkDevice dev;
/* The only thing air2nir.c needs from the V3D back end. */
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *d) {
    (void)d;
    return dev ? air_vk_nir_options(dev) : ir3_get_compiler_options(g_c);
}
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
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
    struct air_vk_layout l;
    if (!air_vk_lower(s, 0, 1, 0, &l)) {
        printf("turnip %-24s FAILED: %s\n", name, l.unsupported);
        failures++;
        return;
    }
    D(vkCreateDescriptorSetLayout);
    D(vkCreatePipelineLayout);
    D(vkCreateComputePipelines);
    D(vkGetPipelineExecutableStatisticsKHR);
    VkDescriptorSetLayoutBinding bi[AIR_VK_BINDINGS];
    const uint32_t n = air_vk_bindings(&l, VK_SHADER_STAGE_COMPUTE_BIT, bi);
    const bool buffers = !n || bi[n - 1].binding < AIR_VK_TEXTURE;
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
    VkWriteDescriptorSet w[AIR_VK_BINDINGS];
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
