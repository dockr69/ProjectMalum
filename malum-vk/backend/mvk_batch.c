/* Passes that may run later share a submission (mvk.h). Only in WindowServer (mvk_batch_on), and not with the word
 * 'nobatch' in the switch file.
 *
 * Which passes: those the caller queued (mfrp_enqueue). It already waits for them before the CPU touches their memory
 * (mfrp_finish, mfrp_wait_*, the barriers, all before -commit returns), as it must on the V3D, whose passes run later.
 * Any other pass runs when it ends, after what is pending.
 *
 * Who holds a target's pixels: from the first pass of a batch that draws into it, its image; its memory is older in
 * the 'dirty' box. The box is written back when something in the batch reads that memory, and when the batch is
 * submitted. No image outlives a submission: what the CPU, the display or another process reads after that is in
 * memory, IOSurfaces included, and whatever they write is read again by the next batch. Textures that only are sampled
 * stay for the batch as well, until a pass in it draws over their memory.
 *
 * What stays: the pictures that go to the screen, WindowServer's few large surfaces. As linear images on their own memory
 * the A690 draws them at a fifth of the speed, and copying them in and out for each batch costs as much again. So once
 * one has been shown (mvk_batch_shown) its image outlives submissions, and the screen is written from it. Its memory is
 * then older in the 'behind' box. It is brought up to date before anything here reads or writes it otherwise: the CPU
 * (the waits), another image of the surface, a job that is not batched, a desktop barrier. Another process that reads
 * such a surface by itself would see an old picture; what it is given to read are surfaces that are not shown. Off:
 * 'nostay'. */
#include "mvk.h"
#include "mvk_plugin.h"
#include <dlfcn.h>

enum { PENDING = 160, IMAGES = 384, DONE = 4 * PENDING, WRITTEN = 4, SHOWN = 8, IDLE = 240 };

/* x0, y0, x1, y1; empty: x0 >= x1 */
struct mvk_kept {
    struct mvk_image img;
    uint64_t lo, hi;  /* the bytes of the buffer the image copies */
    uint32_t surface; /* the buffer's surface id, or 0 */
    bool live, target;
    bool open;              /* a target of the pass being encoded */
    uint32_t valid[4];      /* the image has what memory has, or newer */
    uint32_t dirty[4];      /* newer than memory, from passes that have ended */
    uint32_t open_dirty[4]; /* from earlier segments of the pass being encoded */
    bool stays, touched;    /* touched: a pass of this batch draws into it */
    bool want;              /* memory gets what it lacks with the next submission */
    uint32_t behind[4];     /* newer than memory, from jobs that are submitted */
    uint64_t used;          /* batch.number */
    struct mvk_use own;     /* its image and buffer */
};
struct pending {
    struct mvk_use use;
    VkCommandBuffer cb[MVK_PASS_CBS];
    uint32_t count;
    struct mfrp_ticket *ticket;
    struct mfrp_output output; /* reported as drawn once the job has run */
    /* what a kernel writes; what passes write is in the kept images */
    struct {
        VkBuffer buffer;
        uint32_t surface;
        uint64_t lo, hi;
    } wrote[WRITTEN];
    uint32_t nwrote;
};
static struct {
    pthread_mutex_t lock; /* per call, not for a whole pass: WindowServer's stays open over many */
    pthread_once_t once;
    struct pending pending[PENDING];
    struct mvk_use done[DONE]; /* submitted, while a pass still being encoded may name their images */
    uint32_t count, ndone, open;
    struct mvk_kept image[IMAGES];
    struct mvk_use *current; /* of the pass being encoded */
    int forced;
    /* what stays */
    uint64_t number; /* submissions */
    int stays_forced;
    uint32_t shown[SHOWN], next_shown; /* ids of surfaces that were on the screen */
} batch = {.once = PTHREAD_ONCE_INIT, .forced = -1, .stays_forced = -1};

static void *asked_from; /* who asked for the submission, for the pass log */
static bool written(const struct mvk_bo *bo);
static void lost(void);
static bool failed; /* the picture in flight, which another thread may run without the lock */
void mvk_batch_failed(void) {
    __atomic_store_n(&failed, true, __ATOMIC_RELEASE);
}
static void init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&batch.lock, &a);
}
static void lock(void) {
    pthread_once(&batch.once, init);
    pthread_mutex_lock(&batch.lock);
    if (__atomic_exchange_n(&failed, false, __ATOMIC_ACQ_REL)) lost();
}
static void unlock(void) {
    pthread_mutex_unlock(&batch.lock);
}

void mvk_batch_hold(bool on) {
    on ? lock() : unlock();
}
void (*mvk_batch_test_point)(void);
void mvk_batch_force(int on) {
    batch.forced = on;
}
bool mvk_batch_wanted(void) {
    return !strcmp(getprogname(), "WindowServer");
}
bool mvk_batch_on(void) {
    if (batch.forced >= 0) return batch.forced;
    if (getenv("MALUM_VK_BATCH")) return true; /* runs of the finished plug-in on a Mac */
    return !mvk_switched("nobatch") && mvk_batch_wanted();
}

