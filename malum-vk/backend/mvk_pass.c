/* Render passes and draws.
 *
 * A pass is one or more segments. A segment is two command buffers: 'copy' brings the memory of the targets and of
 * the textures into images while 'draw' records the draws, and they run in this order. A barrier inside the pass ends
 * a segment: the targets go back to memory, and the textures of the draws after it are copied from there again.
 *
 * A target that is loaded is copied only in the box around the pass's scissors, both ways: no draw reaches further,
 * and its memory outside stays as it is. The box is known when the pass ends, so the copy in is recorded then, into
 * the first 'copy', which runs before all draws. */
#include "mvk.h"
#include <time.h>

enum { QUERIES = 64 };
/* Stretches of draws whose samples are counted, and what for */
struct counting {
    struct counting *next;
    VkQueryPool pool;
    uint32_t used, entry[QUERIES];
};
struct mfrp_pass {
    struct mvk_use use;
    struct mfrp_pass_desc d;
    uint32_t width, height;
    struct mvk_images targets, textures;
    struct mvk_image *color[MFRP_MAX_RTS], *zs;
    bool boxed_color[MFRP_MAX_RTS], boxed_zs; /* copied in the box only */
    uint32_t box[4];                          /* x0, y0, x1, y1 around the draws' scissors, empty before any */
    VkImageView view[MFRP_MAX_RTS], zs_view;
    VkCommandBuffer cb[MVK_PASS_CBS];
    uint32_t segments, barriers;
    struct counting *counting;
    uint32_t entry; /* of the next draws; MFRP_NOT_COUNTED: none */
    uint64_t *counts;
    uint32_t ncounts;
    struct mfrp_output output;
    uint64_t began; /* ns */
    /* mvk_batch.c */
    bool batched, queued, stored_textures;
    uint32_t draws; /* for the pass log, with the first draw's functions */
    char first_drawn[48];
    bool timed; /* mvk_draw_times.c */
    struct mfrp_ticket *ticket;
    struct mvk_kept *kept[MFRP_MAX_RTS];
    bool open;  /* the segment is rendering */
    bool drawn; /* something, since the segment began */
    bool wrote; /* a draw may have written to buffers */
    bool read;  /* the last draw read the targets */
};

