// Host checks for malum-vk/libdrm_malum.c: descriptors of the /dev/null node get their own connection, a reused
// descriptor number after close gets a fresh one, other descriptors are refused; libdrm return conventions.
// Backend: tests/turnip_fake_backend.cpp (the real service on the fake CP).
#include "libdrm_malum.h"
#include "malum_msm.h"
#include "msm_drm_uapi.h"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>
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
int drmSyncobjTimelineSignal(int fd, const uint32_t *h, uint64_t *p, uint32_t n);
}

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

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

} // namespace

int main() {
    if (!(descriptors() && conventions())) return 1;
    std::printf("PASS libdrm_malum\n");
    return 0;
}