/* --- boxes --------------------------------------------------------------- */
static bool empty(const uint32_t *b) {
    return b[0] >= b[2] || b[1] >= b[3];
}
static void join(uint32_t *to, const uint32_t *b) {
    if (empty(b)) return;
    if (empty(to)) {
        memcpy(to, b, 16);
        return;
    }
    if (b[0] < to[0]) to[0] = b[0];
    if (b[1] < to[1]) to[1] = b[1];
    if (b[2] > to[2]) to[2] = b[2];
    if (b[3] > to[3]) to[3] = b[3];
}

/* --- what stays ---------------------------------------------------------- */
void mvk_stays_force(int on) {
    batch.stays_forced = on;
}
unsigned mvk_stays_count(void) {
    unsigned n = 0;
    lock();
    for (unsigned i = 0; i < IMAGES; i++)
        n += batch.image[i].live && batch.image[i].stays;
    unlock();
    return n;
}
static bool may_stay(uint32_t surface, uint64_t bytes) {
    if (!surface || batch.stays_forced == 0) return false;
    if (batch.stays_forced < 0 && (bytes < 16u << 20 || mvk_switched("nostay"))) return false;
    for (unsigned i = 0; i < SHOWN; i++)
        if (batch.shown[i] == surface) return true;
    return false;
}
/* 'k' has the image from 'u', whose pass made it, for itself. false: it is the batch's like any other */
static bool stay(struct mvk_kept *k, struct mvk_use *u, uint32_t handle) {
    struct mvk_bo bo;
    struct mvk_object *o = u->objects;
    while (o && (!k->img.image || o->image != k->img.image))
        o = o->next;
    memset(&k->own, 0, sizeof k->own);
    if (!o || !mvk_use_memory(&k->own, handle, &bo)) return false;
    k->stays = mvk_use_share(&k->own, o);
    if (!k->stays) mvk_use_end(&k->own);
    k->used = batch.number;
    return k->stays;
}
/* The picture in flight has run after this, and what that means for the images is known. With the lock. */
static void land(void) {
    mvk_flight_run();
    if (__atomic_exchange_n(&failed, false, __ATOMIC_ACQ_REL)) lost();
}
/* No more of it: its image lives until the use has run that is encoded now. */
static void leave(struct mvk_kept *k, struct mvk_use *u) {
    if (k->stays) mvk_use_merge(u, &k->own);
    k->live = k->stays = false;
}
static void log_stay(const struct mvk_kept *k, const char *what) {
    if (!mvk_passlog()) return;
    Dl_info from = {0};
    const bool named = asked_from && dladdr(asked_from, &from) && from.dli_sname;
    char line[300];
    snprintf(line, sizeof line, "surface %u %s %s: valid %u,%u-%u,%u dirty %u,%u-%u,%u behind %u,%u-%u,%u%s", k->surface,
             what, named ? from.dli_sname : "a reader", k->valid[0], k->valid[1], k->valid[2], k->valid[3], k->dirty[0],
             k->dirty[1], k->dirty[2], k->dirty[3], k->behind[0], k->behind[1], k->behind[2], k->behind[3],
             k->open ? ", open" : "");
    mvk_log(line);
}
/* Memory is needed of what stays: all of it, or a buffer's. True: a submission has to bring it up to date. */
static bool wants(const struct mvk_bo *bo) {
    bool any = false;
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (!k->live || !k->stays || (empty(k->behind) && empty(k->dirty))) continue;
        if (bo && k->img.buffer != bo->buffer && !(bo->id && k->surface == bo->id)) continue;
        any = k->want = true;
    }
    return any;
}
/* Memory is written by others: the images are read from there again. */
static void forget(const struct mvk_bo *bo) {
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (k->live && k->stays && (!bo || k->img.buffer == bo->buffer || (bo->id && k->surface == bo->id)))
            memset(k->valid, 0, sizeof k->valid);
    }
}
/* A job failed: what the images have is not known. */
static void lost(void) {
    forget(NULL);
    for (unsigned i = 0; i < IMAGES; i++) {
        memset(batch.image[i].behind, 0, sizeof batch.image[i].behind);
        if (batch.image[i].stays) memset(batch.image[i].dirty, 0, sizeof batch.image[i].dirty);
    }
}

/* --- writing back -------------------------------------------------------- */
/* Two imports of one surface are two buffers: with the same surface they count as the same memory, all of it. */
static bool overlaps(const struct mvk_kept *k, VkBuffer buffer, uint32_t surface, uint64_t lo, uint64_t hi) {
    if (k->img.buffer == buffer) return lo < k->hi && k->lo < hi;
    return surface && k->surface == surface;
}
/* The rows of a box that is written back, noted on whichever use holds the buffer: the flushes around the job see
 * all. */
