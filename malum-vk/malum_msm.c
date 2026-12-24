/* malum_msm: msm DRM commands on the MalumA690Accelerator method table. Behaviour and limits: malum_msm.h. */
#include "malum_msm.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "msm_drm_uapi.h"

enum { kIoOk = 0 };
#define IO_NOT_FOUND 0xe00002f0u
#define IO_NO_MEMORY 0xe00002bdu
#define IO_BUSY 0xe00002d5u
#define IO_BAD_ARG 0xe00002c2u
#define IO_NO_RESOURCES 0xe00002beu
#define IO_NOT_READY 0xe00002d8u
#define IO_TIMEOUT 0xe00002d6u

#define MALUM_BO_KEEP (MSM_BO_GPU_READONLY | MSM_BO_CACHE_MASK) /* what goes to the kernel */
#define MALUM_SUBMIT_OK (MSM_SUBMIT_NO_IMPLICIT | MSM_SUBMIT_SYNCOBJ_IN | MSM_SUBMIT_SYNCOBJ_OUT)
#define MALUM_PIPE_MASK 0xffu
#define MALUM_MAX_QUEUES 64u

struct bo {
    uint32_t handle; /* 0: free slot */
    uint32_t flags;  /* msm flags as kept */
    uint64_t size, iova;
    uint32_t fence;
    int has_fence;
    void *map;
    uint64_t map_size;
};

struct syncobj {
    int used, signaled, has_fence;
    uint32_t fence;
};

struct malum_msm {
    struct malum_conn_ops ops;
    void *ctx;
    struct bo *bos; /* open addressing by handle, power-of-two capacity */
    uint32_t cap, count;
    struct syncobj *syncs;
    uint32_t nsyncs;
    uint64_t queues; /* bit i: queue id i exists (0 always) */
    uint32_t done;   /* highest fence known passed */
    int any_done;
    uint32_t issued; /* newest fence the kernel gave out */
    int any_issued;
};

static int seq_ge(uint32_t a, uint32_t b) { return (int32_t)(a - b) >= 0; }

static int to_errno(uint32_t io) {
    switch (io) {
    case kIoOk: return 0;
    case IO_NOT_FOUND: return -ENOENT;
    case IO_NO_MEMORY: return -ENOMEM;
    case IO_BUSY: return -EBUSY;
    case IO_BAD_ARG: return -EINVAL;
    case IO_NO_RESOURCES: return -ENOSPC;
    case IO_NOT_READY: return -EAGAIN;
    case IO_TIMEOUT: return -ETIMEDOUT;
    default: return -EIO;
    }
}

static int kcall(struct malum_msm *d, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout,
                 const void *sin, size_t sin_size) {
    uint32_t n = nout;
    return to_errno(d->ops.call(d->ctx, sel, in, nin, out, out ? &n : NULL, sin, sin_size));
}

/* ---- buffer table ---- */
static struct bo *bo_find(struct malum_msm *d, uint32_t handle) {
    if (!handle || !d->cap) return NULL;
    for (uint32_t i = handle & (d->cap - 1), n = 0; n < d->cap; i = (i + 1) & (d->cap - 1), ++n) {
        if (d->bos[i].handle == handle) return &d->bos[i];
        if (d->bos[i].handle == 0 && d->bos[i].size == 0) return NULL; /* never used: end of the chain */
    }
    return NULL;
}

static int bo_insert(struct malum_msm *d, const struct bo *b) {
    if ((d->count + 1) * 2 > d->cap) { /* grow (rehash drops the tombstones) */
        const uint32_t cap = d->cap ? d->cap * 2 : 64;
        struct bo *nb = calloc(cap, sizeof *nb);
        if (!nb) return -ENOMEM;
        struct bo *old = d->bos;
        const uint32_t ocap = d->cap;
        d->bos = nb;
        d->cap = cap;
        d->count = 0;
        for (uint32_t i = 0; i < ocap; ++i)
            if (old[i].handle) bo_insert(d, &old[i]);
        free(old);
    }
    for (uint32_t i = b->handle & (d->cap - 1);; i = (i + 1) & (d->cap - 1))
        if (d->bos[i].handle == 0) {
            d->bos[i] = *b;
            ++d->count;
            return 0;
        }
}

