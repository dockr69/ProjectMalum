// Host checks for malum-vk/malum_msm.c, end to end: msm commands -> the shim -> a690uc::dispatch (the kernel's
// method table) -> the service, queue and ring -> the fake CP of gpu_a690_fakes.hpp.
#include "gpu_a690_fakes.hpp"
#include "gpu_a690_uc.hpp"
#include "malum_msm.h"
#include "msm_drm_uapi.h"

#include <cerrno>
#include <cstdio>
#include <map>
#include <vector>

using namespace fake;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

/* ---- the fake connection: one service client, buffers backed by host memory when mapped ---- */
struct Conn {
    Service *svc;
    uint32_t client;
    std::map<uint32_t, std::vector<uint8_t>> mem;
    int maps = 0, unmaps = 0;
    uint32_t calls[8] = {};
};

/* what other programs do while this one sleeps */
void (*g_meanwhile)();
uint32_t sleep_cb(void *, uint32_t us) {
    delay_us(nullptr, us); /* runs the CP, as time passing on the board would */
    if (g_meanwhile) g_meanwhile();
    return us;
}

uint32_t call(void *ctx, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t *nout,
              const void *sin, size_t sin_size) {
    Conn &c = *static_cast<Conn *>(ctx);
    if (sel < 8) ++c.calls[sel];
    malum::a690uc::Call k{sel, in, nin, out, nout ? *nout : 0, sin, sin_size, nullptr, sleep_cb};
    const int rc = malum::a690uc::dispatch(*c.svc, c.client, k);
    if (nout) *nout = k.nout;
    return malum::a690uc::to_ioreturn(rc);
}
void *map(void *ctx, uint32_t handle, uint64_t *size) {
    Conn &c = *static_cast<Conn *>(ctx);
    malum::a690vm::BoInfo bi{};
    if (c.svc->gem_info(c.client, handle, bi) != kOk) return nullptr;
    auto &m = c.mem[handle];
    m.assign(bi.size, 0);
    ++c.maps;
    *size = bi.size;
    return m.data();
}
void unmap(void *ctx, uint32_t handle, void *) {
    ++static_cast<Conn *>(ctx)->unmaps;
    static_cast<Conn *>(ctx)->mem.erase(handle);
}
uint64_t now_ns(void *) { return g_now * 1000u; }
void sleep_us(void *, uint32_t us) { sleep_cb(nullptr, us); }

const malum_conn_ops kOps{call, map, unmap, now_ns, sleep_us};

struct Env {
    Fixture f;
    Conn conn;
    malum_msm *dev = nullptr;
    Env() {
        conn.svc = f.svc.get();
        f.svc->open(conn.client);
        dev = malum_msm_create(&kOps, &conn);
    }
    ~Env() {
        malum_msm_destroy(dev);
        f.svc->shutdown();
    }
};