static void note_written(const struct mvk_kept *k, const uint32_t *box) {
    for (uint32_t i = 0; i < batch.count; i++)
        mvk_use_rows(&batch.pending[i].use, &k->img, box, true);
    if (batch.current) mvk_use_rows(batch.current, &k->img, box, true);
}
static void store(VkCommandBuffer cb, struct mvk_kept *k, const uint32_t *box) {
    if (empty(box)) return;
    mvk_barrier(cb);
    const uint64_t bytes = mvk_image_store(cb, &k->img, box);
    MVK_COUNT(target_out, bytes);
    MVK_COUNT(kept_out, -(int64_t)bytes);
    mvk_barrier(cb);
    note_written(k, box);
}
/* Memory is about to be read, or drawn over by another image: what is newer goes there first, in 'cb'. */
static void write_back(VkCommandBuffer cb, const struct mvk_kept *k) {
    uint32_t box[4] = {0, 0, 0, 0};
    join(box, k->dirty);
    join(box, k->open_dirty);
    join(box, k->behind);
    store(cb, k, box);
    /* stays dirty: 'cb' has not run, and another thread's barrier must still bring memory up to date */
}

/* --- submitting ---------------------------------------------------------- */
static struct mfrp_ticket *finishing; /* the ticket mfrp_finish asks about */

static void drop_images(void) {
    batch.number++;
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (!k->stays) {
            k->live = false;
            continue;
        }
        k->touched = false;
        if (!k->live || k->open || batch.number - k->used < IDLE) continue;
        /* no job has used it for long; first memory, with the next submission */
        k->want = !empty(k->behind);
        if (k->want) continue;
        mvk_use_end(&k->own);
        k->live = k->stays = false;
    }
}
/* What the submission writes back of it */
static void to_store(const struct mvk_kept *k, uint32_t *box) {
    memset(box, 0, 16);
    if (!k->live || (k->stays && !k->want)) return;
    join(box, k->dirty);
    join(box, k->behind);
}
/* Switch 'passtime', with 'passlog': every pass is a job of its own, and its time is logged, in the order of the lines
 * that describe the passes. The whole takes longer than it does together. */