static void bo_remove(struct malum_msm *d, struct bo *b) {
    memset(b, 0, sizeof *b);
    b->size = 1; /* tombstone: keeps later entries of the chain reachable */
    --d->count;
}

/* ---- fences ---- */
static void note_done(struct malum_msm *d, uint32_t fence) {
    if (!d->any_done || seq_ge(fence, d->done)) d->done = fence;
    d->any_done = 1;
}

/* waits up to `us` (0: just looks); 0 once passed, -ETIMEDOUT, -EINVAL (not issued), -EIO (GPU stopped) */
static int fence_wait_us(struct malum_msm *d, uint32_t fence, uint64_t us) {
    if (d->any_done && seq_ge(d->done, fence)) return 0;
    if (!d->any_issued && fence == 0) return 0; /* an empty submission's before anything ran */
    for (;;) {
        const uint64_t chunk = us > kMalumMaxWaitUs ? kMalumMaxWaitUs : us;
        const uint64_t in[2] = {fence, chunk};
        const int rc = kcall(d, kMalumWait, in, 2, NULL, 0, NULL, 0);
        if (rc == 0) note_done(d, fence);
        if (rc != -ETIMEDOUT || us == chunk) return rc;
        us -= chunk;
    }
}

static uint64_t us_until(struct malum_msm *d, int64_t abs_ns) {
    const uint64_t now = d->ops.now_ns(d->ctx);
    return abs_ns > 0 && (uint64_t)abs_ns > now ? ((uint64_t)abs_ns - now + 999u) / 1000u : 0;
}

static int64_t ts_ns(const struct drm_msm_timespec *t) {
    if (t->tv_sec < 0 || t->tv_nsec < 0) return 0;
    if (t->tv_sec > INT64_MAX / 1000000000) return INT64_MAX;
    return t->tv_sec * 1000000000 + t->tv_nsec;
}

static int queue_ok(struct malum_msm *d, uint32_t id) { return id < MALUM_MAX_QUEUES && (d->queues >> id & 1u); }

/* ---- the commands ---- */
static int get_param(struct malum_msm *d, struct drm_msm_param *p) {
    if (p->pipe != MSM_PIPE_3D0 || p->len || p->pad) return -EINVAL;
    switch (p->param) {
    case MSM_PARAM_VA_START:
    case MSM_PARAM_VA_SIZE: return -EINVAL; /* keep Turnip on kernel-chosen addresses */
    case MSM_PARAM_SUSPENDS: p->value = 0; return 0;
    default: {
        const uint64_t in = p->param;
        uint64_t v = 0;
        const int rc = kcall(d, kMalumGetParam, &in, 1, &v, 1, NULL, 0);
        if (rc == 0) p->value = v;
        return rc;
    }
    }
}

static int gem_new(struct malum_msm *d, struct drm_msm_gem_new *a) {
    if (a->flags & ~MSM_BO_FLAGS) return -EINVAL;
    const uint32_t flags = a->flags & MALUM_BO_KEEP;
    const uint64_t in[2] = {a->size, flags};
    uint64_t out[3] = {0, 0, 0};
    int rc = kcall(d, kMalumGemNew, in, 2, out, 2, NULL, 0);
    if (rc) return rc;
    struct bo b = {(uint32_t)out[0], flags, 0, out[1], 0, 0, NULL, 0};
    const uint64_t h = b.handle;
    rc = kcall(d, kMalumGemInfo, &h, 1, out, 3, NULL, 0); /* the size as rounded by the kernel */
    if (rc == 0) {
        b.size = out[1];
        rc = bo_insert(d, &b);
    }
    if (rc) {
        (void)kcall(d, kMalumGemClose, &h, 1, NULL, 0, NULL, 0);
        return rc;
    }
    a->handle = b.handle;
    return 0;
}

int malum_msm_import_surface(struct malum_msm *d, uint32_t surface, uint32_t *handle) {
    if (!d || !surface || !handle) return -EINVAL;
    const uint64_t in = surface;
    uint64_t out[3] = {0, 0, 0};
    int rc = kcall(d, kMalumGemImport, &in, 1, out, 3, NULL, 0);
    if (rc) return rc;
    const uint64_t h = out[0];
    /* the kernel knows the memory again, whatever its id: an open buffer keeps its mapping and fence */
    if (!bo_find(d, (uint32_t)h)) {
        const struct bo b = {(uint32_t)h, MSM_BO_CACHED, out[2], out[1], 0, 0, NULL, 0};
        rc = bo_insert(d, &b);
        if (rc) {
            (void)kcall(d, kMalumGemClose, &h, 1, NULL, 0, NULL, 0);
            return rc;
        }
    }
    *handle = (uint32_t)h;
    return 0;
}