int get_param(malum_msm *d, uint32_t p, uint64_t &v, uint32_t pipe = MSM_PIPE_3D0) {
    drm_msm_param a{pipe, p, 0, 0, 0};
    const int rc = malum_msm_command(d, DRM_MSM_GET_PARAM, &a, sizeof a);
    v = a.value;
    return rc;
}
uint32_t gem_new(malum_msm *d, uint64_t size, uint32_t flags, int *rc = nullptr) {
    drm_msm_gem_new a{size, flags, 0};
    const int r = malum_msm_command(d, DRM_MSM_GEM_NEW, &a, sizeof a);
    if (rc) *rc = r;
    return r == 0 ? a.handle : 0;
}
int gem_info(malum_msm *d, uint32_t h, uint32_t what, uint64_t &v) {
    drm_msm_gem_info a{h, what, 0, 0, 0};
    const int rc = malum_msm_command(d, DRM_MSM_GEM_INFO, &a, sizeof a);
    v = a.value;
    return rc;
}
drm_msm_timespec abs_in(uint64_t ns) {
    const uint64_t t = g_now * 1000u + ns;
    return drm_msm_timespec{int64_t(t / 1000000000u), int64_t(t % 1000000000u)};
}
int submit(malum_msm *d, std::vector<drm_msm_gem_submit_bo> bos, std::vector<drm_msm_gem_submit_cmd> cmds,
           uint32_t &fence, uint32_t flags = 0, uint32_t queue = 0, std::vector<drm_msm_syncobj> in = {},
           std::vector<drm_msm_syncobj> out = {}) {
    drm_msm_gem_submit s{};
    s.flags = flags | MSM_PIPE_3D0;
    s.nr_bos = uint32_t(bos.size());
    s.nr_cmds = uint32_t(cmds.size());
    s.bos = uint64_t(uintptr_t(bos.data()));
    s.cmds = uint64_t(uintptr_t(cmds.data()));
    s.queueid = queue;
    s.in_syncobjs = uint64_t(uintptr_t(in.data()));
    s.out_syncobjs = uint64_t(uintptr_t(out.data()));
    s.nr_in_syncobjs = uint32_t(in.size());
    s.nr_out_syncobjs = uint32_t(out.size());
    s.syncobj_stride = sizeof(drm_msm_syncobj);
    const int rc = malum_msm_command(d, DRM_MSM_GEM_SUBMIT, &s, sizeof s);
    fence = s.fence;
    return rc;
}
drm_msm_gem_submit_cmd buf(uint32_t idx, uint32_t bytes, uint32_t type = MSM_SUBMIT_CMD_BUF) {
    drm_msm_gem_submit_cmd c{};
    c.type = type;
    c.submit_idx = idx;
    c.size = bytes;
    return c;
}

bool params() {
    Env e;
    uint64_t v = 0;
    CHECK(get_param(e.dev, MSM_PARAM_GPU_ID, v) == 0 && v == 690);
    CHECK(get_param(e.dev, MSM_PARAM_CHIP_ID, v) == 0 && v == 0x06090000u);
    CHECK(get_param(e.dev, MSM_PARAM_GMEM_SIZE, v) == 0 && v == 4u << 20);
    CHECK(get_param(e.dev, MSM_PARAM_GMEM_BASE, v) == 0 && v == 0);
    CHECK(get_param(e.dev, MSM_PARAM_PRIORITIES, v) == 0 && v == 1);
    CHECK(get_param(e.dev, MSM_PARAM_FAULTS, v) == 0 && v == 0);
    CHECK(get_param(e.dev, MSM_PARAM_SUSPENDS, v) == 0 && v == 0);
    /* hidden: Turnip keeps the kernel's addresses (GET_IOVA, no SET_IOVA) */
    CHECK(get_param(e.dev, MSM_PARAM_VA_START, v) == -EINVAL && get_param(e.dev, MSM_PARAM_VA_SIZE, v) == -EINVAL);
    CHECK(get_param(e.dev, MSM_PARAM_RAYTRACING, v) == -EINVAL);
    CHECK(get_param(e.dev, MSM_PARAM_GPU_ID, v, 0x11) == -EINVAL); /* only pipe 3D0 */
    drm_msm_param p{MSM_PIPE_3D0, MSM_PARAM_GPU_ID, 0, 0, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GET_PARAM, &p, sizeof p - 4) == -EINVAL); /* wrong structure size */
    drm_msm_param en{MSM_PIPE_3D0, MSM_PARAM_EN_VM_BIND, 1, 0, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_SET_PARAM, &en, sizeof en) == -EINVAL); /* no VM_BIND */
    CHECK(malum_msm_command(e.dev, DRM_MSM_VM_BIND, &en, sizeof en) == -EINVAL);
    std::printf("PASS params\n");
    return true;
}