static bool run_timed(struct mvk_use **uses, uint32_t nu, VkCommandBuffer *cb, char *why, size_t size) {
    bool ok = true;
    for (uint32_t i = 0, at = 0; i < nu && ok; i++) {
        const uint32_t n = i < batch.count ? batch.pending[i].count : 1;
        const uint64_t start = mvk_now();
        ok = !n || mvk_run_many(&uses[i], 1, cb + at, n, why, size);
        at += n;
        char line[64];
        snprintf(line, sizeof line, "%s %u ran %.2f ms", i < batch.count ? "pass" : "writing back", i,
                 (double)(mvk_now() - start) / 1e6);
        mvk_log(line);
    }
    return ok;
}
static void announce(unsigned cause) {
    MVK_COUNT(ended[cause], 1);
    if (mvk_passlog()) {
        static const char *const why_ended[] = {"a barrier", "a buffer wait", "a pass not queued",
                                                "other"};
        Dl_info from = {0};
        const bool named = asked_from && dladdr(asked_from, &from) && from.dli_sname;
        char line[240];
        snprintf(line, sizeof line, "submit of %u passes: %s%s%s", batch.count, why_ended[cause],
                 named ? " from " : "", named ? from.dli_sname : "");
        mvk_log(line);
    }
}
static bool is_dirty(void) {
    bool dirty = false;
    for (unsigned i = 0; i < IMAGES; i++) {
        uint32_t box[4];
        to_store(&batch.image[i], box);
        dirty |= !empty(box);
    }
    return dirty;
}
/* All that is pending, in order, and after it 'tail', which writes back what images have newer than memory. */
static void gather(struct mvk_use *tail, bool dirty, bool *have_tail, struct mvk_use **uses, uint32_t *uses_n,
                   VkCommandBuffer *cb, uint32_t *cb_n, char *why, size_t size) {
    uint32_t nu = 0, ncb = 0;
    for (uint32_t i = 0; i < batch.count; i++) {
        uses[nu++] = &batch.pending[i].use;
        for (uint32_t c = 0; c < batch.pending[i].count; c++)
            cb[ncb++] = batch.pending[i].cb[c];
    }
    *have_tail = dirty && mvk_use_begin(tail, why, size);
    if (*have_tail) {
        VkCommandBuffer last = mvk_use_commands(tail);
        struct mvk_use *const current = batch.current;
        batch.current = tail;
        for (unsigned i = 0; last && i < IMAGES; i++) {
            struct mvk_kept *k = &batch.image[i];
            uint32_t box[4];
            to_store(k, box);
            if (empty(box)) continue;
            struct mvk_bo bo;
            if (k->stays) {
                /* it may leave before the job has run */
                if (!mvk_use_share(tail, k->own.objects) || !mvk_use_holding(tail, &k->own)) continue;
                MVK_COUNT(stays_out, 1);
                log_stay(k, "written back for");
            } else if (!batch.count)
                mvk_use_memory(tail, k->img.t.handle, &bo);
            store(last, k, box);
            memset(k->dirty, 0, sizeof k->dirty);
            memset(k->behind, 0, sizeof k->behind);
            k->want = false;
        }
        batch.current = current;
        if (last) cb[ncb++] = last, uses[nu++] = tail;
    }
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (!k->live || !k->stays) continue;
        join(k->behind, k->dirty);
        memset(k->dirty, 0, sizeof k->dirty);
    }
    *uses_n = nu, *cb_n = ncb;
}
/* With the lock. then: runs when the job has, before its objects go. */
static bool submit(unsigned cause, void (*then)(void *), void *arg) {
    bool ok = true;
    land(); /* the picture before comes first, and its caller waits for all */
    const bool dirty = is_dirty();
    if (batch.count || dirty) {
        announce(cause);
        struct mvk_use tail;
        static struct mvk_use *uses[PENDING + 1];
        static VkCommandBuffer cb[PENDING * MVK_PASS_CBS + 1];
        uint32_t nu = 0, ncb = 0;
        char why[300] = "";
        bool have;
        gather(&tail, dirty, &have, uses, &nu, cb, &ncb, why, sizeof why);
        ok = !ncb || (mvk_passlog() && mvk_switched("passtime") ? run_timed(uses, nu, cb, why, sizeof why)
                                                                : mvk_run_many(uses, nu, cb, ncb, why, sizeof why));
        for (uint32_t i = 0; i < batch.count; i++) {
            const struct mfrp_output *o = &batch.pending[i].output;
            /* where it drew is not known: everywhere; after a failure nothing is known */
            if (o->mark) o->mark(o->sid, o->width, o->height, 0, 0, ok ? o->width : 0, ok ? o->height : 0);
        }
        for (uint32_t i = 0; ok && i < batch.count; i++)
            mvk_draw_times_report(&batch.pending[i].use, i);
        if (ok && then) then(arg);
        if (!ok) {
            mvk_lasting_drop(); /* what was to fill them has not run */
            lost();
            fprintf(stderr, "[malum:vk] a batch of %u passes failed: %s\n", batch.count, why);
            for (uint32_t i = 0; i < batch.count; i++)
                if (finishing && batch.pending[i].ticket == finishing) finishing->failed = 1;
        }
        for (uint32_t i = 0; i < batch.count; i++) {
            if (batch.open && batch.ndone < DONE)
                batch.done[batch.ndone++] = batch.pending[i].use;
            else if (!batch.open)
                mvk_use_end(&batch.pending[i].use);
            /* with DONE full the use is leaked: only a pass held open over dozens of submissions gets there */
        }
        batch.count = 0;
        if (have) mvk_use_end(&tail);
    }
    asked_from = NULL;
    if (!batch.open) {
        for (uint32_t i = 0; i < batch.ndone; i++)
            mvk_use_end(&batch.done[i]);
        batch.ndone = 0;
        drop_images();
        mvk_lasting_collect(mvk_lasting_next());
    } else
        /* the CPU may write now: textures are read again, targets of the open pass are loaded again */
        for (unsigned i = 0; i < IMAGES; i++) {
            struct mvk_kept *k = &batch.image[i];
            if (!k->target) k->live = false;
            if (!k->stays) memset(k->valid, 0, sizeof k->valid);
        }
    return ok;
}
bool mvk_batch_flush(unsigned cause) {
    lock();
    const bool other = cause == MVK_END_OTHER; /* a job of its own comes, whose memory is not looked at here */
    if (other) wants(NULL);
    const bool ok = submit(cause, NULL, NULL);
    if (other) forget(NULL);
    unlock();
    return ok;
}
static bool overlapping(void) {
    return mvk_batch_on() && !mvk_switched("nooverlap") && !mvk_switched("passtime") &&
           !mvk_draw_times_on();
}
bool mvk_batch_hand_over(void) {
    struct mvk_job j = {0};
    lock();
    bool ok = batch.count && !batch.open && overlapping();
    if (ok) {
        uint32_t cbs = 1, writes = IMAGES;
        for (uint32_t i = 0; i < batch.count; i++)
            cbs += batch.pending[i].count, writes += batch.pending[i].nwrote;
        j.use = calloc(batch.count + 1, sizeof *j.use), j.cb = calloc(cbs, sizeof *j.cb);
        j.pass = calloc(batch.count, sizeof *j.pass), j.wrote = calloc(writes, sizeof *j.wrote);
        ok = j.use && j.cb && j.pass && j.wrote;
        if (ok) land(); /* one at a time */
    }
    if (ok) {
        announce(MVK_END_BARRIER);
        for (unsigned i = 0; i < IMAGES; i++) {
            const struct mvk_kept *k = &batch.image[i];
            if (k->live && k->target && (!k->stays || k->touched)) j.wrote[j.writes++] = (struct mvk_job_write){k->img.buffer, k->surface};
        }
        for (uint32_t i = 0; i < batch.count; i++) {
            const struct pending *p = &batch.pending[i];
            j.pass[j.passes++] = (struct mvk_job_pass){p->ticket, p->output};
            for (uint32_t w = 0; w < p->nwrote; w++)
                j.wrote[j.writes++] = (struct mvk_job_write){p->wrote[w].buffer, p->wrote[w].surface};
        }
        struct mvk_use tail, *uses[PENDING + 1];
        bool have;
        char why[300] = "";
        gather(&tail, is_dirty(), &have, uses, &j.uses, j.cb, &j.cbs, why, sizeof why);
        uint32_t holds = 0;
        for (uint32_t i = 0; i < j.uses; i++) {
            mvk_use_copy_now(uses[i]); /* the plug-in fills its buffers again when -commit returns */
            holds += mvk_use_buffers(uses[i], NULL);
            j.use[i] = *uses[i];
        }
        if (have && j.uses == batch.count) mvk_use_end(&tail); /* without commands */
        j.held = calloc(holds + 1, sizeof *j.held);
        for (uint32_t i = 0; j.held && i < j.uses; i++)
            j.holds += mvk_use_buffers(&j.use[i], j.held + j.holds);
        const bool known = j.held;
        for (uint32_t i = 0; i < batch.ndone; i++)
            mvk_use_end(&batch.done[i]);
        batch.count = batch.ndone = 0;
        drop_images();
        j.number = mvk_lasting_next();
        MVK_COUNT(handed, 1);
        mvk_flight_hand_over(&j);
        if (!known) land(); /* nobody could tell what it uses */
    } else
        mvk_job_free(&j);
    asked_from = NULL;
    unlock();
    return ok;
}
void mvk_batch_settle(uint32_t handle) {
    struct mvk_bo bo;
    lock();
    if (mvk_bo_get(handle, &bo)) {
        if (wants(&bo) || written(&bo))
            submit(MVK_END_WAIT, NULL, NULL);
        else if (mvk_flight_uses(&bo, true))
            land();
    }
    unlock();
}
/* The surface may have been given another size or format since the image was made. */
static bool part_of(const struct mvk_image *image, const struct mvk_bo *bo, const struct mvk_screen_part *p) {
    uint64_t first = 0;
    return mvk_bo_at(bo, p->source, &first) && image->base + image->t.offset == first && image->t.width == p->width &&
           image->t.height == p->height && image->t.pitch == p->pitch &&
           (image->t.pixel_format == 115) == (p->format == 115) && p->box[0] < p->box[2] && p->box[1] < p->box[3] &&
           p->box[2] <= image->t.width && p->box[3] <= image->t.height;
}
bool mvk_batch_read(const struct mvk_screen_part *part) {
    const uint32_t *box = part->box;
    struct mvk_bo bo;
    struct mvk_use u = {0};
    struct mvk_kept *k = NULL;
    bool ok = true;
    lock();
    if (mvk_bo_get(part->handle, &bo) && bo.id) {
        if (mvk_flight_uses(&bo, true)) land();
        for (unsigned i = 0; i < IMAGES && !k; i++)
            if (batch.image[i].live && batch.image[i].stays && batch.image[i].surface == bo.id) k = &batch.image[i];
    }
    /* what the next picture draws is not in the image yet, and is not meant */
    if (k && !empty(k->behind)) {
        ok = part_of(&k->img, &bo, part) && mvk_use_begin(&u, NULL, 0) && mvk_use_share(&u, k->own.objects) && mvk_use_holding(&u, &k->own);
        VkCommandBuffer cb = ok ? mvk_use_commands(&u) : VK_NULL_HANDLE;
        ok = cb != VK_NULL_HANDLE;
        if (ok) {
            mvk_barrier(cb);
            mvk_image_store(cb, &k->img, box);
            mvk_barrier(cb);
            mvk_use_rows(&u, &k->img, box, true);
        }
        unlock();
        ok = ok && mvk_run(&u, &cb, 1, NULL, 0);
        if (u.commands) mvk_use_end(&u);
        return ok;
    }
    unlock();
    return ok;
}
struct mvk_kept *mvk_batch_shown(uint32_t handle, struct mvk_use *u, struct mvk_image *out) {
    struct mvk_bo bo;
    struct mvk_kept *found = NULL;
    lock();
    if (mvk_bo_get(handle, &bo) && bo.id) {
        bool known = false;
        for (unsigned i = 0; i < SHOWN; i++)
            known |= batch.shown[i] == bo.id;
        if (!known) batch.shown[batch.next_shown++ % SHOWN] = bo.id;
        if (mvk_flight_uses(&bo, true)) land();
        for (unsigned i = 0; i < IMAGES && !found; i++) {
            struct mvk_kept *k = &batch.image[i];
            const uint32_t *v = k->valid;
            /* with all of the picture, and nothing of the next one: that has not run */
            if (k->live && k->stays && k->surface == bo.id && empty(k->dirty) && !k->open && !v[0] && !v[1] &&
                v[2] == k->img.t.width && v[3] == k->img.t.height)
                found = k;
            else if (k->live && k->stays)
                log_stay(k, k->surface == bo.id ? "is not shown from its image" : "is another than is shown");
        }
        if (found && (!mvk_use_share(u, found->own.objects) || !mvk_use_holding(u, &found->own))) found = NULL;
        if (found) *out = found->img, found->used = batch.number;
    }
    unlock();
    return found;
}
/* Something pending writes the buffer: a target of a pass, which memory has not got yet. Buffers that only are read,
 * vertices and constants, are not. With the lock. */
