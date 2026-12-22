/* libdrm_malum: the libdrm functions Turnip's msm backend, Mesa's sync provider and the Vulkan runtime call, on
 * malum_msm. Built as libdrm.dylib against libdrm 2.4.124's headers (malum-vk/turnip/build_turnip_macos.sh).
 *
 * The device: drmGetDevices2 reports one render node, /dev/null, when the backend says the accelerator is there.
 * Turnip opens that path (once for the physical device, again for each logical one); the first call on such a
 * descriptor attaches a fresh malum_msm and marks the open file description O_NONBLOCK. A descriptor whose
 * description is unmarked is a new open() even if its number is an old one's: whatever the closed one left is
 * replaced. Calls on other descriptors fail with EBADF. Buffers are mapped with drmMalumMap (Turnip patch), not
 * mmap: a /dev/null descriptor has no pages.
 * A surface to import is a /dev/null descriptor too, with a tag and the IOSurface id as its file offset (macOS keeps
 * one for the node): dup and close work as for a dma-buf, and there is no table that a reused number could confuse.
 * Return conventions follow libdrm: drmIoctl-style calls return -1 with errno; drmCommand* and the waits return
 * -errno (and set errno). Only binary syncobjs: no timeline capability, no fd export/import. Buffers: import
 * of surfaces, no export. */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <xf86drm.h>

#include "libdrm_malum.h"
#include "malum_msm.h"

#define MALUM_NODE "/dev/null"
#define MAX_FDS 64
#define SURFACE_TAG 0x4d535246ll /* "MSRF", bits 63:32 of a surface descriptor's offset */

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct malum_drm_backend g_backend;
static int g_backend_set;
static struct {
    int fd;
    struct malum_msm *dev;
} g_fds[MAX_FDS];

void malum_drm_set_backend(const struct malum_drm_backend *b) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < MAX_FDS; ++i) /* connections of the old backend go with it */
        if (g_fds[i].dev) {
            g_backend.close(g_backend.ctx, g_fds[i].dev);
            g_fds[i].dev = NULL;
        }
    if (b) g_backend = *b;
    g_backend_set = b != NULL;
    pthread_mutex_unlock(&g_lock);
}

static const struct malum_drm_backend *backend(void) {
    if (!g_backend_set) {
        g_backend = malum_drm_default_backend();
        g_backend_set = 1;
    }
    return &g_backend;
}

static int is_node(int fd) {
    struct stat a, b;
    return fd >= 0 && fstat(fd, &a) == 0 && stat(MALUM_NODE, &b) == 0 && S_ISCHR(a.st_mode) &&
           a.st_rdev == b.st_rdev;
}

/* The IOSurface id a descriptor of drmMalumSurfaceFD carries; 0 for any other. */
static uint32_t surface_of(int fd) {
    const off_t at = is_node(fd) ? lseek(fd, 0, SEEK_CUR) : -1;
    return at >= 0 && at >> 32 == SURFACE_TAG ? (uint32_t)at : 0;
}

/* The descriptor's device, attaching one to a new open file description; NULL if it is not the node or the
 * backend cannot connect. With g_lock held. */
static struct malum_msm *attach(int fd) {
    if (!is_node(fd)) return NULL;
    const int fl = fcntl(fd, F_GETFL);
    if (fl < 0) return NULL;
    int at = -1;
    for (int i = 0; i < MAX_FDS; ++i)
        if (g_fds[i].dev && g_fds[i].fd == fd) at = i;
    if (at >= 0 && (fl & O_NONBLOCK)) return g_fds[at].dev;
    if (at >= 0) { /* a closed descriptor's leftover under a reused number */
        backend()->close(backend()->ctx, g_fds[at].dev);
        g_fds[at].dev = NULL;
    }
    if (surface_of(fd)) return NULL; /* names a surface, not a device */
    for (int i = 0; i < MAX_FDS && at < 0; ++i)
        if (!g_fds[i].dev) at = i;
    if (at < 0) return NULL;
    struct malum_msm *d = backend()->open(backend()->ctx);
    if (!d) return NULL;
    if (fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        backend()->close(backend()->ctx, d);
        return NULL;
    }
    g_fds[at].fd = fd;
    g_fds[at].dev = d;
    return d;
}

