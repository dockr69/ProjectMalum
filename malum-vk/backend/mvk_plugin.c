/* What the plug-in's device layer is made of (mvk_plugin.h) */
#include "mvk_plugin.h"
#include "mvk.h"

bool mvk_plugin_open(void) {
    return mvk_open(NULL, 0);
}
bool mvk_plugin_apps(void) {
    return !mvk_switched("noappgpu") && mvk_plugin_open();
}
bool mvk_plugin_create(uint64_t size, uint32_t *handle, uint64_t *address) {
    struct mvk_bo bo;
    *handle = mvk_bo_create(size);
    if (!mvk_bo_get(*handle, &bo)) return false;
    *address = bo.address;
    return true;
}
bool mvk_plugin_import(uint32_t surface, uint32_t *handle, uint64_t *address, uint64_t *size) {
    struct mvk_bo bo;
    *handle = mvk_bo_import(surface);
    if (!mvk_bo_get(*handle, &bo)) return false;
    *address = bo.address;
    *size = bo.size;
    return true;
}
void mvk_plugin_texture(uint32_t handle) {
    mvk_bo_texture(handle);
}
void mvk_plugin_release(uint32_t handle) {
    mvk_bo_release(handle);
}
void *mvk_plugin_map(uint32_t handle, uint64_t *size) {
    struct mvk_bo bo;
    if (!mvk_bo_get(handle, &bo)) return NULL;
    *size = bo.size;
    return bo.map;
}
void mvk_plugin_sync(uint32_t handle) {
    struct mvk_bo bo;
    mvk_batch_wait_writes(handle, __builtin_return_address(0));
    if (mvk_bo_get(handle, &bo)) mvk_bo_sync(&bo);
}

/* the rectangle's place in its buffer; false: not all of it is inside */
static bool place(struct mvk_use *u, uint64_t address, uint32_t row, const struct mvk_plugin_copy *c,
                  VkBuffer *buffer, uint64_t *at) {
    struct mvk_bo bo;
    if (row < c->width || !mvk_use_address(u, address, &bo)) return false;
    *buffer = bo.buffer;
    *at = address - bo.address;
    return ((uint64_t)row * (c->height - 1) + c->width) * 4 <= bo.size - *at;
}
bool mvk_plugin_copy(const struct mvk_plugin_copy *c) {
    if (!c->width || !c->height || !mvk_open(NULL, 0)) return false;
    if (mvk_passlog()) {
        char line[80];
        snprintf(line, sizeof line, "copy of %ux%u, a job of its own", c->width, c->height);
        mvk_log(line);
    }
    mvk_batch_flush(MVK_END_OTHER);
    struct mvk_use u;
    if (!mvk_use_begin(&u, NULL, 0)) return false;
    VkBuffer from, to;
    uint64_t a, b;
    const bool whole = c->src_row == c->width && c->dst_row == c->width; /* one run of memory */
    const uint32_t n = whole ? 1 : c->height;
    VkBufferCopy *rows = malloc(n * sizeof *rows);
    VkCommandBuffer cb = mvk_use_commands(&u);
    bool ok = rows && cb && place(&u, c->src, c->src_row, c, &from, &a) &&
              place(&u, c->dst, c->dst_row, c, &to, &b);
    if (ok) {
        for (uint32_t i = 0; i < n; i++)
            rows[i] = (VkBufferCopy){a + 4ull * c->src_row * i, b + 4ull * c->dst_row * i,
                                     4ull * c->width * (whole ? c->height : 1)};
        mvk_barrier(cb);
        vk.CmdCopyBuffer(cb, from, to, n, rows);
        mvk_barrier(cb);
        ok = mvk_run(&u, &cb, 1, NULL, 0);
    }
    free(rows);
    mvk_use_end(&u);
    return ok;
}

bool mvk_plugin_hand_over(void) {
    return mvk_batch_hand_over();
}
void mvk_plugin_run_picture(void) {
    mvk_flight_run();
}
bool mvk_plugin_batching(void) {
    return mvk_batch_on();
}
uint64_t mvk_plugin_clock(void) {
    return mvk_stats_on() ? mvk_now() : 0;
}
void mvk_plugin_count(unsigned stage, uint64_t ns, uint64_t bytes) {
    switch (stage) {
    case MVK_STAGE_CLEAR:
        MVK_COUNT(clears, 1);
        MVK_COUNT(clear_ns, ns);
        MVK_COUNT(cleared, bytes);
        mvk_stall("CPU clear", ns, false);
        break;
    case MVK_STAGE_READ: MVK_COUNT(read_ns, ns); break;
    case MVK_STAGE_WRITE: MVK_COUNT(write_ns, ns); break;
    case MVK_STAGE_PRESENT:
        MVK_COUNT(presents, 1);
        MVK_COUNT(present_ns, ns);
        MVK_COUNT(written, bytes);
        mvk_stall("present", ns, false);
        static uint64_t shown; /* presents come one at a time */
        const uint64_t now = mvk_now();
        if (shown) mvk_stall("since the picture before", now - shown, true);
        shown = now;
        mvk_stats_report(); /* also when no job runs: the screen alone changes */
        break;
    }
}
