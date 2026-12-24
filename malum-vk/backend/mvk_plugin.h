/* What the plug-in's device layer (malum-vk/plugin/gpu_device.h) asks of the back end. No Vulkan and no system header
 * besides these two: the plug-in is compiled without them. */
#ifndef MVK_PLUGIN_H
#define MVK_PLUGIN_H
#include <stdbool.h>
#include <stdint.h>

/* Is there a GPU? Asked once; the answer does not change while the process runs. */
bool mvk_plugin_open(void);
/* Whether an application gets the GPU: not one that cannot open it, nor any with the switch 'noappgpu' */
bool mvk_plugin_apps(void);
/* Whether queued passes share submissions (the switch 'batch', in WindowServer) */
bool mvk_plugin_batching(void);
/* A buffer, or an IOSurface's memory as one. false: refused */
bool mvk_plugin_create(uint64_t size, uint32_t *handle, uint64_t *address);
bool mvk_plugin_import(uint32_t surface, uint32_t *handle, uint64_t *address, uint64_t *size);
void mvk_plugin_release(uint32_t handle);
/* Where the CPU sees it, for as long as the buffer lives; NULL: no such buffer */
void *mvk_plugin_map(uint32_t handle, uint64_t *size);
void mvk_plugin_sync(uint32_t handle);
/* A rectangle of 32-bit pixels between two addresses. Rows, width and height are in pixels. It has been copied when
 * this returns true; false: nothing has. */
struct mvk_plugin_copy {
    uint64_t src, dst;
    uint32_t src_row, dst_row, width, height;
};
bool mvk_plugin_copy(const struct mvk_plugin_copy *copy);

/* What the plug-in does on the CPU, counted with the back end's work (mvk_stats.c). The time in ns, or 0 while the
 * counters are off: then there is nothing to measure. */
uint64_t mvk_plugin_clock(void);
enum { MVK_STAGE_CLEAR, MVK_STAGE_READ, MVK_STAGE_WRITE, MVK_STAGE_PRESENT };
void mvk_plugin_count(unsigned stage, uint64_t ns, uint64_t bytes);
#endif