bool buffers() {
    Env e;
    int rc = 0;
    const uint32_t h = gem_new(e.dev, 5000, MSM_BO_WC | MSM_BO_NO_SHARE, &rc);
    CHECK(rc == 0 && h != 0);
    uint64_t iova = 0, off = 0, flags = 0;
    CHECK(gem_info(e.dev, h, MSM_INFO_GET_IOVA, iova) == 0 && iova >= 0x100000000ull);
    CHECK(gem_info(e.dev, h, MSM_INFO_GET_FLAGS, flags) == 0 && flags == MSM_BO_WC);
    CHECK(gem_info(e.dev, h, MSM_INFO_GET_OFFSET, off) == 0 && off != 0 && (off & 0xfff) == 0);
    auto *p = static_cast<uint8_t *>(malum_msm_mmap(e.dev, off, 8192));
    CHECK(p != nullptr && e.conn.maps == 1);
    p[8191] = 7;                                       /* the whole page-rounded buffer */
    CHECK(malum_msm_mmap(e.dev, off, 8192) == p && e.conn.maps == 1); /* one mapping per buffer */
    CHECK(malum_msm_mmap(e.dev, off, 8193) == nullptr);              /* larger than the buffer */
    CHECK(malum_msm_mmap(e.dev, off + 4096, 4096) == nullptr);       /* not a token */
    drm_msm_gem_info nm{h, MSM_INFO_SET_NAME, 0, 0, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_INFO, &nm, sizeof nm) == 0); /* accepted, ignored */
    drm_msm_gem_info si{h, MSM_INFO_SET_IOVA, 0x200000000ull, 0, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_INFO, &si, sizeof si) == -EINVAL);
    CHECK(gem_new(e.dev, 4096, MSM_BO_CACHED_COHERENT, &rc) == 0 && rc == -EINVAL);
    CHECK(gem_new(e.dev, 4096, 0x100, &rc) == 0 && rc == -EINVAL); /* unknown flag */
    CHECK(gem_new(e.dev, 4096, MSM_BO_SCANOUT | MSM_BO_GPU_READONLY | MSM_BO_CACHED, &rc) != 0 && rc == 0);
    drm_msm_gem_madvise mv{h, MSM_MADV_DONTNEED, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_MADVISE, &mv, sizeof mv) == 0 && mv.retained == 1);
    CHECK(malum_msm_gem_close(e.dev, h) == 0 && e.conn.unmaps == 1);
    CHECK(gem_info(e.dev, h, MSM_INFO_GET_IOVA, iova) == -ENOENT);
    CHECK(malum_msm_gem_close(e.dev, h) == -ENOENT);
    std::printf("PASS buffers\n");
    return true;
}

bool submit_and_wait() {
    Env e;
    const uint32_t cmd = gem_new(e.dev, 4096, MSM_BO_WC), dst = gem_new(e.dev, 4096, MSM_BO_WC);
    CHECK(cmd && dst);
    uint32_t fence = 0;
    const uint32_t ibs0 = g_ibs;
    CHECK(submit(e.dev, {{MSM_SUBMIT_BO_READ, cmd, 0}, {MSM_SUBMIT_BO_WRITE, dst, 0}}, {buf(0, 64)}, fence) == 0);
    CHECK(fence != 0 && g_ibs == ibs0 + 1);
    drm_msm_wait_fence w{fence, 0, abs_in(1000000), 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_WAIT_FENCE, &w, sizeof w) == 0);
    drm_msm_gem_cpu_prep cp{dst, MSM_PREP_READ, abs_in(1000000)};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_CPU_PREP, &cp, sizeof cp) == 0);
    drm_msm_gem_cpu_fini cf{dst};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_CPU_FINI, &cf, sizeof cf) == 0);
    /* a job that never finishes: NOSYNC is -EBUSY at once, waits run into their deadline */
    g_hung = true;
    CHECK(submit(e.dev, {{0, cmd, 0}, {MSM_SUBMIT_BO_WRITE, dst, 0}}, {buf(0, 64)}, fence) == 0);
    drm_msm_gem_cpu_prep ns{dst, MSM_PREP_READ | MSM_PREP_NOSYNC, abs_in(0)};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_CPU_PREP, &ns, sizeof ns) == -EBUSY);
    drm_msm_wait_fence w2{fence, 0, abs_in(300000), 0};
    const uint64_t t0 = g_now;
    CHECK(malum_msm_command(e.dev, DRM_MSM_WAIT_FENCE, &w2, sizeof w2) == -ETIMEDOUT);
    CHECK(g_now - t0 >= 300 && g_now - t0 < 400);
    drm_msm_gem_cpu_prep cp2{dst, MSM_PREP_WRITE, abs_in(100000)};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_CPU_PREP, &cp2, sizeof cp2) == -ETIMEDOUT);
    drm_msm_gem_cpu_prep other{cmd, MSM_PREP_READ | MSM_PREP_NOSYNC, abs_in(0)}; /* listed: busy too */
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_CPU_PREP, &other, sizeof other) == -EBUSY);
    drm_msm_wait_fence bad{fence + 5, 0, abs_in(0), 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_WAIT_FENCE, &bad, sizeof bad) == -EINVAL); /* never issued */
    g_hung = false;
    run_cp();
    std::printf("PASS submit_and_wait\n");
    return true;
}