/* What nobody cares for is cleared to 0: a new image holds what the GPU's memory held before, whoever's it was. */
static VkAttachmentLoadOp load_op(const struct mfrp_attachment *a, bool first) {
    return first && a->load != 1 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
}
static VkClearColorValue clear_value(const struct mvk_format *f, const double c[4]) {
    VkClearColorValue v;
    for (int i = 0; i < 4; i++) {
        if (f->type == MVK_UINT)
            v.uint32[i] = c[i] <= 0 ? 0 : c[i] >= 4294967295.0 ? UINT32_MAX : (uint32_t)c[i];
        else if (f->type == MVK_SINT)
            v.int32[i] = c[i] <= -2147483648.0 ? INT32_MIN : c[i] >= 2147483647.0 ? INT32_MAX : (int32_t)c[i];
        else
            v.float32[i] = f->mtl == MVK_XR && i < 3 ? (float)(c[i] * 510 + 384) / 1023 : (float)c[i];
    }
    return v;
}
static void stop_counting(struct mfrp_pass *p) {
    if (p->entry == MFRP_NOT_COUNTED) return;
    vk.CmdEndQuery(p->cb[2 * p->segments - 1], p->counting->pool, p->counting->used - 1);
}
static bool start_counting(struct mfrp_pass *p) {
    if (p->entry == MFRP_NOT_COUNTED) return true;
    struct counting *c = p->counting;
    if (!c || c->used == QUERIES) {
        struct mvk_object *o = mvk_use_object(&p->use);
        const VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                          .queryType = VK_QUERY_TYPE_OCCLUSION, .queryCount = QUERIES};
        c = calloc(1, sizeof *c);
        if (!o || !c || vk.CreateQueryPool(gpu.dev, &ci, NULL, &o->queries) != VK_SUCCESS) {
            free(c);
            p->entry = MFRP_NOT_COUNTED;
            return false;
        }
        c->pool = o->queries;
        c->next = p->counting;
        p->counting = c;
        /* this command buffer runs before the draws */
        vk.CmdResetQueryPool(p->cb[2 * p->segments - 2], c->pool, 0, QUERIES);
    }
    c->entry[c->used] = p->entry;
    vk.CmdBeginQuery(p->cb[2 * p->segments - 1], c->pool, c->used++, VK_QUERY_CONTROL_PRECISE_BIT);
    return true;
}
int mfrp_pass_count(struct mfrp_pass *p, uint32_t entry) {
    if (!p->open || entry == p->entry) return p->open;
    stop_counting(p);
    p->entry = entry;
    return start_counting(p);
}
void mfrp_pass_counts(struct mfrp_pass *p, uint64_t *counts, uint32_t n) {
    p->counts = counts;
    p->ncounts = n;
}
static bool read_counts(const struct mfrp_pass *p, char *err, size_t err_size) {
    if (!p->counts) return true;
    memset(p->counts, 0, p->ncounts * sizeof *p->counts);
    for (const struct counting *c = p->counting; c; c = c->next) {
        uint64_t n[QUERIES];
        MVK_TRY(vk.GetQueryPoolResults(gpu.dev, c->pool, 0, c->used, sizeof n, n, sizeof *n,
                                       VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT),
                err, err_size);
        for (uint32_t i = 0; i < c->used; i++)
            if (c->entry[i] < p->ncounts) p->counts[c->entry[i]] += n[i];
    }
    return true;
}
struct reading {
    const struct mfrp_pass *p;
    char *err;
    size_t err_size;
    bool ok;
};
/* "picture 7: 1920x1080 c0 fmt 80 load 1 store 1 surface, 12 draws of v+f, batched" */
static void log_pass(const struct mfrp_pass *p) {
    char line[320];
    int n = snprintf(line, sizeof line, "picture %llu: %ux%u", (unsigned long long)mvk_stats.presents,
                     p->width, p->height);
    for (unsigned i = 0; i < MFRP_MAX_RTS && n < (int)sizeof line; i++) {
        const struct mfrp_attachment *a = &p->d.color[i];
        if (!p->color[i]) continue;
        struct mvk_bo bo;
        n += snprintf(line + n, sizeof line - n, " c%u fmt %u load %u store %u%s", i, a->pixel_format,
                      a->load, a->store, mvk_bo_get(a->handle, &bo) && bo.surface ? " surface" : "");
    }
    if (n < (int)sizeof line)
        snprintf(line + n, sizeof line - n, "%s, box %u,%u-%u,%u, %u draws, first %s%s%s",
                 p->d.depth.handle ? " depth" : "", p->box[0], p->box[1], p->box[2], p->box[3], p->draws,
                 p->first_drawn, p->batched ? ", batched" : "", p->output.mark ? ", output" : "");
    mvk_log(line);
}
static void count_after(void *arg) {
    struct reading *r = arg;
    r->ok = read_counts(r->p, r->err, r->err_size);
}
static bool begin_segment(struct mfrp_pass *p, char *err, size_t err_size) {
    if (p->segments == MVK_MAX_SEGMENTS) return mvk_fail(err, err_size, "too many barriers in one pass");
    const bool first = !p->segments;
    VkCommandBuffer copy = mvk_use_commands(&p->use), draw = mvk_use_commands(&p->use);
    if (!copy || !draw) return mvk_fail(err, err_size, "no memory for commands");
    p->cb[2 * p->segments] = copy;
    p->cb[2 * p->segments + 1] = draw;
    p->segments++;
    p->drawn = false;
    mvk_barrier(copy);
    const struct mfrp_pass_desc *d = &p->d;
    VkRenderingAttachmentInfo ca[MFRP_MAX_RTS], za, sa;
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) {
        const struct mfrp_attachment *a = &d->color[i];
        ca[i] = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                            .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
        if (!a->pixel_format || !a->handle) continue;
        if (first) {
            const struct mfcs_texture t = {.handle = a->handle,
                                           .va = a->va,
                                           .offset = a->offset,
                                           .width = a->width,
                                           .height = a->height,
                                           .pitch = a->pitch,
                                           .pixel_format = a->pixel_format};
            const bool whole = a->width <= p->width && a->height <= p->height;
            p->boxed_color[i] = a->load == 1 && whole && (p->batched || !mvk_copies_whole());
            if (p->batched) {
                /* later passes of the batch may sample the image itself */
                p->kept[i] =
                    mvk_batch_target(&p->targets, &p->use, copy, &t,
                                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                                         VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                     err, err_size);
                if (!p->kept[i]) return false;
                p->color[i] = mvk_kept_image(p->kept[i]);
            } else
                p->color[i] =
                    mvk_image_get(&p->targets, &p->use, copy, &t,
                                  VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT,
                                  (a->load == 1 && !p->boxed_color[i]) || !whole, err, err_size);
            if (!p->color[i]) return false;
            struct mvk_drawn *drawn = &p->textures.drawn[p->textures.ndrawn++];
            drawn->buffer = p->color[i]->buffer;
            drawn->lo = p->color[i]->base + a->offset;
            drawn->hi = drawn->lo + (uint64_t)a->pitch * a->height;
            p->view[i] = mvk_image_view(&p->use, p->color[i], MF_AIR_TEX_2D, 0);
            if (!p->view[i]) return mvk_fail(err, err_size, "no memory for colour attachment %u", i);
        }
        ca[i].imageView = p->view[i];
        ca[i].loadOp = load_op(a, first);
        ca[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        if (a->load == 2) ca[i].clearValue.color = clear_value(p->color[i]->f, a->clear);
    }
    const bool z = d->depth.pixel_format && d->depth.handle, s = d->stencil.pixel_format && d->stencil.handle;
    if (z || s) {
        const struct mfrp_attachment *a = z ? &d->depth : &d->stencil;
        if (z && s &&
            (d->depth.handle != d->stencil.handle || d->depth.offset != d->stencil.offset ||
             d->depth.pixel_format != 260 || d->stencil.pixel_format != 260))
            return mvk_fail(err, err_size, "depth and stencil in different textures are not supported");
        if (first) {
            const struct mfcs_texture t = {.handle = a->handle,
                                           .va = a->va,
                                           .offset = a->offset,
                                           .width = a->width,
                                           .height = a->height,
                                           .pitch = a->pitch,
                                           .pixel_format = a->pixel_format};
            /* a plane the pass does not have must come back as it was */
            const bool keep = (z && d->depth.load == 1) || (s && d->stencil.load == 1) ||
                              a->width > p->width || a->height > p->height ||
                              (a->pixel_format == 260 && z != s);
            /* every plane loaded, and none that the pass does not have */
            p->boxed_zs = keep && (!z || d->depth.load == 1) && (!s || d->stencil.load == 1) &&
                          !(a->pixel_format == 260 && z != s) && a->width <= p->width && a->height <= p->height &&
                          !mvk_copies_whole();
            p->zs = mvk_image_get(&p->targets, &p->use, copy, &t, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                                  keep && !p->boxed_zs, err, err_size);
            if (!p->zs) return false;
            mvk_use_range(&p->use, p->zs->buffer, 0, UINT64_MAX, true);
            p->zs_view = mvk_image_view(&p->use, p->zs, MF_AIR_TEX_2D, 0);
            if (!p->zs_view) return mvk_fail(err, err_size, "no memory for the depth attachment");
        }
        za = (VkRenderingAttachmentInfo){VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = p->zs_view,
                                         .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = load_op(a, first),
                                         .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
        sa = za;
        if (d->depth.load == 2) za.clearValue.depthStencil.depth = (float)d->depth.clear[0];
        if (s) {
            sa.loadOp = load_op(&d->stencil, first);
            if (d->stencil.load == 2)
                sa.clearValue.depthStencil.stencil = (uint32_t)d->stencil.clear[1] & 0xff;
        }
    }
    vk.CmdBeginRendering(draw, &(VkRenderingInfo){VK_STRUCTURE_TYPE_RENDERING_INFO,
                                                  .renderArea = {{0, 0}, {p->width, p->height}},
                                                  .layerCount = 1, .colorAttachmentCount = MFRP_MAX_RTS,
                                                  .pColorAttachments = ca, .pDepthAttachment = z ? &za : NULL,
                                                  .pStencilAttachment = s ? &sa : NULL});
    p->open = true;
    return start_counting(p) || mvk_fail(err, err_size, "no memory for counting");
}
/* last: only what the pass's store actions ask for; else everything, for the draws after it */
static void end_segment(struct mfrp_pass *p, bool last) {
    VkCommandBuffer copy = p->cb[2 * p->segments - 2], draw = p->cb[2 * p->segments - 1];
    const struct mfrp_pass_desc *d = &p->d;
    stop_counting(p);
    vk.CmdEndRendering(draw);
    p->open = false;
    mvk_barrier(copy);
    mvk_barrier(draw);
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++)
        if (p->color[i] && p->batched) {
            /* kept in the image, whatever the store action says: more stored than asked is allowed */
            const uint32_t *box = p->boxed_color[i] ? p->box : NULL;
            if (last)
                mvk_batch_ended(p->kept[i], p->cb[0], box);
            else
                mvk_batch_drawn(p->kept[i], box);
        } else if (p->color[i]) {
            /* what is read of the target, and written: the rows of the box */
            const uint32_t *box = p->boxed_color[i] ? p->box : NULL;
            const bool stored = !last || d->color[i].store;
            mvk_use_rows(&p->use, p->color[i], box, stored);
            if (stored) MVK_COUNT(target_out, mvk_image_store(draw, p->color[i], box));
        }
    const bool z = d->depth.handle && d->depth.store, s = d->stencil.handle && d->stencil.store;
    if (p->zs && (!last || z || s))
        MVK_COUNT(target_out, mvk_image_store(draw, p->zs, p->boxed_zs ? p->box : NULL));
    for (const struct mvk_image *i = p->textures.first; i; i = i->next)
        if (i->written) {
            mvk_image_store(draw, i, NULL);
            p->stored_textures = true;
        }
    mvk_images_drop(&p->textures);
    mvk_barrier(draw);
    if (!last) return;
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++)
        if (p->color[i] && p->boxed_color[i] && !p->batched)
            MVK_COUNT(target_in, mvk_image_load(p->cb[0], p->color[i], p->box));
    if (p->zs && p->boxed_zs) MVK_COUNT(target_in, mvk_image_load(p->cb[0], p->zs, p->box));
    mvk_barrier(p->cb[0]);
}
void mfrp_pass_abort(struct mfrp_pass *p) {
    if (!p) return;
    if (p->batched) mvk_batch_abort();
    mvk_images_drop(&p->textures);
    mvk_images_drop(&p->targets);
    for (struct counting *c = p->counting, *n; c; c = n) {
        n = c->next;
        free(c);
    }
    mvk_use_end(&p->use);
    free(p);
}
struct mfrp_pass *mfrp_pass_begin(const struct mfrp_pass_desc *d, char *err, size_t err_size) {
    if (d->samples > 1) return mvk_fail(err, err_size, "multisampling is not supported yet"), NULL;
    if (d->layers > 1) return mvk_fail(err, err_size, "layered rendering is not supported yet"), NULL;
    struct mfrp_pass *p = calloc(1, sizeof *p);
    if (!p) return mvk_fail(err, err_size, "no memory"), NULL;
    p->d = *d;
    p->began = mvk_now();
    p->entry = MFRP_NOT_COUNTED;
    p->width = d->width;
    p->height = d->height;
    /* never beyond a target */
    const struct mfrp_attachment *all[MFRP_MAX_RTS + 2] = {&d->depth, &d->stencil};
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++)
        all[2 + i] = &d->color[i];
    for (unsigned i = 0; i < MFRP_MAX_RTS + 2; i++) {
        if (!all[i]->pixel_format || !all[i]->handle) continue;
        if (!p->width || all[i]->width < p->width) p->width = all[i]->width;
        if (!p->height || all[i]->height < p->height) p->height = all[i]->height;
    }
    /* Batched: colour targets the size of the pass, and one pass at a time */
    bool batched = mvk_batch_on() && !d->depth.handle && !d->stencil.handle;
    for (unsigned i = 0; batched && i < MFRP_MAX_RTS; i++)
        if (d->color[i].pixel_format && d->color[i].handle)
            batched = d->color[i].width == p->width && d->color[i].height == p->height;
    if (!p->width || !p->height)
        mvk_fail(err, err_size, "a pass without a size");
    else if (mvk_use_begin(&p->use, err, err_size)) {
        p->batched = p->textures.batched = batched && mvk_batch_begin(&p->use);
        if (!p->batched) mvk_batch_flush(MVK_END_OTHER); /* what is pending runs first */
        p->timed = p->batched && mvk_draw_times_on();
        if (begin_segment(p, err, err_size)) return p;
    }
    mfrp_pass_abort(p);
    return NULL;
}
int mfrp_pass_barrier(struct mfrp_pass *p, char *err, size_t err_size) {
    if (!p->drawn) return 1;
    p->barriers++;
    if (!p->open) return mvk_fail(err, err_size, "the pass has failed before");
    end_segment(p, false);
    return begin_segment(p, err, err_size);
}
uint32_t mfrp_debug_pass_barriers(const struct mfrp_pass *p) {
    return p->barriers;
}
int mfrp_pass_end(struct mfrp_pass *p, uint64_t *gpu_us, char *err, size_t err_size) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    bool ok = p->open || mvk_fail(err, err_size, "the pass has failed before");
    /* batched: what the last segment says is drawn and the pass joining the batch are one step for other threads */
    const bool joining = ok && p->batched;
    if (joining) mvk_batch_hold(true);
    if (ok) end_segment(p, true);
    if (joining && mvk_batch_test_point) mvk_batch_test_point();
    MVK_COUNT(passes, 1);
    if (mvk_passlog()) log_pass(p);
    const uint64_t encoded = mvk_now() - p->began;
    MVK_COUNT(encode_ns, encoded);
    mvk_stall("a pass, from its beginning to its submission", encoded, false);
    if (ok && p->batched) {
        /* runs now: not queued, or something waits for what it writes besides the targets */
        const unsigned cause = !p->queued                                      ? MVK_END_NOT_QUEUED
                               : p->counting || p->wrote || p->stored_textures ? MVK_END_OTHER
                                                                               : MVK_END_NONE;
        struct reading r = {p, err, err_size, true};
        p->batched = false; /* the batch has it from here */
        ok = mvk_batch_end(&p->use, p->cb, 2 * p->segments, p->ticket, &p->output, cause, count_after, &r) &&
             r.ok;
        p->output.mark = NULL; /* the batch's to report */
        mvk_batch_hold(false);
    } else
        ok = ok && mvk_run(&p->use, p->cb, 2 * p->segments, err, err_size) && read_counts(p, err, err_size);
    clock_gettime(CLOCK_MONOTONIC, &b);
    if (gpu_us) *gpu_us = (uint64_t)((b.tv_sec - a.tv_sec) * 1000000 + (b.tv_nsec - a.tv_nsec) / 1000);
    if (p->output.mark) {
        /* where it drew is not known: everywhere; after a failure nothing is known */
        const struct mfrp_output *o = &p->output;
        o->mark(o->sid, o->width, o->height, 0, 0, ok ? o->width : 0, ok ? o->height : 0);
    }
    mfrp_pass_abort(p);
    return ok;
}
int mfrp_pass_end_mip(struct mfrp_pass *p, const struct mfcs_texture *root, uint64_t next_gen,
                      uint64_t *gpu_us, char *err, size_t err_size) {
    (void)root, (void)next_gen; /* for a cache of copies, which this back end does not have */
    return mfrp_pass_end(p, gpu_us, err, err_size);
}
void mfrp_enqueue(struct mfrp_pass *p, struct mfrp_ticket *ticket) {
    p->queued = ticket != NULL;
    p->ticket = ticket;
}
void mfrp_track_output(struct mfrp_pass *p, struct mfrp_output output) {
    p->output = output;
}
int mfrp_pass_set_color_store(struct mfrp_pass *p, unsigned index, uint8_t store, uint8_t resolve, char *err,
                              size_t err_size) {
    if (index >= MFRP_MAX_RTS || !p->color[index])
        return mvk_fail(err, err_size, "the pass has no colour attachment %u", index);
    if (resolve) return mvk_fail(err, err_size, "colour attachment %u has no resolve texture", index);
    p->d.color[index].store = store;
    return 1;
}
int mfrp_pass_set_zs_store(struct mfrp_pass *p, uint8_t stencil, uint8_t store) {
    struct mfrp_attachment *a = stencil ? &p->d.stencil : &p->d.depth;
    if (!a->handle) return 0;
    a->store = store;
    return 1;
}

