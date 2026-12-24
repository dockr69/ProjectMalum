/* Command and descriptor pools kept from one pass to the next (mvk.h). A sample of WindowServer on the Q8B had a tenth
 * of its main thread making and giving back the GPU buffers behind them. */
#include "mvk.h"
#include "air_vk.h"

/* kept when idle: a pass takes one of each, a pass with more than 128 sets a second descriptor pool */
enum { KEPT = 240, SETS = 128 }; /* a batch holds the pools of up to 160 passes; a desktop with glass has 40 to 90 a picture */

struct mvk_commands {
    VkCommandPool pool;
    VkCommandBuffer *cb;
    uint32_t count, used, room;
};
static struct {
    pthread_mutex_t lock;
    struct mvk_commands *commands[KEPT];
    VkDescriptorPool sets[KEPT];
    uint32_t ncommands, nsets;
} kept = {.lock = PTHREAD_MUTEX_INITIALIZER};

struct mvk_commands *mvk_commands_get(void) {
    pthread_mutex_lock(&kept.lock);
    struct mvk_commands *c = kept.ncommands ? kept.commands[--kept.ncommands] : NULL;
    pthread_mutex_unlock(&kept.lock);
    if (c) return c;
    c = calloc(1, sizeof *c);
    const VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT};
    if (!c || vk.CreateCommandPool(gpu.dev, &ci, NULL, &c->pool) != VK_SUCCESS) {
        free(c);
        return NULL;
    }
    MVK_COUNT(pools, 1);
    return c;
}
VkCommandBuffer mvk_commands_next(struct mvk_commands *c) {
    if (c->used < c->count) return c->cb[c->used++];
    if (c->count == c->room) {
        const uint32_t room = c->room ? 2 * c->room : 8;
        VkCommandBuffer *cb = realloc(c->cb, room * sizeof *cb);
        if (!cb) return VK_NULL_HANDLE;
        c->cb = cb, c->room = room;
    }
    const VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, c->pool,
                                            VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    if (vk.AllocateCommandBuffers(gpu.dev, &ai, &c->cb[c->count]) != VK_SUCCESS) return VK_NULL_HANDLE;
    c->count++;
    return c->cb[c->used++];
}
void mvk_commands_put(struct mvk_commands *c) {
    if (!c) return;
    c->used = 0;
    if (vk.ResetCommandPool(gpu.dev, c->pool, 0) == VK_SUCCESS) {
        pthread_mutex_lock(&kept.lock);
        const bool keep = kept.ncommands < KEPT;
        if (keep) kept.commands[kept.ncommands++] = c;
        pthread_mutex_unlock(&kept.lock);
        if (keep) return;
    }
    vk.DestroyCommandPool(gpu.dev, c->pool, NULL); /* frees its command buffers */
    free(c->cb);
    free(c);
}
VkDescriptorPool mvk_sets_get(void) {
    pthread_mutex_lock(&kept.lock);
    VkDescriptorPool pool = kept.nsets ? kept.sets[--kept.nsets] : VK_NULL_HANDLE;
    pthread_mutex_unlock(&kept.lock);
    if (pool) return pool;
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 512},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 512},
                                          {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 512},
                                          {VK_DESCRIPTOR_TYPE_SAMPLER, 512},
                                          {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16 * AIR_VK_LEVELS},
                                          {VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 64}};
    const VkDescriptorPoolCreateInfo ci = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = SETS,
                                           .poolSizeCount = sizeof sizes / sizeof *sizes, .pPoolSizes = sizes};
    if (vk.CreateDescriptorPool(gpu.dev, &ci, NULL, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
    MVK_COUNT(pools, 1);
    return pool;
}
void mvk_sets_put(VkDescriptorPool pool) {
    if (!pool) return;
    if (vk.ResetDescriptorPool(gpu.dev, pool, 0) == VK_SUCCESS) {
        pthread_mutex_lock(&kept.lock);
        const bool keep = kept.nsets < KEPT;
        if (keep) kept.sets[kept.nsets++] = pool;
        pthread_mutex_unlock(&kept.lock);
        if (keep) return;
    }
    vk.DestroyDescriptorPool(gpu.dev, pool, NULL);
}