int malum_msm_bo_size(struct malum_msm *d, uint32_t handle, uint64_t *size) {
    const struct bo *b = d ? bo_find(d, handle) : NULL;
    if (!b || !size) return -ENOENT;
    *size = b->size;
    return 0;
}

static int gem_info(struct malum_msm *d, struct drm_msm_gem_info *a) {
    struct bo *b = bo_find(d, a->handle);
    if (!b) return -ENOENT;
    switch (a->info) {
    case MSM_INFO_GET_IOVA: a->value = b->iova; return 0;
    case MSM_INFO_GET_OFFSET: a->value = (uint64_t)b->handle << 32; return 0;
    case MSM_INFO_GET_FLAGS: a->value = b->flags; return 0;
    case MSM_INFO_SET_NAME: return 0; /* debug name: not kept */
    default: return -EINVAL;          /* SET_IOVA (no user-chosen addresses), metadata, names back */
    }
}

static int cpu_prep(struct malum_msm *d, const struct drm_msm_gem_cpu_prep *a) {
    if (a->op & ~MSM_PREP_FLAGS) return -EINVAL;
    struct bo *b = bo_find(d, a->handle);
    if (!b) return -ENOENT;
    if (!b->has_fence) return 0;
    if (a->op & MSM_PREP_NOSYNC) {
        const int rc = fence_wait_us(d, b->fence, 0);
        return rc == -ETIMEDOUT ? -EBUSY : rc;
    }
    return fence_wait_us(d, b->fence, us_until(d, ts_ns(&a->timeout)));
}

static int wait_fence(struct malum_msm *d, const struct drm_msm_wait_fence *a) {
    if (a->flags & ~MSM_WAIT_FENCE_FLAGS) return -EINVAL;
    if (!queue_ok(d, a->queueid)) return -ENOENT;
    return fence_wait_us(d, a->fence, us_until(d, ts_ns(&a->timeout)));
}

static struct syncobj *sync_find(struct malum_msm *d, uint32_t h) {
    return h && h <= d->nsyncs && d->syncs[h - 1].used ? &d->syncs[h - 1] : NULL;
}

struct kib {
    uint32_t handle, dwords;
    uint64_t offset;
};

/* one kernel submission of up to kMalumMaxIbs IBs. The kernel waits for room and for this program's turn; after
 * two seconds of it it says so, and it is asked again. A busy GPU is no error: only kMalumSubmitGiveUpNs is. */
static int kernel_submit(struct malum_msm *d, const struct kib *ibs, uint32_t n, uint32_t *fence) {
    struct {
        uint32_t nib, nbo;
        struct kib ib[kMalumMaxIbs];
    } blob;
    blob.nib = n;
    blob.nbo = 0; /* the kernel keeps every buffer of the address space busy until its last submission */
    memcpy(blob.ib, ibs, n * sizeof *ibs);
    const uint64_t start = d->ops.now_ns(d->ctx);
    for (;;) {
        uint64_t out = 0;
        const int rc = kcall(d, kMalumSubmit, NULL, 0, &out, 1, &blob, 8 + n * sizeof *ibs);
        if (rc == 0) *fence = (uint32_t)out;
        if (rc != -EAGAIN || d->ops.now_ns(d->ctx) - start >= kMalumSubmitGiveUpNs) return rc;
        d->ops.sleep_us(d->ctx, 200);
    }
}

