// Host checks for malum-vk/libdrm_malum.c: all descriptors of the /dev/null node share one connection of the
// process (a kernel client slot is scarce), an import lives until the last descriptor that made it closes it, a
// lost connection is replaced for new descriptors, other descriptors are refused; libdrm return conventions.
// Backend: tests/turnip_fake_backend.cpp (the real service on the fake CP).
#include "libdrm_malum.h"
#include "malum_msm.h"
#include "msm_drm_uapi.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <initializer_list>
#include <sys/ioccom.h>
#include <unistd.h>

extern "C" {
/* the libdrm entry points under test (xf86drm.h is not needed for these few) */
struct _drmVersion {
    int version_major, version_minor, version_patchlevel, name_len;
    char *name;
    int date_len;
    char *date;
    int desc_len;
    char *desc;
};
_drmVersion *drmGetVersion(int fd);
void drmFreeVersion(_drmVersion *v);
int drmGetDevices2(uint32_t flags, void *devices[], int max);
void drmFreeDevices(void *devices[], int count);
int drmCommandWriteRead(int fd, unsigned long index, void *data, unsigned long size);
int drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle);
int drmSyncobjWait(int fd, uint32_t *handles, unsigned count, int64_t timeout, unsigned flags, uint32_t *first);
int drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle);
int drmGetCap(int fd, uint64_t capability, uint64_t *value);
int drmSyncobjTimelineSignal(int fd, const uint32_t *h, uint64_t *p, uint32_t n);
int drmIoctl(int fd, unsigned long request, void *arg);
}

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

/* tests/turnip_fake_backend.cpp */
extern "C" void malum_fake_surface(uint64_t bytes);
extern "C" int malum_fake_surface_refs(void);
extern "C" uint32_t malum_fake_opens(void);
extern "C" void malum_fake_stall(void);
extern "C" void malum_fake_hang(void);
extern "C" void malum_fake_heal(void);
extern "C" uint32_t malum_fake_open_now(void);
extern "C" void malum_fake_refuse(int err);

struct drm_gem_close {
    uint32_t handle, pad;
};
#define DRM_IOCTL_GEM_CLOSE _IOW('d', 0x09, drm_gem_close)

