/* The rest of mfcs.h: what orders, queues, measures or shortens the V3D's work.
 *
 * Here every pass and every dispatch has run when its function returns, so there is nothing to wait for, no pass is
 * ever queued, and nothing is kept between passes that a write to memory could make stale. When passes get queued,
 * this file is where that has to become true again. */
#include "mvk.h"

void mfrp_enqueue(struct mfrp_pass *pass, struct mfrp_ticket *ticket) {
    (void)pass, (void)ticket;
}
int mfrp_finish(struct mfrp_ticket *ticket) {
    const int ok = !ticket->failed;
    ticket->failed = 0;
    return ok;
}
void mfrp_wait_resource(uint32_t handle) {
    (void)handle;
}
int mfrp_resource_busy(uint32_t handle) {
    (void)handle;
    return 0;
}
void mfrp_wait_queued_access(uint32_t handle, uint32_t sid, int presync) {
    (void)handle, (void)sid, (void)presync;
}
void mfrp_wait_draw(uint32_t handle) {
    (void)handle;
}
void mfrp_draw_barrier(void) {}
void mfrp_desktop_barrier(void) {}
void mfrp_set_async(int on) {
    (void)on;
}
void mfrp_set_depth(unsigned n) {
    (void)n;
}
void mfrp_set_fold(const struct mfrp_fold_ops *ops) {
    (void)ops;
}
void mfrp_set_bin_window(int on) {
    (void)on;
}
void mfrp_set_foreign_wait(void (*fn)(const struct mf_gpu_submit *next)) {
    (void)fn;
}
void mfcs_invalidate_bo(uint32_t handle) {
    (void)handle;
}
int mfrp_reclaim(void) {
    return 0;
}
void mfrp_reclaim_stats(uint64_t *reclaims, uint64_t *bytes) {
    *reclaims = *bytes = 0;
}

/* Pipelines are compiled in the draw that needs them first, or in mfrp_draw_ready. */
void mfrp_set_compile_threads(unsigned n) {
    (void)n;
}
unsigned mfrp_cancel_background(void) {
    return 0;
}
void mfrp_debug_counts(uint64_t *translations, uint64_t *compiles, uint32_t *queued, uint32_t *threads) {
    *translations = *compiles = 0;
    *queued = *threads = 0;
}
uint32_t mfrp_debug_pipeline_state(struct mfrp_pipeline *p, int *translated) {
    uint32_t n = 0;
    for (const struct mvk_variant *v = p->variants; v; v = v->next)
        n++;
    *translated = 1;
    return n;
}
uint32_t mfrp_debug_last_vb_stride(void) {
    return 0;
}
int mfcs_set_shader_cache_dir(const char *dir) {
    (void)dir; /* Turnip has a cache of its own */
    return 0;
}

/* What shortens a pass on the V3D: without it everything is drawn and copied. */
void mfrp_ws_bound_draws(struct mfrp_pass *pass, mfrp_ws_lookup lookup, void *ctx) {
    (void)pass, (void)lookup, (void)ctx;
}
void mfrp_pass_set_prepare_split(struct mfrp_pass *pass, void (*prepare)(void *), void *ctx) {
    (void)pass, (void)prepare, (void)ctx; /* a pass is one submission, whose caller has prepared it */
}
uint32_t mfrp_self_read_mask(const struct mfrp_pass *pass, const struct mfrp_draw_state *st) {
    (void)pass, (void)st;
    return 0;
}
int mfrp_can_join(struct mfrp_pipeline *p) {
    (void)p;
    return 0;
}
int mfrp_buffer_reads(const struct mfrp_draw_state *st, unsigned stage, unsigned slot,
                      struct mfrp_buffer_reads *r) {
    (void)st, (void)stage, (void)slot, (void)r;
    return 0; /* not known: anything may be read */
}
int mfrp_pipeline_config(const struct mfrp_pipeline *p, uint32_t *size) {
    (void)p, (void)size;
    return -1; /* QuartzCore's generic shader is compiled as it is */
}

/* measurements */
void mfcs_perf_take(struct mfcs_perf_frame *out) {
    memset(out, 0, sizeof *out);
}
void mfcs_perf_scanout(uint64_t acquire_ns, int slot, int fresh, int full, int fused, int same_source,
                       int other_slot, int lost, int remapped) {
    (void)acquire_ns, (void)slot, (void)fresh, (void)full, (void)fused, (void)same_source, (void)other_slot;
    (void)lost, (void)remapped;
}
void mfcs_perf_add_sync(uint64_t ns, uint64_t synced, uint64_t skipped_bytes, uint32_t calls,
                        uint32_t skipped) {
    (void)ns, (void)synced, (void)skipped_bytes, (void)calls, (void)skipped;
}
void mfcs_log_failure(const char *what) {
    const char *path = getenv("MFCS_LOG");
    FILE *f = path ? fopen(path, "a") : NULL;
    if (!f) return;
    fprintf(f, "%s\n", what);
    fclose(f);
}