static int submit(struct malum_msm *d, struct drm_msm_gem_submit *s) {
    if ((s->flags & MALUM_PIPE_MASK) != MSM_PIPE_3D0 || (s->flags & ~(MALUM_SUBMIT_OK | MALUM_PIPE_MASK)) ||
        s->pad)
        return -EINVAL;
    if (!queue_ok(d, s->queueid)) return -ENOENT;
    const struct drm_msm_gem_submit_bo *sb = (const void *)(uintptr_t)s->bos;
    const struct drm_msm_gem_submit_cmd *sc = (const void *)(uintptr_t)s->cmds;
    if ((s->nr_bos && !sb) || (s->nr_cmds && !sc)) return -EINVAL;
    for (uint32_t i = 0; i < s->nr_bos; ++i) {
        if (sb[i].flags & ~MSM_SUBMIT_BO_FLAGS) return -EINVAL;
        if (!bo_find(d, sb[i].handle)) return -ENOENT;
    }
    /* syncobjs: in ones need a fence or to be signaled (one in-order queue: no wait), out ones must exist */
    const uint32_t stride = s->syncobj_stride;
    const uint8_t *in = (const void *)(uintptr_t)s->in_syncobjs, *out = (const void *)(uintptr_t)s->out_syncobjs;
    const uint32_t nin = s->flags & MSM_SUBMIT_SYNCOBJ_IN ? s->nr_in_syncobjs : 0;
    const uint32_t nout = s->flags & MSM_SUBMIT_SYNCOBJ_OUT ? s->nr_out_syncobjs : 0;
    if ((nin || nout) && stride < sizeof(struct drm_msm_syncobj)) return -EINVAL;
    if ((nin && !in) || (nout && !out)) return -EINVAL;
    for (uint32_t i = 0; i < nin + nout; ++i) {
        const struct drm_msm_syncobj *o = (const void *)((i < nin ? in : out) + (size_t)(i < nin ? i : i - nin) * stride);
        if (o->flags & ~MSM_SYNCOBJ_FLAGS || o->point) return -EINVAL;
        const struct syncobj *so = sync_find(d, o->handle);
        if (!so) return -ENOENT;
        if (i < nin && !so->signaled && !so->has_fence) return -EINVAL;
    }
    /* the IBs: whole dwords inside their buffer, no relocs */
    struct kib *ibs = malloc((s->nr_cmds ? s->nr_cmds : 1) * sizeof *ibs);
    if (!ibs) return -ENOMEM;
    uint32_t nib = 0;
    int rc = 0;
    for (uint32_t i = 0; i < s->nr_cmds && !rc; ++i) {
        const struct drm_msm_gem_submit_cmd *c = &sc[i];
        if (c->nr_relocs || c->pad || c->submit_idx >= s->nr_bos || !c->size || (c->size & 3) ||
            (c->submit_offset & 3) ||
            (c->type != MSM_SUBMIT_CMD_BUF && c->type != MSM_SUBMIT_CMD_IB_TARGET_BUF &&
             c->type != MSM_SUBMIT_CMD_CTX_RESTORE_BUF)) {
            rc = -EINVAL;
            break;
        }
        const struct bo *b = bo_find(d, sb[c->submit_idx].handle);
        if ((uint64_t)c->submit_offset + c->size > b->size) rc = -EINVAL;
        else if (c->type != MSM_SUBMIT_CMD_IB_TARGET_BUF)
            ibs[nib++] = (struct kib){b->handle, c->size / 4, c->submit_offset};
    }
    if (!rc && !nib && s->nr_cmds) rc = -EINVAL; /* only IB_TARGET_BUF: nothing for the ring to run */
    /* no commands: done when everything before it is (one in-order queue), the newest fence says when */
    uint32_t fence = d->issued;
    for (uint32_t k = 0; !rc && k < nib; k += kMalumMaxIbs) {
        rc = kernel_submit(d, ibs + k, nib - k < kMalumMaxIbs ? nib - k : kMalumMaxIbs, &fence);
        if (!rc) {
            d->issued = fence;
            d->any_issued = 1;
        }
    }
    free(ibs);
    if (rc) return rc;
    for (uint32_t i = 0; i < s->nr_bos; ++i) {
        struct bo *b = bo_find(d, sb[i].handle);
        b->fence = fence;
        b->has_fence = 1;
    }
    for (uint32_t i = 0; i < nin + nout; ++i) {
        const struct drm_msm_syncobj *o = (const void *)((i < nin ? in : out) + (size_t)(i < nin ? i : i - nin) * stride);
        struct syncobj *so = sync_find(d, o->handle);
        if (i >= nin) *so = d->any_issued ? (struct syncobj){1, 0, 1, fence} : (struct syncobj){1, 1, 0, 0};
        else if (o->flags & MSM_SYNCOBJ_RESET) *so = (struct syncobj){1, 0, 0, 0};
    }
    s->fence = fence;
    return 0;
}