static bool written(const struct mvk_bo *bo) {
    for (unsigned i = 0; i < IMAGES; i++) {
        const struct mvk_kept *k = &batch.image[i];
        if (k->live && k->target && (!empty(k->dirty) || !empty(k->open_dirty)) &&
            overlaps(k, bo->buffer, bo->id, 0, bo->size))
            return true;
    }
    for (uint32_t i = 0; i < batch.count; i++)
        for (uint32_t w = 0; w < batch.pending[i].nwrote; w++)
            if (batch.pending[i].wrote[w].buffer == bo->buffer ||
                (bo->id && batch.pending[i].wrote[w].surface == bo->id))
                return true;
    return false;
}
/* The CPU reads the buffer, or has written it and cleans its caches: what only reads it may run later, its copies
 * are made then. 0: a buffer in host memory, as all of WindowServer's are. Passes read a copy of it (its mirror), a
 * kernel that writes one is not queued, so there is nothing to wait for; waiting cost 20 submissions a picture. */
void mvk_batch_wait_writes(uint32_t handle, void *asker) {
    lock();
    struct mvk_bo bo;
    asked_from = asker;
    if (handle && mvk_bo_get(handle, &bo)) {
        if (wants(&bo) || written(&bo))
            submit(MVK_END_WAIT, NULL, NULL);
        else if (mvk_flight_uses(&bo, true))
            land();
        mvk_lasting_touched(&bo);
    }
    asked_from = NULL;
    unlock();
}
/* The CPU is about to write the buffer: submits only if something pending uses it. 0: whatever it is */
void mvk_batch_wait(uint32_t handle, void *asker) {
    lock();
    asked_from = asker;
    struct mvk_bo bo;
    bool used = !handle || (mvk_bo_get(handle, &bo) && bo.surface);
    for (uint32_t i = 0; !used && i < batch.count; i++)
        used = mvk_use_holds(&batch.pending[i].use, handle);
    const bool named = handle && mvk_bo_get(handle, &bo);
    wants(named ? &bo : NULL);
    if (used)
        submit(MVK_END_WAIT, NULL, NULL);
    else if (mvk_bo_get(handle, &bo) && mvk_flight_uses(&bo, false))
        land();
    if (handle && mvk_bo_get(handle, &bo)) mvk_lasting_touched(&bo);
    forget(named ? &bo : NULL);
    asked_from = NULL;
    unlock();
}