/* --- draws --------------------------------------------------------------- */
static struct mvk_variant_key variant_key(const struct mfrp_draw_state *st, uint8_t primitive, bool pending) {
    struct mvk_variant_key k;
    memset(&k, 0, sizeof k); /* compared with memcmp */
    k.storage[0] = mvk_storage_mask(&st->pipeline->stage[0], st->vs.buffers, pending);
    if (st->pipeline->stage[1].nir)
        k.storage[1] = mvk_storage_mask(&st->pipeline->stage[1], st->fs.buffers, pending);
    k.srgb[0] = mvk_srgb_mask(&st->pipeline->stage[0], st->vs.textures);
    k.srgb[1] = mvk_srgb_mask(&st->pipeline->stage[1], st->fs.textures);
    k.xr[0] = mvk_xr_mask(&st->pipeline->stage[0], st->vs.textures);
    k.xr[1] = mvk_xr_mask(&st->pipeline->stage[1], st->fs.textures);
    k.topology = primitive == 0 ? 0 : primitive < 3 ? 1 : 2;
    k.lines = st->fill_lines != 0;
    k.depth_clamp = st->depth_clamp != 0;
    return k;
}
static bool matches(const struct mfrp_pass *p, const struct mfrp_pipeline_desc *d, char *err,
                    size_t err_size) {
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++)
        if (d->color[i].pixel_format != (p->color[i] ? p->d.color[i].pixel_format : 0))
            return mvk_fail(err, err_size, "colour attachment %u: the pipeline has format %u, the pass %u", i,
                            d->color[i].pixel_format, p->color[i] ? p->d.color[i].pixel_format : 0);
    const uint32_t z = p->d.depth.handle ? p->d.depth.pixel_format : 0,
                   s = p->d.stencil.handle ? p->d.stencil.pixel_format : 0;
    return (d->depth_format == z && d->stencil_format == s) ||
           mvk_fail(err, err_size,
                    "depth and stencil: the pipeline has formats %u and %u, the pass %u and %u",
                    d->depth_format, d->stencil_format, z, s);
}
static void stencil_face(VkCommandBuffer cb, VkStencilFaceFlags face, const struct mfrp_stencil_face *f,
                         uint32_t ref) {
    /* operations and comparisons have the same numbers in both */
    vk.CmdSetStencilOp(cb, face, (VkStencilOp)f->fail, (VkStencilOp)f->pass, (VkStencilOp)f->depth_fail,
                       (VkCompareOp)f->compare);
    vk.CmdSetStencilCompareMask(cb, face, f->read_mask);
    vk.CmdSetStencilWriteMask(cb, face, f->write_mask);
    vk.CmdSetStencilReference(cb, face, ref & 0xff);
}
static VkRect2D scissor_of(const struct mfrp_pass *p, const struct mfrp_draw_state *st) {
    uint32_t x = 0, y = 0, w = p->width, h = p->height;
    if (st->has_scissor) {
        x = st->scissor[0] < p->width ? st->scissor[0] : p->width;
        y = st->scissor[1] < p->height ? st->scissor[1] : p->height;
        w = st->scissor[2] < p->width - x ? st->scissor[2] : p->width - x;
        h = st->scissor[3] < p->height - y ? st->scissor[3] : p->height - y;
    }
    return (VkRect2D){{(int32_t)x, (int32_t)y}, {w, h}};
}
/* The box around what was drawn so far, in steps of 16 pixels across: whole cache lines, and what a copy of the
 * stencil plane needs. */