static int queue_new(struct malum_msm *d, struct drm_msm_submitqueue *q) {
    if (q->flags & ~MSM_SUBMITQUEUE_ALLOW_PREEMPT || q->prio >= 1) return -EINVAL; /* one priority, no VM_BIND */
    for (uint32_t i = 1; i < MALUM_MAX_QUEUES; ++i)
        if (!(d->queues >> i & 1u)) {
            d->queues |= 1ull << i;
            q->id = i;
            return 0;
        }
    return -ENOSPC;
}

int malum_msm_command(struct malum_msm *d, uint32_t cmd, void *arg, size_t size) {
    if (!d || !arg) return -EINVAL;
#define SIZED(type) if (size != sizeof(type)) return -EINVAL
    switch (cmd) {
    case DRM_MSM_GET_PARAM: SIZED(struct drm_msm_param); return get_param(d, arg);
    case DRM_MSM_GEM_NEW: SIZED(struct drm_msm_gem_new); return gem_new(d, arg);
    case DRM_MSM_GEM_INFO: SIZED(struct drm_msm_gem_info); return gem_info(d, arg);
    case DRM_MSM_GEM_CPU_PREP: SIZED(struct drm_msm_gem_cpu_prep); return cpu_prep(d, arg);
    case DRM_MSM_GEM_CPU_FINI:
        SIZED(struct drm_msm_gem_cpu_fini);
        return bo_find(d, ((struct drm_msm_gem_cpu_fini *)arg)->handle) ? 0 : -ENOENT;
    case DRM_MSM_GEM_SUBMIT: SIZED(struct drm_msm_gem_submit); return submit(d, arg);
    case DRM_MSM_WAIT_FENCE: SIZED(struct drm_msm_wait_fence); return wait_fence(d, arg);
    case DRM_MSM_GEM_MADVISE: {
        SIZED(struct drm_msm_gem_madvise);
        struct drm_msm_gem_madvise *m = arg;
        if (m->madv > MSM_MADV_DONTNEED) return -EINVAL;
        if (!bo_find(d, m->handle)) return -ENOENT;
        m->retained = 1; /* pages are never purged here */
        return 0;
    }
    case DRM_MSM_SUBMITQUEUE_NEW: SIZED(struct drm_msm_submitqueue); return queue_new(d, arg);
    case DRM_MSM_SUBMITQUEUE_CLOSE: {
        SIZED(uint32_t);
        const uint32_t id = *(uint32_t *)arg;
        if (id == 0 || !queue_ok(d, id)) return -ENOENT;
        d->queues &= ~(1ull << id);
        return 0;
    }
    case DRM_MSM_SUBMITQUEUE_QUERY: {
        SIZED(struct drm_msm_submitqueue_query);
        struct drm_msm_submitqueue_query *q = arg;
        if (!queue_ok(d, q->id)) return -ENOENT;
        if (q->param != MSM_SUBMITQUEUE_PARAM_FAULTS || q->len != 4 || !q->data) return -EINVAL;
        struct drm_msm_param p = {MSM_PIPE_3D0, MSM_PARAM_FAULTS, 0, 0, 0};
        const int rc = get_param(d, &p);
        if (rc == 0) *(uint32_t *)(uintptr_t)q->data = (uint32_t)p.value;
        return rc;
    }
    default: return -EINVAL; /* SET_PARAM (VM_BIND, sysprof), VM_BIND, SVM, perf counters */
    }
#undef SIZED
}

int malum_msm_gem_close(struct malum_msm *d, uint32_t handle) {
    struct bo *b = bo_find(d, handle);
    if (!b) return -ENOENT;
    if (b->map) d->ops.unmap(d->ctx, handle, b->map);
    const uint64_t h = handle;
    const int rc = kcall(d, kMalumGemClose, &h, 1, NULL, 0, NULL, 0);
    bo_remove(d, b); /* gone for us either way: the kernel frees it with the connection at the latest */
    return rc;
}

void *malum_msm_mmap(struct malum_msm *d, uint64_t offset, uint64_t size) {
    if ((offset & 0xffffffffu) != 0) return NULL;
    struct bo *b = bo_find(d, (uint32_t)(offset >> 32));
    if (!b || !size) return NULL;
    if (!b->map) b->map = d->ops.map(d->ctx, b->handle, &b->map_size);
    return b->map && size <= b->map_size ? b->map : NULL;
}

