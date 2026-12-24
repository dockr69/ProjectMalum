/* Whether the GPU and the CPU see each other's writes to a surface without any cache maintenance. The kernel driver
 * maps surfaces so that the A690's accesses go through the CPU's caches; an older one, or its boot-arg
 * malum_gpu_coherent=0, does not. It is tried rather than asked: the answer decides over broken pictures. */
#include "mvk.h"
#include <IOSurface/IOSurfaceRef.h>

enum { HALF = 128 << 10, WORDS = HALF / 4, ROUNDS = 4 }; /* fits the second-level cache, so nothing leaves it by itself */

static uint32_t word(uint32_t round, uint32_t i) {
    return (i * 2654435761u) ^ (round + 1) * 0x9e3779b9u;
}
/* The GPU copies the first half, which is in the CPU's cache only, over the second, of which the CPU has old lines. */
static bool copies(VkCommandBuffer cb, VkFence done, volatile uint32_t *memory) {
    for (uint32_t round = 0; round < ROUNDS; round++) {
        uint32_t seen = 0;
        for (uint32_t i = 0; i < WORDS; i++)
            memory[WORDS + i] = ~word(round, i);
        mvk_flush((const void *)memory, 2 * HALF);
        for (uint32_t i = 0; i < WORDS; i++)
            seen |= memory[WORDS + i] ^ ~word(round, i);
        for (uint32_t i = 0; i < WORDS; i++)
            memory[i] = word(round, i);
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        pthread_mutex_lock(&gpu.lock);
        const VkResult r = vk.QueueSubmit(
            gpu.queue, 1,
            &(VkSubmitInfo){VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb}, done);
        pthread_mutex_unlock(&gpu.lock);
        if (seen || r != VK_SUCCESS || vk.WaitForFences(gpu.dev, 1, &done, VK_TRUE, UINT64_MAX) != VK_SUCCESS ||
            vk.ResetFences(gpu.dev, 1, &done) != VK_SUCCESS)
            return false;
        for (uint32_t i = 0; i < WORDS; i++)
            if (memory[WORDS + i] != word(round, i)) return false;
    }
    return true;
}
static bool tried(struct mvk_bo *bo) {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence done = VK_NULL_HANDLE;
    VkCommandBuffer cb;
    const VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    const VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    bool ok = vk.CreateCommandPool(gpu.dev, &ci, NULL, &pool) == VK_SUCCESS &&
              vk.CreateFence(gpu.dev, &fi, NULL, &done) == VK_SUCCESS;
    const VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                            VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    const VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    ok = ok && vk.AllocateCommandBuffers(gpu.dev, &ai, &cb) == VK_SUCCESS &&
         vk.BeginCommandBuffer(cb, &bi) == VK_SUCCESS;
    if (ok) {
        mvk_barrier(cb);
        vk.CmdCopyBuffer(cb, bo->buffer, bo->buffer, 1, &(VkBufferCopy){0, HALF, HALF});
        mvk_barrier(cb);
        ok = vk.EndCommandBuffer(cb) == VK_SUCCESS && copies(cb, done, bo->map);
    }
    vk.DestroyFence(gpu.dev, done, NULL);
    vk.DestroyCommandPool(gpu.dev, pool, NULL);
    return ok;
}

static bool coherent;
static void try_it(void) {
    int32_t v[] = {HALF / 4, 2, 4, HALF};
    const void *keys[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement, kIOSurfaceBytesPerRow};
    const void *values[4];
    for (int i = 0; i < 4; i++)
        values[i] = CFNumberCreate(NULL, kCFNumberSInt32Type, &v[i]);
    CFDictionaryRef d = CFDictionaryCreate(NULL, keys, values, 4, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
    IOSurfaceRef s = IOSurfaceCreate(d);
    struct mvk_bo bo;
    if (s && mvk_surface_open(IOSurfaceGetID(s),
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &bo)) {
        coherent = vk.MapMemory(gpu.dev, bo.memory, 0, VK_WHOLE_SIZE, 0, &bo.map) == VK_SUCCESS && tried(&bo);
        vk.DestroyBuffer(gpu.dev, bo.buffer, NULL);
        vk.FreeMemory(gpu.dev, bo.memory, NULL);
        mvk_surface_close(bo.surface);
    }
    if (s) CFRelease(s);
    CFRelease(d);
    for (int i = 0; i < 4; i++)
        CFRelease(values[i]);
    mvk_log(coherent ? "the GPU sees the CPU's caches: surfaces are not flushed"
                     : "the GPU does not see the CPU's caches: surfaces are flushed");
}
static int forced = -1;
void mvk_coherent_force(int on) {
    forced = on;
}
bool mvk_coherent(void) {
    if (forced >= 0) return forced;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, try_it);
    return coherent && !mvk_switched("flushwhole");
}