namespace {

uint32_t new_bo(int fd) {
    drm_msm_gem_new a{4096, MSM_BO_WC, 0};
    return drmCommandWriteRead(fd, DRM_MSM_GEM_NEW, &a, sizeof a) == 0 ? a.handle : 0;
}

bool descriptors() {
    void *devs[4] = {};
    CHECK(drmGetDevices2(0, devs, 4) == 1);
    drmFreeDevices(devs, 1);
    const int a = open("/dev/null", O_RDWR), b = open("/dev/null", O_RDWR);
    CHECK(a >= 0 && b >= 0);
    _drmVersion *v = drmGetVersion(a);
    CHECK(v && v->name_len == 3 && v->name[0] == 'm');
    drmFreeVersion(v);
    CHECK(fcntl(a, F_GETFL) & O_NONBLOCK); /* the description is marked */
    /* one connection: handles are unique across the descriptors */
    const uint32_t ha = new_bo(a), hb = new_bo(b);
    CHECK(ha != 0 && hb != 0 && ha != hb);
    CHECK(malum_fake_opens() == 1);
    /* a reused number after close is attached again, to the same connection */
    close(a);
    const int a2 = open("/dev/null", O_RDWR);
    CHECK(a2 == a);
    const uint32_t hc = new_bo(a2);
    CHECK(hc != 0 && hc != ha && hc != hb && malum_fake_opens() == 1);
    /* many more descriptors than the table holds, each closed again: no slot, no connection is used up */
    /* also with numbers that differ, so that the closed ones' entries have to be swept when the table is full */
    for (int i = 0; i < 200; ++i) {
        const int fd = open("/dev/null", O_RDWR), high = fcntl(fd, F_DUPFD, 100 + i);
        CHECK(high >= 100 && drmGetVersion(high));
        close(fd);
        close(high);
    }
    CHECK(malum_fake_opens() == 1);
    /* not the node: refused */
    int p[2];
    CHECK(pipe(p) == 0);
    drm_msm_param prm{MSM_PIPE_3D0, MSM_PARAM_GPU_ID, 0, 0, 0};
    CHECK(drmCommandWriteRead(p[0], DRM_MSM_GET_PARAM, &prm, sizeof prm) == -EBADF);
    CHECK(drmGetVersion(p[0]) == nullptr);
    CHECK(drmCommandWriteRead(b, DRM_MSM_GET_PARAM, &prm, sizeof prm) == 0 && prm.value == 690);
    close(p[0]);
    close(p[1]);
    close(a2);
    close(b);
    std::printf("PASS descriptors\n");
    return true;
}

bool conventions() {
    const int fd = open("/dev/null", O_RDWR);
    uint32_t s = 0, first = 0;
    CHECK(drmSyncobjCreate(fd, 0, &s) == 0 && s != 0);
    errno = 0;
    CHECK(drmSyncobjWait(fd, &s, 1, 0, 0, &first) == -EINVAL && errno == EINVAL); /* -errno style */
    CHECK(drmSyncobjCreate(fd, 1, &s) == 0);
    CHECK(drmSyncobjWait(fd, &s, 1, 0, 0, &first) == 0);
    errno = 0;
    CHECK(drmSyncobjTimelineSignal(fd, &s, nullptr, 1) == -1 && errno == EOPNOTSUPP); /* -1 + errno style */
    drm_msm_param bad{MSM_PIPE_3D0, MSM_PARAM_VA_START, 0, 0, 0};
    errno = 0;
    CHECK(drmCommandWriteRead(fd, DRM_MSM_GET_PARAM, &bad, sizeof bad) == -EINVAL && errno == EINVAL);
    close(fd);
    std::printf("PASS conventions\n");
    return true;
}

/* a surface travels as a descriptor that carries its id */
bool surfaces() {
    const int a = open("/dev/null", O_RDWR), b = open("/dev/null", O_RDWR);
    uint32_t ha = 0, h = 0, hb = 0;
    malum_fake_surface(5 * 4096);
    errno = 0;
    CHECK(drmMalumSurfaceFD(0) == -1 && errno == EINVAL);
    int s = drmMalumSurfaceFD(7);
    CHECK(s >= 0 && (fcntl(s, F_GETFD) & FD_CLOEXEC) && malum_fake_surface_refs() == 0);
    CHECK(drmPrimeFDToHandle(a, s, &ha) == 0 && ha != 0 && drmMalumBoSize(a, ha) == 5 * 4096);
    /* again, through a duplicate and through a second descriptor: the same buffer */
    const int d = dup(s), s2 = drmMalumSurfaceFD(7);
    CHECK(drmPrimeFDToHandle(a, d, &h) == 0 && h == ha && drmPrimeFDToHandle(a, s2, &h) == 0 && h == ha);
    CHECK(malum_fake_surface_refs() == 1);
    /* a second device descriptor imports it too: the same buffer, one kernel reference */
    CHECK(drmPrimeFDToHandle(b, s, &hb) == 0 && hb == ha && malum_fake_surface_refs() == 1);
    close(s);
    close(d);
    close(s2);
    /* it ends with the last descriptor that closes it */
    drm_gem_close gone{ha, 0};
    CHECK(drmIoctl(a, DRM_IOCTL_GEM_CLOSE, &gone) == 0 && malum_fake_surface_refs() == 1);
    CHECK(drmMalumBoSize(b, ha) == 5 * 4096);
    CHECK(drmIoctl(b, DRM_IOCTL_GEM_CLOSE, &gone) == 0 && malum_fake_surface_refs() == 0);
    CHECK(drmMalumBoSize(b, ha) == 0);
    /* an unknown surface; descriptors that name none; no device */
    s = drmMalumSurfaceFD(8);
    errno = 0;
    CHECK(drmPrimeFDToHandle(a, s, &h) == -1 && errno == ENOENT);
    errno = 0;
    CHECK(drmPrimeFDToHandle(s, s, &h) == -1 && errno == EBADF); /* a surface's descriptor is not a device */
    close(s);
    int p[2];
    CHECK(pipe(p) == 0);
    for (const int bad : {b, p[0], -1}) {
        errno = 0;
        CHECK(drmPrimeFDToHandle(a, bad, &h) == -1 && errno == EINVAL);
    }
    s = drmMalumSurfaceFD(7);
    errno = 0;
    CHECK(drmPrimeFDToHandle(p[0], s, &h) == -1 && errno == EBADF);
    CHECK(drmPrimeFDToHandle(a, s, nullptr) == -1);
    close(s);
    close(p[0]);
    close(p[1]);
    close(a);
    close(b);
    std::printf("PASS surfaces\n");
    return true;
}

/* after a hang the kernel refuses the client for good: new descriptors get a fresh one */
bool lost_connection() {
    const int fd = open("/dev/null", O_RDWR);
    drm_msm_submitqueue q{};
    CHECK(drmCommandWriteRead(fd, DRM_MSM_SUBMITQUEUE_NEW, &q, sizeof q) == 0);
    drm_msm_gem_submit_bo bo{MSM_SUBMIT_BO_READ, new_bo(fd), 0};
    drm_msm_gem_submit_cmd cmd{};
    cmd.type = MSM_SUBMIT_CMD_BUF;
    cmd.size = 8;
    drm_msm_gem_submit s{};
    s.flags = MSM_PIPE_3D0;
    s.queueid = q.id;
    s.nr_bos = 1;
    s.bos = reinterpret_cast<uintptr_t>(&bo);
    s.nr_cmds = 1;
    s.cmds = reinterpret_cast<uintptr_t>(&cmd);
    malum_fake_stall();
    CHECK(drmCommandWriteRead(fd, DRM_MSM_GEM_SUBMIT, &s, sizeof s) == 0);
    const uint32_t before = malum_fake_opens();
    malum_fake_hang();
    CHECK(drmCommandWriteRead(fd, DRM_MSM_GEM_SUBMIT, &s, sizeof s) == -EIO);
    const int next = open("/dev/null", O_RDWR);
    CHECK(drmGetVersion(next) && malum_fake_opens() == before + 1);
    close(next);
    close(fd);
    std::printf("PASS lost_connection\n");
    return true;
}

/* A program that makes a new device after each loss (as the desktop has to): every one gets a connection that
 * works, and the lost ones are given back, also when the closed descriptors' numbers are not used again. */
bool recovers_again_and_again() {
    malum_fake_heal(); /* from the hang above */
    for (int round = 0; round < 12; ++round) {
        const int low = open("/dev/null", O_RDWR), fd = fcntl(low, F_DUPFD, 300 + round);
        close(low);
        drm_msm_submitqueue q{};
        CHECK(drmCommandWriteRead(fd, DRM_MSM_SUBMITQUEUE_NEW, &q, sizeof q) == 0);
        drm_msm_gem_submit_bo bo{MSM_SUBMIT_BO_READ, new_bo(fd), 0};
        drm_msm_gem_submit_cmd cmd{};
        cmd.type = MSM_SUBMIT_CMD_BUF;
        cmd.size = 8;
        drm_msm_gem_submit s{};
        s.flags = MSM_PIPE_3D0;
        s.queueid = q.id;
        s.nr_bos = 1;
        s.bos = reinterpret_cast<uintptr_t>(&bo);
        s.nr_cmds = 1;
        s.cmds = reinterpret_cast<uintptr_t>(&cmd);
        CHECK(drmCommandWriteRead(fd, DRM_MSM_GEM_SUBMIT, &s, sizeof s) == 0);
        malum_fake_stall();
        CHECK(drmCommandWriteRead(fd, DRM_MSM_GEM_SUBMIT, &s, sizeof s) == 0);
        malum_fake_hang();
        CHECK(drmCommandWriteRead(fd, DRM_MSM_GEM_SUBMIT, &s, sizeof s) == -EIO);
        close(fd);
        malum_fake_heal();
        CHECK(malum_fake_open_now() <= 2);
    }
    std::printf("PASS recovers_again_and_again\n");
    return true;
}

/* why the kernel refused reaches the caller */
bool refused() {
    malum_drm_set_backend(nullptr); /* drops the connection */
    malum_fake_refuse(ENOSPC);
    const int fd = open("/dev/null", O_RDWR);
    errno = 0;
    CHECK(drmGetVersion(fd) == nullptr && errno == ENOSPC);
    drm_msm_param prm{MSM_PIPE_3D0, MSM_PARAM_GPU_ID, 0, 0, 0};
    errno = 0;
    CHECK(drmCommandWriteRead(fd, DRM_MSM_GET_PARAM, &prm, sizeof prm) == -ENOSPC && errno == ENOSPC);
    malum_fake_refuse(0);
    CHECK(drmCommandWriteRead(fd, DRM_MSM_GET_PARAM, &prm, sizeof prm) == 0);
    close(fd);
    std::printf("PASS refused\n");
    return true;
}

} // namespace

int main() {
    if (!(descriptors() && conventions() && surfaces() && lost_connection() && recovers_again_and_again() && refused())) return 1;
    std::printf("PASS libdrm_malum\n");
    return 0;
}