bool submit_shapes() {
    Env e;
    const uint32_t cmd = gem_new(e.dev, 4096, MSM_BO_WC), tgt = gem_new(e.dev, 4096, MSM_BO_WC);
    uint32_t fence = 0;
    const uint32_t ibs0 = g_ibs, submits0 = e.conn.calls[kMalumSubmit];
    /* 20 cmd buffers: two kernel submissions in order, the last fence answers */
    std::vector<drm_msm_gem_submit_cmd> many(20, buf(0, 16));
    many[3] = buf(1, 32, MSM_SUBMIT_CMD_IB_TARGET_BUF); /* reached from another IB, not run from the ring */
    CHECK(submit(e.dev, {{0, cmd, 0}, {0, tgt, 0}}, many, fence) == 0);
    CHECK(g_ibs == ibs0 + 19 && e.conn.calls[kMalumSubmit] == submits0 + 2);
    uint64_t v = 0;
    drm_msm_wait_fence w{fence, 0, abs_in(0), 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_WAIT_FENCE, &w, sizeof w) == 0);
    (void)v;
    /* rejected before the kernel sees anything */
    const uint32_t s0 = e.conn.calls[kMalumSubmit];
    auto rel = buf(0, 16);
    rel.nr_relocs = 1;
    CHECK(submit(e.dev, {{0, cmd, 0}}, {rel}, fence) == -EINVAL);                       /* relocs */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(1, 16)}, fence) == -EINVAL);                /* index outside bos */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 15)}, fence) == -EINVAL);                /* not whole dwords */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 0)}, fence) == -EINVAL);                 /* empty */
    CHECK(submit(e.dev, {{0, 777, 0}}, {buf(0, 16)}, fence) == -ENOENT);                /* unknown buffer */
    CHECK(submit(e.dev, {{0x80, cmd, 0}}, {buf(0, 16)}, fence) == -EINVAL);             /* unknown bo flag */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, MSM_SUBMIT_FENCE_FD_OUT) == -EINVAL);
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, MSM_SUBMIT_SUDO) == -EINVAL);
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, 0, 9) == -ENOENT);          /* no such queue */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16, MSM_SUBMIT_CMD_IB_TARGET_BUF)}, fence) == -EINVAL); /* nothing */
    auto off = buf(0, 16);
    off.submit_offset = 4096 - 8; /* runs past the buffer */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {off}, fence) == -EINVAL);
    CHECK(e.conn.calls[kMalumSubmit] == s0);
    /* submit queues: ids from 1, 0 is the default; closing one makes it unknown */
    drm_msm_submitqueue q{0, 0, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_SUBMITQUEUE_NEW, &q, sizeof q) == 0 && q.id == 1);
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, 0, q.id) == 0);
    drm_msm_submitqueue bad{0, 1, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_SUBMITQUEUE_NEW, &bad, sizeof bad) == -EINVAL); /* prio >= 1 */
    drm_msm_submitqueue vmb{MSM_SUBMITQUEUE_VM_BIND, 0, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_SUBMITQUEUE_NEW, &vmb, sizeof vmb) == -EINVAL);
    uint32_t faults = 77;
    drm_msm_submitqueue_query qq{uint64_t(uintptr_t(&faults)), q.id, MSM_SUBMITQUEUE_PARAM_FAULTS, 4, 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_SUBMITQUEUE_QUERY, &qq, sizeof qq) == 0 && faults == 0);
    uint32_t id = q.id;
    CHECK(malum_msm_command(e.dev, DRM_MSM_SUBMITQUEUE_CLOSE, &id, sizeof id) == 0);
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, 0, q.id) == -ENOENT);
    CHECK(malum_msm_command(e.dev, DRM_MSM_SUBMITQUEUE_CLOSE, &id, sizeof id) == -ENOENT);
    std::printf("PASS submit_shapes\n");
    return true;
}