/* --- while a pass is encoded --------------------------------------------- */
bool mvk_batch_begin(struct mvk_use *u) {
    lock();
    const bool claimed = !batch.open; /* one pass at a time */
    if (claimed) {
        unsigned live = 0;
        for (unsigned i = 0; i < IMAGES; i++)
            live += batch.image[i].live;
        if (live > IMAGES / 2) submit(MVK_END_OTHER, NULL, NULL);
        batch.open = 1;
        batch.current = u;
    }
    unlock();
    return claimed;
}
static struct mvk_kept *keep(const struct mvk_image *img, uint64_t lo, uint64_t hi, const struct mvk_bo *bo,
                             bool target) {
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (k->live) continue;
        *k = (struct mvk_kept){.img = *img,
                               .lo = lo,
                               .hi = hi,
                               .surface = bo->id,
                               .live = true,
                               .target = target};
        k->img.next = NULL;
        return k;
    }
    return NULL;
}
static struct mvk_kept *target_locked(struct mvk_images *list, struct mvk_use *u, VkCommandBuffer copy,
                                      const struct mfcs_texture *t, VkImageUsageFlags usage, char *err,
                                      size_t err_size) {
    struct mvk_bo bo;
    uint64_t lo, hi;
    if (!mvk_use_memory(u, t->handle, &bo) || !mvk_image_range(t, &bo, &lo, &hi))
        return mvk_fail(err, err_size, "a target without memory"), NULL;
    struct mvk_kept *found = NULL;
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (!k->live || !overlaps(k, bo.buffer, bo.id, lo, hi)) continue;
        if (k->target && k->img.buffer == bo.buffer && mvk_same_texture(&k->img.t, t) &&
            k->img.usage == usage) {
            found = k;
            continue;
        }
        /* the new image may load, or leave, what this one holds: memory first */
        if (!empty(k->dirty) || !empty(k->behind)) {
            k->want = true;
            submit(MVK_END_OTHER, NULL, NULL);
        }
        if (k->live) write_back(copy, k); /* what the open pass itself drew, or what stayed has */
        leave(k, u);
    }
    if (found) {
        found->open = found->touched = true;
        found->used = batch.number;
        return found;
    }
    list->tiled = may_stay(bo.id, hi - lo);
    struct mvk_image *img = mvk_image_get(list, u, copy, t, usage, false, err, err_size);
    const bool stays = list->tiled && img && !img->direct;
    list->tiled = false;
    if (!img) return NULL;
    struct mvk_kept *k = keep(img, lo, hi, &bo, true);
    if (!k) return mvk_fail(err, err_size, "too many images in one batch"), NULL;
    k->open = k->touched = true;
    if (stays) stay(k, u, t->handle);
    return k;
}
struct mvk_kept *mvk_batch_target(struct mvk_images *list, struct mvk_use *u, VkCommandBuffer copy,
                                  const struct mfcs_texture *t, VkImageUsageFlags usage, char *err,
                                  size_t err_size) {
    lock();
    struct mvk_kept *k = target_locked(list, u, copy, t, usage, err, err_size);
    unlock();
    return k;
}
struct mvk_image *mvk_kept_image(struct mvk_kept *k) {
    return &k->img;
}
/* Textures of memory that is drawn over are old from here on. */
static void outdate(const struct mvk_kept *target) {
    mvk_lasting_written(target->img.buffer, target->lo, target->hi);
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (k->live && !k->target &&
            overlaps(k, target->img.buffer, target->surface, target->lo, target->hi))
            k->live = false;
    }
}
void mvk_batch_drawn(struct mvk_kept *k, const uint32_t *box) {
    const uint32_t all[4] = {0, 0, k->img.t.width, k->img.t.height};
    lock();
    join(k->open_dirty, box ? box : all);
    outdate(k);
    unlock();
}
/* The image gets what it lacks of 'box' from memory, and with it the box around that and what it has: the pixels
 * it has stay. Returns the bytes copied. */