static void grow_box(struct mfrp_pass *p, VkRect2D r) {
    if (!r.extent.width || !r.extent.height) return;
    const uint32_t x0 = (uint32_t)r.offset.x & ~15u, y0 = (uint32_t)r.offset.y, y1 = y0 + r.extent.height;
    uint32_t x1 = ((uint32_t)r.offset.x + r.extent.width + 15u) & ~15u;
    if (x1 > p->width) x1 = p->width;
    uint32_t *b = p->box;
    const bool empty = !b[2];
    if (empty || x0 < b[0]) b[0] = x0;
    if (empty || y0 < b[1]) b[1] = y0;
    if (x1 > b[2]) b[2] = x1;
    if (y1 > b[3]) b[3] = y1;
}
static void set_state(const struct mfrp_pass *p, VkCommandBuffer cb, const struct mfrp_draw_state *st) {
    /* Metal's clip space has y up, Vulkan's down: a viewport of negative height */
    const double *v = st->viewport;
    vk.CmdSetViewport(cb, 0, 1,
                      &(VkViewport){(float)v[0], (float)(v[1] + v[3]), (float)v[2], (float)-v[3], (float)v[4],
                                    (float)v[5]});
    const VkRect2D r = scissor_of(p, st);
    vk.CmdSetScissor(cb, 0, 1, &r);
    vk.CmdSetCullMode(cb, st->cull_mode == 1   ? VK_CULL_MODE_FRONT_BIT
                          : st->cull_mode == 2 ? VK_CULL_MODE_BACK_BIT
                                               : VK_CULL_MODE_NONE);
    vk.CmdSetFrontFace(cb, st->winding ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE);
    vk.CmdSetBlendConstants(cb, st->has_blend_color ? st->blend_color : (float[4]){0, 0, 0, 0});
    const bool z = p->d.depth.handle != 0;
    vk.CmdSetDepthTestEnable(cb, z && (st->depth_compare != 7 || st->depth_write));
    vk.CmdSetDepthWriteEnable(cb, z && st->depth_write);
    vk.CmdSetDepthCompareOp(cb, (VkCompareOp)st->depth_compare); /* the same numbers */
    vk.CmdSetDepthBoundsTestEnable(cb, z && st->depth_bounds);
    vk.CmdSetDepthBounds(cb, st->depth_bounds ? st->depth_bounds_min : 0,
                         st->depth_bounds ? st->depth_bounds_max : 1);
    vk.CmdSetDepthBiasEnable(cb, st->depth_bias != 0 || st->depth_slope != 0);
    vk.CmdSetDepthBias(cb, st->depth_bias, st->depth_bias_clamp, st->depth_slope);
    vk.CmdSetStencilTestEnable(cb, p->d.stencil.handle && st->stencil_enabled);
    stencil_face(cb, VK_STENCIL_FACE_FRONT_BIT, &st->stencil_front, st->stencil_ref_front);
    stencil_face(cb, VK_STENCIL_FACE_BACK_BIT, &st->stencil_back, st->stencil_ref_back);
}
/* A vertex or index buffer: its memory, or a copy of the caller's bytes */
static bool memory_of(struct mfrp_pass *p, const struct mfcs_buffer *b, VkBuffer *buffer, uint64_t *offset,
                      uint64_t *size) {
    struct mvk_bo bo;
    if (b->bytes && b->bytes_len) {
        void *d = mvk_use_upload(&p->use, b->bytes_len, buffer, offset);
        if (d) memcpy(d, b->bytes, b->bytes_len);
        *size = b->bytes_len;
        return d != NULL;
    }
    uint64_t at;
    if (!mvk_use_bo(&p->use, b->handle, &bo) || !mvk_bo_at(&bo, b->va, &at)) return false;
    mvk_batch_buffer_read(&bo);
    at += b->offset;
    if (at >= bo.size) return false;
    *buffer = bo.buffer;
    *offset = at;
    *size = bo.size - at;
    return true;
}
/* Turnip keeps the order only among draws that read the targets themselves. Between those and the others, either way: */
static void order_targets(VkCommandBuffer cb) {
    const VkPipelineStageFlags2 stages =
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    const VkMemoryBarrier2 m = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                NULL,
                                stages,
                                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                                stages,
                                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
                                    VK_ACCESS_2_INPUT_ATTACHMENT_READ_BIT};
    vk.CmdPipelineBarrier2(cb, &(VkDependencyInfo){VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                                   .dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT,
                                                   .memoryBarrierCount = 1, .pMemoryBarriers = &m});
}
int mfrp_draw(struct mfrp_pass *p, const struct mfrp_draw_state *st, const struct mfrp_draw *dr, char *err,
              size_t err_size) {
    static const VkPrimitiveTopology topology[] = {
        VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP};
    struct mfrp_pipeline *pl = st->pipeline;
    if (!p->open) return mvk_fail(err, err_size, "the pass has failed before");
    if (dr->primitive > 4) return mvk_fail(err, err_size, "primitive type %u", dr->primitive);
    if (!dr->vertex_count || !dr->instance_count || st->viewport[2] == 0 || st->viewport[3] == 0) return 1;
    if (!(st->viewport[2] > 0)) return mvk_fail(err, err_size, "a viewport of width %g", st->viewport[2]);
    if (!matches(p, &pl->d, err, err_size)) return 0;
    const struct mf_air_info *vs = &pl->stage[0].info, *fs = &pl->stage[1].info;
    if ((vs->indirect_count || vs->indirect_texture_count || fs->indirect_count ||
         fs->indirect_texture_count) &&
        !st->indirect_bound)
        return mvk_fail(err, err_size, "%s: what its argument buffers point to is not bound", pl->name);
    const struct mvk_variant_key key = variant_key(st, dr->primitive, p->wrote);
    const struct mvk_variant *v = mvk_variant_get(pl, &key, err, err_size);
    if (v && !mvk_use_pipeline(&p->use, pl)) return mvk_fail(err, err_size, "no memory to keep the pipeline");
    if (!v) return 0;
    VkCommandBuffer copy = p->cb[2 * p->segments - 2], cb = p->cb[2 * p->segments - 1];
    VkDescriptorSet sets[2];
    for (unsigned i = 0; i < 2; i++) {
        const struct mfrp_stage_bindings *b = i ? &st->fs : &st->vs;
        const struct mvk_bindings r = {b->buffers, b->textures, b->samplers, p->view};
        if (!mvk_bind(&p->use, &p->textures, copy, &v->set[i], &pl->stage[i], &r, &sets[i], err,
                      err_size))
            return 0;
    }
    for (uint32_t i = 0; i < MFCS_MAX_BUFFERS; i++) {
        if (!(pl->vertex_buffers >> i & 1)) continue;
        const struct mfrp_vertex_layout *l = &pl->d.layout[i];
        VkBuffer buffer;
        uint64_t offset, size,
            stride = l->stride == MFRP_STRIDE_DYNAMIC ? st->vs.buffers[i].attr_stride : l->stride;
        if (!l->step_function) stride = 0; /* constant: everyone reads the first element */
        if (!memory_of(p, &st->vs.buffers[i], &buffer, &offset, &size))
            return mvk_fail(err, err_size, "%s: vertex buffer %u is not bound", pl->name, i);
        vk.CmdBindVertexBuffers2(cb, i, 1, &buffer, &offset, &size, &stride);
    }
    if (dr->indexed) {
        VkBuffer buffer;
        uint64_t offset, size;
        if (!memory_of(p, &dr->index, &buffer, &offset, &size))
            return mvk_fail(err, err_size, "%s: the index buffer is not bound", pl->name);
        const uint32_t bytes = dr->index_type ? 4 : 2;
        if (offset % bytes)
            return mvk_fail(err, err_size, "index buffer offset %llu", (unsigned long long)offset);
        if (((uint64_t)dr->vertex_start + dr->vertex_count) * bytes > size)
            return mvk_fail(err, err_size, "%u indices from %u on are not in the index buffer",
                            dr->vertex_count, dr->vertex_start);
        vk.CmdBindIndexBuffer(cb, buffer, offset,
                              dr->index_type ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    }
    const bool reads = v->set[1].layout.color_reads;
    if (p->drawn && reads != p->read) order_targets(cb);
    p->read = reads;
    vk.CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, v->pipeline);
    vk.CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, v->layout, 0, 2, sets, 0, NULL);
    set_state(p, cb, st);
    vk.CmdSetPrimitiveTopology(cb, topology[dr->primitive]);
    /* Metal cuts strips at the largest index, always */
    vk.CmdSetPrimitiveRestartEnable(cb, dr->indexed && (dr->primitive == 2 || dr->primitive == 4));
    if (p->timed) mvk_draw_times_before(&p->use, copy, cb, p->draws);
    if (dr->indexed)
        vk.CmdDrawIndexed(cb, dr->vertex_count, dr->instance_count, dr->vertex_start, dr->base_vertex,
                          dr->base_instance);
    else
        vk.CmdDraw(cb, dr->vertex_count, dr->instance_count, dr->vertex_start, dr->base_instance);
    if (p->timed) mvk_draw_times_after(&p->use, cb, pl, st, dr->vertex_count, scissor_of(p, st), reads);
    p->drawn = true;
    grow_box(p, scissor_of(p, st));
    MVK_COUNT(draws, 1);
    if (!p->draws++) snprintf(p->first_drawn, sizeof p->first_drawn, "%s", pl->name);
    p->wrote |= mfrp_pipeline_writes_memory(pl);
    return 1;
}
int mfrp_draw_ready(const struct mfrp_draw_state *st, char *err, size_t err_size) {
    /* Never 0: what the plug-in draws meanwhile is an approximation, and stays on a screen that nothing changes.
     * CoreAnimation makes its special pipelines on a thread of its own, so little is left to wait for here. */
    const struct mvk_variant_key key = variant_key(st, 3, false);
    return mvk_variant_get(st->pipeline, &key, err, err_size) ? 1 : -1;
}