bool syncobjs() {
    Env e;
    const uint32_t cmd = gem_new(e.dev, 4096, MSM_BO_WC);
    uint32_t a = 0, b = 0, sig = 0, first = 9, fence = 0;
    CHECK(malum_syncobj_create(e.dev, 0, &a) == 0 && malum_syncobj_create(e.dev, 0, &b) == 0);
    CHECK(malum_syncobj_create(e.dev, 1 /* SIGNALED */, &sig) == 0 && a && b && sig && a != b);
    const int64_t soon = int64_t(g_now * 1000u + 100000);
    CHECK(malum_syncobj_wait(e.dev, &sig, 1, soon, 0, &first) == 0 && first == 0);
    CHECK(malum_syncobj_wait(e.dev, &a, 1, soon, 0, &first) == -EINVAL); /* no fence and no WAIT_FOR_SUBMIT */
    const uint64_t t0 = g_now;
    CHECK(malum_syncobj_wait(e.dev, &a, 1, int64_t(g_now * 1000u + 200000), 2 /* FOR_SUBMIT */, &first) == -ETIME);
    CHECK(g_now - t0 >= 200);
    /* an in-syncobj without a fence cannot be waited for */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, MSM_SUBMIT_SYNCOBJ_IN, 0, {{a, 0, 0}}) == -EINVAL);
    /* out: the syncobj carries the submission's fence */
    g_lazy = true;
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, MSM_SUBMIT_SYNCOBJ_OUT, 0, {}, {{a, 0, 0}}) == 0);
    const uint32_t ab[2] = {a, sig};
    CHECK(malum_syncobj_wait(e.dev, ab, 2, 0, 0, &first) == 0 && first == 1); /* any: the signaled one */
    CHECK(malum_syncobj_wait(e.dev, ab, 2, 0, 1 /* ALL */, &first) == -ETIME); /* a still runs, no time */
    CHECK(malum_syncobj_wait(e.dev, ab, 2, int64_t(g_now * 1000u + 1000000), 1, &first) == 0); /* sleeping ran it */
    g_lazy = false;
    /* in with RESET: ordered on the one queue, and reset afterwards */
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, MSM_SUBMIT_SYNCOBJ_IN, 0,
                 {{a, MSM_SYNCOBJ_RESET, 0}}) == 0);
    CHECK(malum_syncobj_wait(e.dev, &a, 1, 0, 0, &first) == -EINVAL); /* reset: no fence */
    CHECK(malum_syncobj_signal(e.dev, &a, 1) == 0 && malum_syncobj_wait(e.dev, &a, 1, 0, 0, &first) == 0);
    CHECK(malum_syncobj_reset(e.dev, ab, 2) == 0 && malum_syncobj_wait(e.dev, &sig, 1, 0, 0, &first) == -EINVAL);
    CHECK(malum_syncobj_destroy(e.dev, b) == 0 && malum_syncobj_destroy(e.dev, b) == -ENOENT);
    CHECK(malum_syncobj_wait(e.dev, &b, 1, 0, 0, &first) == -ENOENT);
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, fence, MSM_SUBMIT_SYNCOBJ_OUT, 0, {}, {{b, 0, 0}}) == -ENOENT);
    std::printf("PASS syncobjs\n");
    return true;
}