/* ---- syncobjs ---- */
int malum_syncobj_create(struct malum_msm *d, uint32_t flags, uint32_t *handle) {
    if (flags & ~1u) return -EINVAL;
    uint32_t i = 0;
    while (i < d->nsyncs && d->syncs[i].used) ++i;
    if (i == d->nsyncs) {
        const uint32_t n = d->nsyncs ? d->nsyncs * 2 : 32;
        struct syncobj *ns = realloc(d->syncs, n * sizeof *ns);
        if (!ns) return -ENOMEM;
        memset(ns + d->nsyncs, 0, (n - d->nsyncs) * sizeof *ns);
        d->syncs = ns;
        d->nsyncs = n;
    }
    d->syncs[i] = (struct syncobj){1, (int)(flags & 1u), 0, 0};
    *handle = i + 1;
    return 0;
}

int malum_syncobj_destroy(struct malum_msm *d, uint32_t h) {
    struct syncobj *s = sync_find(d, h);
    if (!s) return -ENOENT;
    s->used = 0;
    return 0;
}

static int sync_each(struct malum_msm *d, const uint32_t *hs, uint32_t n, int signal) {
    for (uint32_t i = 0; i < n; ++i)
        if (!sync_find(d, hs[i])) return -ENOENT;
    for (uint32_t i = 0; i < n; ++i) *sync_find(d, hs[i]) = (struct syncobj){1, signal, 0, 0};
    return 0;
}
int malum_syncobj_reset(struct malum_msm *d, const uint32_t *hs, uint32_t n) { return sync_each(d, hs, n, 0); }
int malum_syncobj_signal(struct malum_msm *d, const uint32_t *hs, uint32_t n) { return sync_each(d, hs, n, 1); }

int malum_syncobj_wait(struct malum_msm *d, const uint32_t *hs, uint32_t n, int64_t abs_ns, uint32_t flags,
                       uint32_t *first) {
    if (!n || !hs || (flags & ~3u)) return -EINVAL;
    const int all = flags & 1u, for_submit = flags & 2u;
    for (uint32_t i = 0; i < n; ++i) {
        const struct syncobj *s = sync_find(d, hs[i]);
        if (!s) return -ENOENT;
        if (!s->signaled && !s->has_fence && !for_submit) return -EINVAL;
    }
    for (;;) {
        uint32_t pending = 0, min_fence = 0;
        int have_min = 0;
        for (uint32_t i = 0; i < n; ++i) {
            const struct syncobj *s = sync_find(d, hs[i]);
            int ok = s->signaled;
            if (!ok && s->has_fence) {
                const int rc = fence_wait_us(d, s->fence, 0);
                if (rc && rc != -ETIMEDOUT) return rc;
                ok = rc == 0;
                if (!ok && (!have_min || seq_ge(min_fence, s->fence))) {
                    min_fence = s->fence;
                    have_min = 1;
                }
            }
            if (ok && !all) {
                if (first) *first = i;
                return 0;
            }
            pending += !ok;
        }
        if (all && !pending) {
            if (first) *first = 0;
            return 0;
        }
        const uint64_t left = us_until(d, abs_ns);
        if (!left) return -ETIME;
        if (have_min) { /* the oldest pending fence passes first on the one in-order queue */
            const int rc = fence_wait_us(d, min_fence, left);
            if (rc && rc != -ETIMEDOUT) return rc;
        } else {
            d->ops.sleep_us(d->ctx, left < 1000 ? (uint32_t)left : 1000u);
        }
    }
}

/* ---- lifetime ---- */
struct malum_msm *malum_msm_create(const struct malum_conn_ops *ops, void *ctx) {
    if (!ops || !ops->call || !ops->map || !ops->unmap || !ops->now_ns || !ops->sleep_us) return NULL;
    struct malum_msm *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->ops = *ops;
    d->ctx = ctx;
    d->queues = 1u;
    return d;
}

void *malum_msm_ctx(struct malum_msm *d) { return d ? d->ctx : NULL; }

void malum_msm_destroy(struct malum_msm *d) {
    if (!d) return;
    for (uint32_t i = 0; i < d->cap; ++i)
        if (d->bos[i].handle && d->bos[i].map) d->ops.unmap(d->ctx, d->bos[i].handle, d->bos[i].map);
    free(d->bos);
    free(d->syncs);
    free(d);
}
