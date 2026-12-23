// Host checks for malum-vk/libdrm_malum.c: descriptors of the /dev/null node get their own connection, a reused
// descriptor number after close gets a fresh one, other descriptors are refused; libdrm return conventions.
// Backend: tests/turnip_fake_backend.cpp (the real service on the fake CP).
#include "libdrm_malum.h"
#include "malum_msm.h"
#include "msm_drm_uapi.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <initializer_list>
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
    /* separate connections: the same first handle on both */
    const uint32_t ha = new_bo(a), hb = new_bo(b);
    CHECK(ha != 0 && ha == hb);
    CHECK(new_bo(a) != ha);
    /* a reused number after close is a new connection, not the old one */
    close(a);
    const int a2 = open("/dev/null", O_RDWR);
    CHECK(a2 == a);
    CHECK(new_bo(a2) == ha);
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
    CHECK(new_bo(b) != 0); /* so that the two connections number differently */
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
    /* another connection has its own */
    CHECK(drmPrimeFDToHandle(b, s, &hb) == 0 && hb != ha && malum_fake_surface_refs() == 2);
    CHECK(drmMalumBoSize(a, hb) == 0);
    /* the import does not need the descriptor any more */
    close(s);
    close(d);
    close(s2);
    CHECK(drmMalumBoSize(a, ha) == 5 * 4096);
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

} // namespace

int main() {
    if (!(descriptors() && conventions() && surfaces())) return 1;
    std::printf("PASS libdrm_malum\n");
    return 0;
}