/* Turnip signals syncobjs with submissions that carry no commands: done once everything before them is */
bool empty_submissions() {
    Env e;
    const uint32_t cmd = gem_new(e.dev, 4096, MSM_BO_WC);
    uint32_t s = 0, first = 0, fence = 77;
    CHECK(malum_syncobj_create(e.dev, 0, &s) == 0);
    const uint32_t submits0 = e.conn.calls[kMalumSubmit];
    CHECK(submit(e.dev, {}, {}, fence, MSM_SUBMIT_SYNCOBJ_OUT | MSM_SUBMIT_NO_IMPLICIT, 0, {}, {{s, 0, 0}}) == 0);
    CHECK(e.conn.calls[kMalumSubmit] == submits0);                          /* nothing reached the kernel */
    CHECK(malum_syncobj_wait(e.dev, &s, 1, 0, 0, &first) == 0);           /* nothing ran before: signaled */
    drm_msm_wait_fence w0{fence, 0, abs_in(0), 0};
    CHECK(malum_msm_command(e.dev, DRM_MSM_WAIT_FENCE, &w0, sizeof w0) == 0);
    g_lazy = true;
    uint32_t f1 = 0;
    CHECK(submit(e.dev, {{0, cmd, 0}}, {buf(0, 16)}, f1) == 0);
    CHECK(submit(e.dev, {}, {}, fence, MSM_SUBMIT_SYNCOBJ_OUT, 0, {}, {{s, 0, 0}}) == 0 && fence == f1);
    CHECK(malum_syncobj_wait(e.dev, &s, 1, 0, 0, &first) == -ETIME);      /* waits for f1 */
    CHECK(malum_syncobj_wait(e.dev, &s, 1, int64_t(g_now * 1000u + 1000000), 0, &first) == 0);
    g_lazy = false;
    std::printf("PASS empty_submissions\n");
    return true;
}

/* An IOSurface as a buffer: found again under its handle, sized by the kernel, closed once. */
bool surfaces() {
    Env e;
    uint32_t h = 77, h2 = 0;
    uint64_t iova = 0, v = 0, size = 0;
    CHECK(malum_msm_import_surface(e.dev, 7, &h) == -ENOENT && h == 77); /* not this client's */
    g_surface_owner = e.conn.client;
    CHECK(malum_msm_import_surface(e.dev, 0, &h) == -EINVAL && malum_msm_import_surface(e.dev, 8, &h) == -ENOENT);
    CHECK(malum_msm_import_surface(e.dev, 7, nullptr) == -EINVAL && g_surface_refs == 0);
    g_surface_bytes = int64_t(vm::kMaxBoBytes) + 1;
    CHECK(malum_msm_import_surface(e.dev, 7, &h) == -EINVAL && h == 77 && g_surface_refs == 0);
    g_surface_bytes = 3 * kPage;
    CHECK(malum_msm_import_surface(e.dev, 7, &h) == 0 && h != 77 && h != 0);
    CHECK(malum_msm_bo_size(e.dev, h, &size) == 0 && size == 3 * kPage);
    CHECK(malum_msm_bo_size(e.dev, h + 1, &size) == -ENOENT);
    CHECK(gem_info(e.dev, h, MSM_INFO_GET_IOVA, iova) == 0 && iova >= 0x100000000ull);
    CHECK(gem_info(e.dev, h, MSM_INFO_GET_FLAGS, v) == 0 && v == MSM_BO_CACHED);
    /* its mapping and its fence survive a second import, which is the same buffer */
    CHECK(gem_info(e.dev, h, MSM_INFO_GET_OFFSET, v) == 0);
    void *p = malum_msm_mmap(e.dev, v, 3 * kPage);
    CHECK(p != nullptr);
    const uint32_t cmd = gem_new(e.dev, 4096, MSM_BO_WC);
    g_hung = true;
    uint32_t fence = 0;
    CHECK(submit(e.dev, {{0, cmd, 0}, {MSM_SUBMIT_BO_WRITE, h, 0}}, {buf(0, 64)}, fence) == 0);
    CHECK(malum_msm_import_surface(e.dev, 7, &h2) == 0 && h2 == h && g_surface_refs == 1);
    CHECK(malum_msm_mmap(e.dev, v, 3 * kPage) == p && e.conn.maps == 1);
    drm_msm_gem_cpu_prep ns{h, MSM_PREP_READ | MSM_PREP_NOSYNC, abs_in(0)};
    CHECK(malum_msm_command(e.dev, DRM_MSM_GEM_CPU_PREP, &ns, sizeof ns) == -EBUSY);
    /* closed under the GPU: the handle goes at once, the memory when the job is done; then it is a new buffer */
    CHECK(malum_msm_gem_close(e.dev, h) == 0 && e.conn.unmaps == 1 && g_surface_refs == 1);
    CHECK(malum_msm_gem_close(e.dev, h) == -ENOENT);
    CHECK(malum_msm_import_surface(e.dev, 7, &h2) == 0 && h2 != h && g_surface_refs == 2);
    g_hung = false;
    run_cp();
    CHECK(gem_new(e.dev, 4096, MSM_BO_WC) != 0 && g_surface_refs == 1); /* the kernel reaps on its next call */
    /* the id of a surface that went away belongs to another one now: never the old memory */
    g_surface_memory += 0x100000;
    CHECK(malum_msm_import_surface(e.dev, 7, &h) == 0 && h != h2 && g_surface_refs == 2);
    CHECK(malum_msm_gem_close(e.dev, h2) == 0 && g_surface_refs == 1);
    CHECK(malum_msm_bo_size(e.dev, h, &size) == 0);
    /* what is still open goes with the connection */
    CHECK(e.f.svc->close(e.conn.client) == kOk);
    run_cp();
    e.f.svc->shutdown();
    CHECK(g_surface_refs == 0 && g_mem_live == 0);
    std::printf("PASS surfaces\n");
    return true;
}

