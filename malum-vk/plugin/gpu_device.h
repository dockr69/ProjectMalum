/* gpu_device.h - the plug-in's device layer (see malum-metal/plugin/gpu_device.h) on the Q8B.
 *
 * Two kernel services are behind it. The one the plug-in was loaded for (malum-kext/q8b_cpu_accel.cpp) has the
 * display and no GPU: the plug-in's connection leads there, and the display calls are the V3D's. Buffers, surfaces
 * and copies are the Vulkan back end's (malum-vk/backend), whose driver opens the A690's service itself. Without a
 * GPU every buffer is refused, and the plug-in goes on in host memory and on the CPU. */
#pragma once
#include "../../malum-metal/v3d/iokit_probe.h"
#include "../../malum-metal/renderer/display.h"
#include "../../malum-metal/transfer.h"
#include "../backend/mvk_plugin.h"
#ifndef MF_GPU_VA64
#error "the back end's addresses have 64 bits"
#endif

#define RV_GPU_CALL static inline __attribute__((always_inline))

/* --- what it is ---------------------------------------------------------- */

#define RV_GPU_DIRECT_RENDERER 0 /* renderer/ writes packets of the V3D */
#define RV_GPU_WS_AIR 2          /* rv_ws_air_mode: there is no compositor written by hand */
#define RV_GPU_VENDOR "Qualcomm"
#define RV_GPU_FAMILY "Adreno"
#define RV_GPU_PRODUCT "Qualcomm Adreno 690"
#define RV_GPU_ARCHITECTURE "qualcomm_a690"
#define rv_gpu_product(name, size, info) snprintf(name, size, "%s", RV_GPU_PRODUCT)
/* Depth32Float_Stencil8 (mfrp_zs_pitch): the bytes of 'rows' depth rows of an image with this pitch */
#define RV_GPU_DEPTH_BYTES(rows, pitch) ((rows) * ((pitch) / 5 * 4))

/* --- buffers ------------------------------------------------------------- */

#define RV_GPU_NO_MEMORY ((kern_return_t)0xe00002bd)    /* kIOReturnNoMemory */
#define RV_GPU_BAD_ARGUMENT ((kern_return_t)0xe00002c2) /* kIOReturnBadArgument */

RV_GPU_CALL kern_return_t rv_gpu_bo_create(mach_port_t conn, const uint64_t *bytes, uint64_t bo[3],
                                           uint32_t *count) {
    (void)conn;
    uint32_t handle;
    if (*count < 3 || !mvk_plugin_create(*bytes, &handle, &bo[1])) return RV_GPU_NO_MEMORY;
    bo[0] = handle;
    bo[2] = *bytes;
    *count = 3;
    return KERN_SUCCESS;
}
RV_GPU_CALL kern_return_t rv_gpu_bo_release(mach_port_t conn, const uint64_t *handle) {
    (void)conn;
    mvk_plugin_release((uint32_t)*handle);
    return KERN_SUCCESS;
}
RV_GPU_CALL void rv_gpu_bo_sync(mach_port_t conn, const uint64_t *handle) {
    (void)conn;
    mvk_plugin_sync((uint32_t)*handle);
}
/* The back end maps a buffer once, for as long as it lives: there is nothing to unmap. */
RV_GPU_CALL kern_return_t rv_gpu_bo_map(mach_port_t conn, uint32_t handle, mach_vm_address_t *address,
                                        mach_vm_size_t *size) {
    (void)conn;
    uint64_t bytes = 0;
    *address = (mach_vm_address_t)(uintptr_t)mvk_plugin_map(handle, &bytes);
    *size = bytes;
    return *address ? KERN_SUCCESS : RV_GPU_BAD_ARGUMENT;
}
RV_GPU_CALL kern_return_t rv_gpu_bo_unmap(mach_port_t conn, uint32_t handle, mach_vm_address_t address) {
    (void)conn, (void)handle, (void)address;
    return KERN_SUCCESS;
}
RV_GPU_CALL bool rv_gpu_import_surface(mach_port_t conn, uint32_t sid, uint32_t *handle, mf_gpu_va *va) {
    (void)conn;
    uint64_t size;
    return mvk_plugin_import(sid, handle, va, &size);
}

/* --- copies -------------------------------------------------------------- */

typedef struct mvk_plugin_copy RvGpuCopy;
#define rv_gpu_copy_set(c, from, from_row, to, to_row, w, h)                                                 \
    (*(c) = (RvGpuCopy){.src = (from),                                                                       \
                        .dst = (to),                                                                         \
                        .src_row = (uint32_t)(from_row),                                                     \
                        .dst_row = (uint32_t)(to_row),                                                       \
                        .width = (uint32_t)(w),                                                              \
                        .height = (uint32_t)(h)})
/* a plan packs its numbers as the V3D's copy engine takes them (malum_tfu_copy_plan) */
RV_GPU_CALL void rv_gpu_copy_set_plan(RvGpuCopy *c, const MalumTfuCopy *plan) {
    rv_gpu_copy_set(c, plan->iia, plan->iis, plan->ioa, plan->ioc >> 16, plan->ios & 0xffff, plan->ios >> 16);
}
RV_GPU_CALL kern_return_t rv_gpu_copy(mach_port_t conn, const RvGpuCopy *c, uint64_t *us, uint32_t *count) {
    (void)conn, (void)us;
    *count = 0; /* the time is not known */
    return mvk_plugin_copy(c) ? KERN_SUCCESS : RV_GPU_BAD_ARGUMENT;
}

/* The service the plug-in was loaded for is there for the screen, also when there is no GPU. */
RV_GPU_CALL bool rv_gpu_for_apps(void) {
    return mvk_plugin_open();
}
#include "../../malum-metal/plugin/gpu_display.h"

/* --- queue --------------------------------------------------------------- */

/* The words "seqcache" and "queueroom" of malum_off are about the V3D's queue. */
RV_GPU_CALL void rv_gpu_seq_cache(bool on) {
    (void)on;
}
RV_GPU_CALL void rv_gpu_wait_room(bool on) {
    (void)on;
}
