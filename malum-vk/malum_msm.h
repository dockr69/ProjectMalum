/* malum_msm: the msm DRM interface Turnip's msm backend uses (mesa src/freedreno/vulkan/tu_knl_drm_msm.cc),
 * carried out on the MalumA690Accelerator method table (malum-kext/gpu_a690_uc.hpp). User space, C11, one
 * device per process; not thread-safe (the caller serialises, as the hook layer does).
 *
 * What it does and does not do:
 *  - GET_PARAM forwards; VA_START/VA_SIZE are hidden so Turnip keeps the kernel's buffer addresses (GET_IOVA
 *    instead of SET_IOVA); SUSPENDS answers 0; everything else the service does not know is -EINVAL, which
 *    Turnip treats as "not supported" for its optional parameters.
 *  - GEM_NEW drops MSM_BO_NO_SHARE and MSM_BO_SCANOUT (no sharing, no scanout yet) and forwards the rest;
 *    GEM_INFO answers GET_IOVA, GET_OFFSET (a token for malum_msm_mmap), GET_FLAGS, SET_NAME (ignored).
 *  - malum_msm_import_surface has no msm command: libdrm_malum reaches it through drmPrimeFDToHandle.
 *  - GEM_SUBMIT: cmds of type BUF and CTX_RESTORE_BUF become IBs (IB_TARGET_BUF are skipped), no relocs, at
 *    most kMalumMaxIbs per kernel submission (more are split into several, in order); the kernel gets only
 *    the IB buffers, every listed buffer remembers the fence for CPU_PREP. Accepted flags: NO_IMPLICIT,
 *    SYNCOBJ_IN, SYNCOBJ_OUT (fence fds and SUDO are -EINVAL). A submission without commands reaches no kernel:
 *    its fence is the newest one issued (done when everything before it is), signaled if none was.
 *  - Syncobjs are emulated here, binary only (no timeline capability: Turnip emulates timelines then). One
 *    in-order GPU queue: an in-syncobj with a fence needs no wait, one without a fence is -EINVAL.
 *  - Errors are negative errno values of the host platform. */
#ifndef MALUM_MSM_H
#define MALUM_MSM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The accelerator's method table: selectors as malum-kext/gpu_a690_uc.hpp. */
enum { kMalumGetParam = 0, kMalumGemNew = 1, kMalumGemInfo = 2, kMalumGemClose = 3, kMalumSubmit = 4,
       kMalumWait = 5, kMalumGemImport = 6 };
enum { kMalumMaxIbs = 16, kMalumMaxWaitUs = 10000000 };
#define kMalumSubmitGiveUpNs 60000000000ull /* a submit refused for this long fails (the GPU is stuck) */

/* How the shim reaches the kernel: the IOKit connection on the board, a fake in host tests. */
struct malum_conn_ops {
    /* IOConnectCallMethod-like: returns an IOReturn; *nout is capacity in, count out. */
    uint32_t (*call)(void *ctx, uint32_t selector, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t *nout,
                     const void *sin, size_t sin_size);
    /* Maps buffer `handle` (clientMemoryForType); NULL on failure. */
    void *(*map)(void *ctx, uint32_t handle, uint64_t *size);
    void (*unmap)(void *ctx, uint32_t handle, void *addr);
    uint64_t (*now_ns)(void *ctx); /* CLOCK_MONOTONIC, the clock msm timeouts are absolute in */
    void (*sleep_us)(void *ctx, uint32_t us); /* syncobj waits with nothing submitted yet */
};

struct malum_msm;

struct malum_msm *malum_msm_create(const struct malum_conn_ops *ops, void *ctx);
void malum_msm_destroy(struct malum_msm *dev); /* unmaps everything; buffers die with the connection */
void *malum_msm_ctx(struct malum_msm *dev);   /* the ctx given to malum_msm_create */

/* A DRM_MSM_* command (drmCommandWrite/WriteRead index) with its msm_drm.h structure. */
int malum_msm_command(struct malum_msm *dev, uint32_t cmd, void *arg, size_t size);
/* The IOSurface with this id as a buffer (MSM_BO_CACHED: CPU-cached, the caller orders the caches). Like a DRM prime
 * import: a surface that is already open gives the same handle again, and one gem_close ends it, so the caller counts
 * its users. -ENOENT when the process may not use the surface. */
int malum_msm_import_surface(struct malum_msm *dev, uint32_t surface, uint32_t *handle);
/* The buffer's size as the kernel gave it. */
int malum_msm_bo_size(struct malum_msm *dev, uint32_t handle, uint64_t *size);
/* DRM_IOCTL_GEM_CLOSE */
int malum_msm_gem_close(struct malum_msm *dev, uint32_t handle);
/* mmap of a GEM_INFO(GET_OFFSET) token; the mapping lives until the buffer is closed. */
void *malum_msm_mmap(struct malum_msm *dev, uint64_t offset, uint64_t size);

/* Syncobjs (DRM_IOCTL_SYNCOBJ_*, binary). Flags as drm.h: CREATE_SIGNALED 1; WAIT_ALL 1, WAIT_FOR_SUBMIT 2. */
int malum_syncobj_create(struct malum_msm *dev, uint32_t flags, uint32_t *handle);
int malum_syncobj_destroy(struct malum_msm *dev, uint32_t handle);
int malum_syncobj_reset(struct malum_msm *dev, const uint32_t *handles, uint32_t count);
int malum_syncobj_signal(struct malum_msm *dev, const uint32_t *handles, uint32_t count);
/* abs_timeout_ns on now_ns's clock; *first gets the first signaled index when not WAIT_ALL. */
int malum_syncobj_wait(struct malum_msm *dev, const uint32_t *handles, uint32_t count, int64_t abs_timeout_ns,
                       uint32_t flags, uint32_t *first);

#ifdef __cplusplus
}
#endif

#endif
