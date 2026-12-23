/* gpu_device.h - what the plug-in asks of the GPU's kernel driver itself: buffers, surface imports, copies and the
 * display. Everything else reaches the GPU through mfcs.h and mfws.h.
 *
 * This is the V3D's version: each function is one request to its user client (malum-kext/v3d_jobs.h). The A690's
 * is malum-vk/plugin/gpu_device.h (MALUM_GPU_VULKAN); nothing in plugin/ names a request itself. They return the kernel's answer
 * as it came, because the callers tell some refusals apart.
 *
 * A request reads its words from the caller's variables, and the functions are always inlined: the plug-in is
 * then the same, byte for byte, as with the calls written out.
 *
 * Also part of the device layer, but defined elsewhere: malum_probe_gpu (v3d/iokit_probe.h), malum_refresh_display
 * and malum_display_plane (renderer/display.h).
 *
 * runtime.inc declares IOKit before it includes this; tests/graphics/test_gpu_device.c puts its own in place. */
#pragma once
#include "../v3d/iokit_probe.h"
#include "../renderer/resources.h"
#include "../renderer/display.h"
#include "../transfer.h"

#define RV_GPU_CALL static inline __attribute__((always_inline))

/* --- what it is ---------------------------------------------------------- */

#define RV_GPU_DIRECT_RENDERER 1 /* renderer/, for WindowServer and MALUM_METAL_APP */
#define RV_GPU_WS_AIR 1          /* rv_ws_air_mode without a choice made by the user */
#define RV_GPU_VENDOR "Broadcom"
#define RV_GPU_FAMILY "VideoCore VII"
#define RV_GPU_PRODUCT "Broadcom VideoCore VII"
#define RV_GPU_ARCHITECTURE "broadcom_v3d71"
#define rv_gpu_product(name, size, info)                                                                     \
    snprintf(name, size, "Broadcom VideoCore VII (V3D %u.%u.%u)", (info).ver / 10, (info).ver % 10,          \
             (info).iprev)
/* Depth32Float_Stencil8 (mfrp_zs_pitch): the bytes of 'rows' depth rows of an image with this pitch */
#define RV_GPU_DEPTH_BYTES(rows, pitch) ((rows) * (pitch) / 2)

/* --- buffers ------------------------------------------------------------- */

/* bo: handle, GPU address, size (*count 3). rv_create_bo (buffers.inc) asks again after a refusal. */
RV_GPU_CALL kern_return_t rv_gpu_bo_create(mach_port_t conn, const uint64_t *bytes, uint64_t bo[3],
                                           uint32_t *count) {
    return IOConnectCallScalarMethod(conn, MALUM_CREATE_BUFFER, bytes, 1, bo, count);
}
/* A macro: as a function it would move malum_request to another place in the binary. */
#define rv_gpu_bo_release(conn, handle)                                                                      \
    IOConnectCallScalarMethod(conn, malum_request(conn, MALUM_RELEASE_BUFFER), handle, 1, NULL, NULL)
/* Cache maintenance both ways: the CPU's writes reach the GPU, the GPU's the CPU. */
RV_GPU_CALL void rv_gpu_bo_sync(mach_port_t conn, const uint64_t *handle) {
    IOConnectCallScalarMethod(conn, MALUM_SYNC_BUFFER, handle, 1, NULL, NULL);
}
/* Cached memory of this process. Unmapped with the same handle, before the buffer is released. */
RV_GPU_CALL kern_return_t rv_gpu_bo_map(mach_port_t conn, uint32_t handle, mach_vm_address_t *address,
                                        mach_vm_size_t *size) {
    return IOConnectMapMemory64(conn, handle, mach_task_self(), address, size,
                                kIOMapAnywhere | MALUM_MAP_COPYBACK);
}
RV_GPU_CALL kern_return_t rv_gpu_bo_unmap(mach_port_t conn, uint32_t handle, mach_vm_address_t address) {
    return IOConnectUnmapMemory64(conn, handle, mach_task_self(), address);
}
/* An IOSurface's memory as a buffer; released like one. */
RV_GPU_CALL bool rv_gpu_import_surface(mach_port_t conn, uint32_t sid, uint32_t *handle, mf_gpu_va *va) {
    uint32_t address;
    if (!malum_import(conn, sid, handle, &address)) return false;
    *va = address;
    return true;
}

/* --- copies -------------------------------------------------------------- */

/* A rectangle of 32-bit pixels between two linear images. Rows, width and height are in pixels, below 65536.
 * The copy has run when rv_gpu_copy returns; it took *us if *count is still 1. */
typedef MalumTfuJob RvGpuCopy;
/* A macro for the same reason: the operands are read in the order they always were. */
#define rv_gpu_copy_set(c, src, src_row, dst, dst_row, width, height)                                        \
    do {                                                                                                     \
        memset((c), 0, sizeof(*(c)));                                                                        \
        (c)->iia = V3D_VA(src);                                                                              \
        (c)->iis = (src_row);                                                                                \
        (c)->ioa = V3D_VA(dst);                                                                              \
        (c)->ios = ((height) << 16) | (width);                                                               \
        (c)->ioc = (dst_row) << 16;                                                                          \
        (c)->icfg = (101u << 16);                                                                            \
    } while (0)
/* The same for a plan of malum_tfu_copy_plan (transfer.h), which has checked it for this back end */
RV_GPU_CALL void rv_gpu_copy_set_plan(RvGpuCopy *c, const MalumTfuCopy *plan) {
    memset(c, 0, sizeof(*c));
    c->iia = V3D_VA(plan->iia);
    c->iis = plan->iis;
    c->ioa = V3D_VA(plan->ioa);
    c->ios = plan->ios;
    c->ioc = plan->ioc;
    c->icfg = (101u << 16);
}
RV_GPU_CALL kern_return_t rv_gpu_copy(mach_port_t conn, const RvGpuCopy *c, uint64_t *us, uint32_t *count) {
    return IOConnectCallMethod(conn, MALUM_SUBMIT_TFU, NULL, 0, c, sizeof(*c), us, count, NULL, NULL);
}

/* Whether an application gets a device: on the V3D always. */
RV_GPU_CALL bool rv_gpu_for_apps(void) {
    return true;
}
#include "gpu_display.h"

/* --- queue --------------------------------------------------------------- */

/* The words "seqcache" and "queueroom" of malum_off (v3d/mfv3d_iokit.h) */
extern bool mf_iokit_seq_cache, mf_iokit_wait_room;
RV_GPU_CALL void rv_gpu_seq_cache(bool on) {
    mf_iokit_seq_cache = on;
}
RV_GPU_CALL void rv_gpu_wait_room(bool on) {
    mf_iokit_wait_room = on;
}