/* Runs `body` with `d` the descriptor's device under the lock; EBADF without one. */
#define WITH_DEV(fd, on_badf, body)                                                                          \
    do {                                                                                                     \
        pthread_mutex_lock(&g_lock);                                                                         \
        struct malum_msm *d = attach(fd);                                                                    \
        if (!d) {                                                                                            \
            pthread_mutex_unlock(&g_lock);                                                                   \
            errno = EBADF;                                                                                   \
            on_badf;                                                                                         \
        }                                                                                                    \
        body;                                                                                                \
        pthread_mutex_unlock(&g_lock);                                                                       \
    } while (0)

/* MALUM_DRM_DEBUG=1: every failing call on stderr */
static void trace(const char *what, unsigned long arg, int rc) {
    static int on = -1;
    if (on < 0) on = getenv("MALUM_DRM_DEBUG") != NULL;
    if (on && rc < 0) fprintf(stderr, "libdrm_malum: %s(%lu) = %d\n", what, arg, rc);
}
#define neg(rc) neg_(__func__, 0, rc)
#define m1(rc) m1_(__func__, 0, rc)
static int neg_(const char *f, unsigned long a, int rc) { /* -errno style, errno set */
    trace(f, a, rc);
    if (rc < 0) errno = -rc;
    return rc;
}
static int m1_(const char *f, unsigned long a, int rc) { /* drmIoctl style */
    trace(f, a, rc);
    if (rc < 0) {
        errno = -rc;
        return -1;
    }
    return 0;
}

/* ---- devices and versions ---- */
static char g_node[] = MALUM_NODE;
static char *g_nodes[DRM_NODE_MAX] = {NULL, NULL, g_node};
static drmPlatformBusInfo g_bus = {"soc@0/gpu@3d00000"};
static char *g_compat[] = {"qcom,adreno-690.0", "qcom,adreno", NULL};
static drmPlatformDeviceInfo g_info = {g_compat};
static drmDevice g_device;

static drmDevicePtr new_device(void) {
    drmDevicePtr p = malloc(sizeof *p);
    if (!p) return NULL;
    g_device.nodes = g_nodes;
    g_device.available_nodes = 1 << DRM_NODE_RENDER;
    g_device.bustype = DRM_BUS_PLATFORM;
    g_device.businfo.platform = &g_bus;
    g_device.deviceinfo.platform = &g_info;
    *p = g_device;
    return p;
}

int drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max) {
    (void)flags;
    pthread_mutex_lock(&g_lock);
    const int present = backend()->present && backend()->present(backend()->ctx);
    pthread_mutex_unlock(&g_lock);
    if (!present) return 0;
    if (!devices) return 1;
    if (max < 1) return 0;
    devices[0] = new_device();
    return devices[0] ? 1 : -ENOMEM;
}
int drmGetDevices(drmDevicePtr devices[], int max) { return drmGetDevices2(0, devices, max); }

int drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device) {
    (void)flags;
    if (!device) return -EINVAL;
    if (!is_node(fd)) return -ENODEV;
    *device = new_device();
    return *device ? 0 : -ENOMEM;
}
int drmGetDevice(int fd, drmDevicePtr *device) { return drmGetDevice2(fd, 0, device); }

void drmFreeDevice(drmDevicePtr *device) {
    if (device) {
        free(*device);
        *device = NULL;
    }
}
void drmFreeDevices(drmDevicePtr devices[], int count) {
    for (int i = 0; devices && i < count; ++i) drmFreeDevice(&devices[i]);
}
int drmDevicesEqual(drmDevicePtr a, drmDevicePtr b) { return a && b && a->bustype == b->bustype; }