/* The desktop beside a program with long frames that submits the next one as soon as the kernel takes it: the
 * GPU is never idle by itself, and the CPU switches tables, which needs it idle. */
Env *g_busy;
uint32_t g_busy_cmd, g_busy_jobs, g_busy_refused;
void keep_busy() {
    uint32_t fence = 0;
    const malum::a690queue::IbRef ib{g_busy_cmd, 16, 0};
    const int rc = g_busy->f.svc->submit(g_busy->conn.client, malum::a690queue::SubmitReq{&ib, 1, nullptr, 0}, fence);
    if (rc == kOk) ++g_busy_jobs;
    else if (rc != kAgain) ++g_busy_refused;
}

bool beside_a_busy_program() {
    Env e; /* the program with the long frames */
    e.f.cpu_mode();
    e.conn.svc = e.f.svc.get();
    CHECK(e.f.svc->open(e.conn.client) == kOk);
    malum_msm_destroy(e.dev);
    e.dev = malum_msm_create(&kOps, &e.conn);
    Conn desk{e.f.svc.get(), 0, {}};
    CHECK(e.f.svc->open(desk.client) == kOk);
    malum_msm *d = malum_msm_create(&kOps, &desk);
    const uint32_t theirs = gem_new(e.dev, 4096, MSM_BO_WC), mine = gem_new(d, 4096, MSM_BO_WC);
    CHECK(theirs && mine);
    uint32_t fence = 0;
    CHECK(submit(d, {{0, mine, 0}}, {buf(0, 64)}, fence) == 0);
    g_busy = &e;
    g_busy_cmd = theirs;
    g_busy_jobs = g_busy_refused = 0;
    g_job_us = 10000;
    g_lazy = true;
    g_meanwhile = keep_busy;
    for (int frame = 0; frame < 20; ++frame) {
        keep_busy();
        keep_busy();
        const uint64_t t0 = g_now;
        CHECK(submit(d, {{0, mine, 0}}, {buf(0, 64)}, fence) == 0); /* waits its turn, never fails */
        CHECK(g_now - t0 < 200000);
        drm_msm_wait_fence w{fence, 0, abs_in(1000000000), 0};
        CHECK(malum_msm_command(d, DRM_MSM_WAIT_FENCE, &w, sizeof w) == 0);
    }
    g_meanwhile = nullptr;
    CHECK(g_busy_jobs >= 20 && g_busy_refused == 0); /* and the other one is not starved either */
    g_job_us = 0;
    g_lazy = false;
    run_cp();
    malum_msm_destroy(d);
    std::printf("PASS beside_a_busy_program\n");
    return true;
}

} // namespace

int main() {
    if (!(params() && buffers() && submit_and_wait() && submit_shapes() && syncobjs() && empty_submissions() &&
          surfaces() && beside_a_busy_program()))
        return 1;
    std::printf("PASS malum_msm\n");
    return 0;
}