static uint64_t load(VkCommandBuffer copy, struct mvk_kept *k, const uint32_t *box) {
    uint32_t want[4] = {0, 0, 0, 0}, *v = k->valid;
    join(want, v);
    join(want, box);
    uint64_t bytes = 0;
    if (empty(v))
        bytes = mvk_image_load(copy, &k->img, want);
    else {
        const uint32_t strip[4][4] = {{want[0], want[1], want[2], v[1]},
                                      {want[0], v[3], want[2], want[3]},
                                      {want[0], v[1], v[0], v[3]},
                                      {v[2], v[1], want[2], v[3]}};
        for (unsigned i = 0; i < 4; i++)
            if (!empty(strip[i])) bytes += mvk_image_load(copy, &k->img, strip[i]);
    }
    /* what the CPU wrote: copied into the image, or read where it is */
    if ((bytes || k->img.direct) && batch.current) mvk_use_rows(batch.current, &k->img, want, false);
    MVK_COUNT(target_in, bytes);
    memcpy(v, want, 16);
    return bytes;
}
void mvk_batch_ended(struct mvk_kept *k, VkCommandBuffer copy, const uint32_t *box) {
    const uint32_t all[4] = {0, 0, k->img.t.width, k->img.t.height};
    const uint32_t *drawn = box ? box : all;
    lock();
    if (box && !empty(box)) /* loaded: what the image lacks of it and of what it has */
        MVK_COUNT(kept_in, (int64_t)mvk_box_bytes(&k->img, box) -
                               (int64_t)load(copy, k, k->stays ? all : box)); /* the screen shows all of it */
    else if (!box)
        memcpy(k->valid, all, 16);
    join(k->dirty, k->open_dirty);
    join(k->dirty, drawn);
    memset(k->open_dirty, 0, sizeof k->open_dirty);
    k->open = false;
    MVK_COUNT(kept_out, mvk_box_bytes(&k->img, drawn)); /* what a pass of its own would have written back */
    outdate(k);
    unlock();
}
/* Whether a texture reads the target's pixels as they are: then its image serves, and memory need not have them.
 * Not while the pass draws into it. */
static bool reads_target(const struct mvk_kept *k, const struct mfcs_texture *t, const struct mvk_bo *bo) {
    const struct mfcs_texture *d = &k->img.t;
    return !k->open && k->img.buffer == bo->buffer && t->handle == d->handle && t->va == d->va &&
           t->offset == d->offset && t->width == d->width && t->height == d->height && t->pitch == d->pitch &&
           t->pixel_format == d->pixel_format && t->kind == MFCS_TEX_2D && d->kind == MFCS_TEX_2D &&
           t->levels <= 1 && t->layers <= 1 && (!t->swizzle || t->swizzle == MFCS_SWIZZLE_IDENTITY);
}
struct mvk_image *mvk_batch_sampled(VkCommandBuffer copy, const struct mfcs_texture *t,
                                    const struct mvk_bo *bo, uint64_t lo, uint64_t hi,
                                    VkImageUsageFlags usage) {
    struct mvk_kept *found = NULL;
    lock();
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (!k->live || !overlaps(k, bo->buffer, bo->id, lo, hi)) continue;
        if (k->target && reads_target(k, t, bo)) {
            const uint32_t all[4] = {0, 0, k->img.t.width, k->img.t.height};
            mvk_barrier(copy);
            load(copy, k, all);
            mvk_barrier(copy);
            k->used = batch.number;
            found = k;
        } else if (k->target)
            write_back(copy, k);
        else if (k->img.buffer == bo->buffer && mvk_same_texture(&k->img.t, t) && k->img.usage == usage)
            found = k;
    }
    unlock();
    return found ? &found->img : NULL;
}
void mvk_batch_keep_texture(const struct mvk_image *img, const struct mvk_bo *bo, uint64_t lo, uint64_t hi) {
    lock();
    keep(img, lo, hi, bo, false); /* with no room it is read again next time */
    unlock();
}
/* A buffer is bound that a kept target has newer pixels of. The CPU may copy it when the job starts (mvk_use_copy),
 * so this cannot wait for a command: submit. */