drmVersionPtr drmGetVersion(int fd) {
    if (!is_node(fd)) {
        errno = ENODEV;
        return NULL;
    }
    pthread_mutex_lock(&g_lock);
    const int ok = attach(fd) != NULL;
    pthread_mutex_unlock(&g_lock);
    if (!ok) {
        errno = ENODEV;
        return NULL;
    }
    drmVersionPtr v = calloc(1, sizeof *v);
    if (!v) return NULL;
    v->version_major = 1;
    v->version_minor = 9; /* msm 1.9: submit queues, syncobjs, GET_OFFSET/IOVA; no VM_BIND (1.13) */
    v->name = strdup("msm");
    v->name_len = 3;
    v->date = strdup("20261220");
    v->date_len = 8;
    v->desc = strdup("Malum A690 accelerator");
    v->desc_len = (int)strlen(v->desc);
    if (!v->name || !v->date || !v->desc) {
        drmFreeVersion(v);
        return NULL;
    }
    return v;
}

void drmFreeVersion(drmVersionPtr v) {
    if (!v) return;
    free(v->name);
    free(v->date);
    free(v->desc);
    free(v);
}

int drmIsKMS(int fd) {
    (void)fd;
    return 0; /* no display controller here */
}

int drmGetCap(int fd, uint64_t capability, uint64_t *value) {
    WITH_DEV(fd, return -1, (void)d);
    switch (capability) {
    case DRM_CAP_SYNCOBJ: *value = 1; return 0;
    case DRM_CAP_SYNCOBJ_TIMELINE: *value = 0; return 0;
    default: *value = 0; return 0;
    }
}

/* ---- msm commands, GEM close, mapping ---- */
int drmCommandWrite(int fd, unsigned long index, void *data, unsigned long size) {
    int rc = 0;
    WITH_DEV(fd, return -EBADF, rc = malum_msm_command(d, (uint32_t)index, data, size));
    return neg_("drmCommand", index, rc);
}
int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size) {
    return drmCommandWrite(fd, index, data, size);
}
int drmCommandRead(int fd, unsigned long index, void *data, unsigned long size) {
    return drmCommandWrite(fd, index, data, size);
}

int drmIoctl(int fd, unsigned long request, void *arg) {
    int rc = -ENOTTY;
    WITH_DEV(fd, return -1, {
        if (request == DRM_IOCTL_GEM_CLOSE && arg) rc = malum_msm_gem_close(d, ((struct drm_gem_close *)arg)->handle);
    });
    return m1_("drmIoctl", request, rc);
}

void *drmMalumMap(int fd, uint64_t offset, uint64_t size) {
    void *p = NULL;
    WITH_DEV(fd, return NULL, p = malum_msm_mmap(d, offset, size));
    if (!p) errno = EINVAL;
    return p;
}

int drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd) {
    (void)fd, (void)handle, (void)flags, (void)prime_fd;
    errno = EOPNOTSUPP; /* our buffers are not shared with others */
    return -1;
}
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle) {
    const uint32_t surface = surface_of(prime_fd);
    int rc = -EINVAL;
    WITH_DEV(fd, return -1, if (surface) rc = malum_msm_import_surface(d, surface, handle));
    return m1(rc);
}

int drmMalumSurfaceFD(uint32_t surface) {
    if (!surface) {
        errno = EINVAL;
        return -1;
    }
    const int fd = open(MALUM_NODE, O_RDWR | O_CLOEXEC);
    if (fd >= 0 && lseek(fd, (off_t)(SURFACE_TAG << 32 | surface), SEEK_SET) >= 0 && surface_of(fd) == surface)
        return fd;
    const int err = fd < 0 ? errno : ENOTSUP; /* a node without an offset cannot carry the id */
    if (fd >= 0) close(fd);
    errno = err;
    return -1;
}

