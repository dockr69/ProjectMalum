/* malum_msm over IOKit: the MalumA690Accelerator user client on the board (macOS). */
#include "malum_msm_iokit.h"
#include "libdrm_malum.h"

#include <IOKit/IOKitLib.h>
#include <errno.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

struct iokit_ctx {
    io_connect_t conn;
};

static uint32_t io_call(void *ctx, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t *nout,
                        const void *sin, size_t sin_size) {
    const struct iokit_ctx *c = ctx;
    return (uint32_t)IOConnectCallMethod(c->conn, sel, in, nin, sin, sin_size, out, nout, NULL, NULL);
}

static void *io_map(void *ctx, uint32_t handle, uint64_t *size) {
    const struct iokit_ctx *c = ctx;
    mach_vm_address_t addr = 0;
    mach_vm_size_t sz = 0;
    if (IOConnectMapMemory64(c->conn, handle, mach_task_self(), &addr, &sz, kIOMapAnywhere) != KERN_SUCCESS)
        return NULL;
    *size = sz;
    return (void *)(uintptr_t)addr;
}

static void io_unmap(void *ctx, uint32_t handle, void *addr) {
    const struct iokit_ctx *c = ctx;
    IOConnectUnmapMemory64(c->conn, handle, mach_task_self(), (mach_vm_address_t)(uintptr_t)addr);
}

static uint64_t io_now_ns(void *ctx) {
    (void)ctx;
    return clock_gettime_nsec_np(CLOCK_MONOTONIC); /* the clock Turnip's absolute timeouts use */
}

static void io_sleep_us(void *ctx, uint32_t us) {
    (void)ctx;
    usleep(us);
}

static const struct malum_conn_ops kIoOps = {io_call, io_map, io_unmap, io_now_ns, io_sleep_us};

struct malum_msm *malum_msm_open_iokit(void) {
    io_service_t svc =
        IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("MalumA690Accelerator"));
    if (!svc) {
        errno = ENODEV;
        return NULL;
    }
    struct iokit_ctx *c = calloc(1, sizeof *c);
    if (!c) {
        IOObjectRelease(svc);
        return NULL;
    }
    /* Through the accelerator Metal has found: sandboxes let its clients through (malum-kext/gpu_a690_accel.hpp,
     * kOpenType). A kernel extension without this answers with an error; then the service itself. */
    io_service_t accel =
        IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("MalumV3DAccelerator"));
    kern_return_t kr = KERN_FAILURE;
    if (accel) {
        kr = IOServiceOpen(accel, mach_task_self(), 0x41363930u /* 'A690' */, &c->conn);
        IOObjectRelease(accel);
    }
    /* a full or a stopped GPU answers the same on both ways: keep that answer */
    if (kr != KERN_SUCCESS && kr != kIOReturnNoResources && kr != kIOReturnIOError)
        kr = IOServiceOpen(svc, mach_task_self(), 0, &c->conn);
    IOObjectRelease(svc);
    struct malum_msm *d = kr == KERN_SUCCESS ? malum_msm_create(&kIoOps, c) : NULL;
    if (!d) {
        if (kr == KERN_SUCCESS) IOServiceClose(c->conn);
        free(c);
        int why = ENOMEM;
        const char *text = "no memory";
        if (kr == kIOReturnNoResources) why = ENOSPC, text = "no free client slot, system-wide or for this process";
        else if (kr == kIOReturnIOError) why = EIO, text = "the GPU is stopped, or this process hung it before";
        else if (kr == kIOReturnNotPrivileged) why = EPERM, text = "only root may open it (boot-arg malum_gpu_root)";
        else if (kr != KERN_SUCCESS && kr != kIOReturnNoMemory) why = ENODEV, text = "the kernel refused";
        fprintf(stderr, "malum: cannot open the GPU: %s (IOReturn 0x%x)\n", text, (unsigned)kr);
        errno = why;
    }
    return d;
}

static int be_present(void *ctx) {
    (void)ctx;
    io_service_t svc =
        IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("MalumA690Accelerator"));
    if (!svc) return 0;
    IOObjectRelease(svc);
    return 1;
}
static struct malum_msm *be_open(void *ctx) {
    (void)ctx;
    return malum_msm_open_iokit();
}
static void be_close(void *ctx, struct malum_msm *d) {
    (void)ctx;
    malum_msm_close_iokit(d);
}

struct malum_drm_backend malum_drm_default_backend(void) {
    return (struct malum_drm_backend){NULL, be_present, be_open, be_close, io_now_ns};
}

void malum_msm_close_iokit(struct malum_msm *d) {
    struct iokit_ctx *c = malum_msm_ctx(d);
    malum_msm_destroy(d); /* unmaps first */
    if (c) {
        IOServiceClose(c->conn); /* the kernel frees every buffer of the connection */
        free(c);
    }
}