void mvk_batch_buffer_read(const struct mvk_bo *bo) {
    lock();
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (k->live && k->target && (!empty(k->dirty) || !empty(k->behind)) &&
            overlaps(k, bo->buffer, bo->id, 0, bo->size)) {
            k->want = true;
            submit(MVK_END_OTHER, NULL, NULL);
            break;
        }
    }
    unlock();
}
bool mvk_batch_end(struct mvk_use *u, const VkCommandBuffer *cb, uint32_t count, struct mfrp_ticket *ticket,
                   const struct mfrp_output *output, unsigned cause, void (*then)(void *), void *arg) {
    lock();
    if (batch.count == PENDING) submit(MVK_END_OTHER, NULL, NULL);
    struct pending *p = &batch.pending[batch.count++];
    p->use = *u;
    memset(u, 0, sizeof *u);
    memcpy(p->cb, cb, count * sizeof *cb);
    p->count = count;
    p->ticket = ticket;
    p->output = *output;
    p->nwrote = 0;
    MVK_COUNT(batched, 1);
    batch.open = 0;
    batch.current = NULL;
    bool ok = true;
    if (cause != MVK_END_NONE)
        ok = submit(cause, then, arg);
    else if (batch.count == PENDING)
        ok = submit(MVK_END_OTHER, NULL, NULL);
    unlock();
    return ok;
}
void mvk_batch_wrote(const struct mvk_bo *bo, uint64_t lo, uint64_t hi) {
    lock();
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (k->live && !k->target && overlaps(k, bo->buffer, bo->id, lo, hi)) k->live = false;
    }
    struct pending *p = batch.count ? &batch.pending[batch.count - 1] : NULL;
    if (p && p->nwrote < WRITTEN) {
        p->wrote[p->nwrote].buffer = bo->buffer;
        p->wrote[p->nwrote].surface = bo->id;
        p->wrote[p->nwrote].lo = lo;
        p->wrote[p->nwrote].hi = hi;
        p->nwrote++;
    }
    unlock();
}
void mvk_batch_overwritten(const struct mvk_bo *bo, uint64_t lo, uint64_t hi) {
    lock();
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (!k->live || !overlaps(k, bo->buffer, bo->id, lo, hi)) continue;
        /* rare: kernels write their own textures, not targets */
        k->want = true;
        if (k->target && (!empty(k->dirty) || !empty(k->behind))) submit(MVK_END_OTHER, NULL, NULL);
        if (k->stays)
            memset(k->valid, 0, sizeof k->valid), k->want = false;
        else
            k->live = false;
    }
    unlock();
}
/* The pass failed: what was before it runs, and its images go before its objects do. */
void mvk_batch_abort(void) {
    lock();
    batch.open = 0;
    batch.current = NULL;
    mvk_lasting_drop();
    wants(NULL); /* what the pass was to load into images that stay is missing there */
    for (unsigned i = 0; i < IMAGES; i++) {
        memset(batch.image[i].open_dirty, 0, sizeof batch.image[i].open_dirty);
        batch.image[i].open = false;
    }
    submit(MVK_END_OTHER, NULL, NULL);
    /* every job has run; an image that the failed pass took into use never was */
    for (unsigned i = 0; i < IMAGES; i++) {
        struct mvk_kept *k = &batch.image[i];
        if (k->stays) mvk_use_end(&k->own);
        if (k->stays) k->live = k->stays = false;
    }
    unlock();
}

/* --- what the caller waits with (mfcs.h) --------------------------------- */
int mfrp_finish(struct mfrp_ticket *ticket) {
    lock();
    asked_from = __builtin_return_address(0);
    bool pending = false;
    for (uint32_t i = 0; i < batch.count && !pending; i++)
        pending = batch.pending[i].ticket == ticket;
    if (pending) {
        finishing = ticket;
        submit(MVK_END_BARRIER, NULL, NULL);
        finishing = NULL;
    } else if (mvk_flight_has(ticket))
        land();
    const int ok = !ticket->failed;
    ticket->failed = 0;
    unlock();
    return ok;
}
void mfrp_wait_resource(uint32_t handle) {
    mvk_batch_wait(handle, __builtin_return_address(0));
}
void mfrp_wait_cpu(uint32_t handle, int reads_stay) {
    if (reads_stay)
        mvk_batch_wait_writes(handle, __builtin_return_address(0));
    else
        mvk_batch_wait(handle, __builtin_return_address(0));
}
void mfrp_wait_range(uint32_t handle, uint64_t lo, uint64_t hi) {
    (void)lo, (void)hi;
    mvk_batch_wait(handle, __builtin_return_address(0));
}
void mfrp_wait_draw(uint32_t handle) {
    mvk_batch_wait(handle, __builtin_return_address(0));
}
/* Before a kernel is queued behind the passes, so that its CPU cache maintenance does not race theirs: here the
 * back end does that, around the submission, and a kernel runs after what is pending (mvk_compute.c). */
void mfrp_wait_queued_access(uint32_t handle, uint32_t sid, int presync) {
    (void)handle, (void)sid, (void)presync;
}
int mfrp_resource_busy(uint32_t handle) {
    mvk_batch_wait(handle, __builtin_return_address(0));
    return 0;
}
int mfrp_range_busy(uint32_t handle, uint64_t lo, uint64_t hi) {
    (void)lo, (void)hi;
    mvk_batch_wait(handle, __builtin_return_address(0));
    return 0;
}
void mfrp_draw_barrier(void) {
    asked_from = __builtin_return_address(0);
    mvk_batch_flush(MVK_END_BARRIER);
}
void mfrp_desktop_barrier(void) {
    asked_from = __builtin_return_address(0);
    lock();
    wants(NULL); /* the CPU reads next, whatever it is */
    mvk_batch_flush(MVK_END_BARRIER);
    unlock();
}