uint64_t drmMalumBoSize(int fd, uint32_t handle) {
    uint64_t size = 0;
    int rc = 0;
    WITH_DEV(fd, return 0, rc = malum_msm_bo_size(d, handle, &size));
    return m1(rc) == 0 ? size : 0;
}

/* ---- syncobjs ---- */
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle) {
    int rc = 0;
    WITH_DEV(fd, return -1, rc = malum_syncobj_create(d, flags, handle));
    return m1(rc);
}
int drmSyncobjDestroy(int fd, uint32_t handle) {
    int rc = 0;
    WITH_DEV(fd, return -1, rc = malum_syncobj_destroy(d, handle));
    return m1(rc);
}
int drmSyncobjReset(int fd, const uint32_t *handles, uint32_t count) {
    int rc = 0;
    WITH_DEV(fd, return -1, rc = malum_syncobj_reset(d, handles, count));
    return m1(rc);
}
int drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t count) {
    int rc = 0;
    WITH_DEV(fd, return -1, rc = malum_syncobj_signal(d, handles, count));
    return m1(rc);
}
/* Waits in slices of at most 1 ms with the lock dropped in between: another thread's submission (or signal)
 * that this wait depends on (WAIT_FOR_SUBMIT) must be able to get in. */
int drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t timeout_nsec, unsigned flags,
                   uint32_t *first_signaled) {
    for (;;) {
        int rc = 0;
        int64_t now = 0;
        WITH_DEV(fd, return -EBADF, {
            now = (int64_t)g_backend.now_ns(g_backend.ctx);
            const int64_t slice = timeout_nsec - now > 1000000 ? now + 1000000 : timeout_nsec;
            rc = malum_syncobj_wait(d, handles, count, slice, flags, first_signaled);
        });
        if (rc != -ETIME || timeout_nsec - now <= 1000000) return neg(rc);
    }
}

/* Unsupported: timelines (the capability says 0), fd import/export, transfer between syncobjs. */
int drmSyncobjTimelineSignal(int fd, const uint32_t *h, uint64_t *p, uint32_t n) {
    (void)fd, (void)h, (void)p, (void)n;
    errno = EOPNOTSUPP;
    return -1;
}
int drmSyncobjTimelineWait(int fd, uint32_t *h, uint64_t *p, unsigned n, int64_t t, unsigned f, uint32_t *first) {
    (void)fd, (void)h, (void)p, (void)n, (void)t, (void)f, (void)first;
    errno = EOPNOTSUPP;
    return -EOPNOTSUPP;
}
int drmSyncobjQuery2(int fd, uint32_t *h, uint64_t *p, uint32_t n, uint32_t f) {
    (void)fd, (void)h, (void)p, (void)n, (void)f;
    errno = EOPNOTSUPP;
    return -1;
}
int drmSyncobjQuery(int fd, uint32_t *h, uint64_t *p, uint32_t n) { return drmSyncobjQuery2(fd, h, p, n, 0); }
int drmSyncobjTransfer(int fd, uint32_t dh, uint64_t dp, uint32_t sh, uint64_t sp, uint32_t f) {
    (void)fd, (void)dh, (void)dp, (void)sh, (void)sp, (void)f;
    errno = EOPNOTSUPP;
    return -1;
}
int drmSyncobjHandleToFD(int fd, uint32_t h, int *obj_fd) {
    (void)fd, (void)h, (void)obj_fd;
    errno = EOPNOTSUPP;
    return -1;
}
int drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *h) {
    (void)fd, (void)obj_fd, (void)h;
    errno = EOPNOTSUPP;
    return -1;
}
int drmSyncobjImportSyncFile(int fd, uint32_t h, int sync_file_fd) {
    (void)fd, (void)h, (void)sync_file_fd;
    errno = EOPNOTSUPP;
    return -1;
}
int drmSyncobjExportSyncFile(int fd, uint32_t h, int *sync_file_fd) {
    (void)fd, (void)h, (void)sync_file_fd;
    errno = EOPNOTSUPP;
    return -1;
}
