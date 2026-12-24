/* mfws.h: the desktop compositor that draws by hand on the V3D. There is none here, and mfws_enabled says so: the
 * plug-in then draws a layer from its own Metal shader (mfcs.h) or on the CPU, and has nothing to flush. */
#include <stddef.h>
#include "mfws.h"

int mfws_enabled(void) {
    return 0;
}
int mfws_draw(uint32_t conn, const struct mfws_draw *d) {
    (void)conn, (void)d;
    return 0;
}
void mfws_onepass_pair(const struct mfws_surface *src, const struct mfws_surface *bgra) {
    (void)src, (void)bgra;
}
void mfws_onepass_forget(uint32_t bgra_handle) {
    (void)bgra_handle;
}
int mfws_onepass(const struct mfws_surface *src, uint32_t bgra_handle, int (*rects)[4], int n) {
    (void)src, (void)bgra_handle, (void)rects, (void)n;
    return 0;
}
int mfws_clear(uint32_t conn, const struct mfws_surface *dst, const float rgba[4]) {
    (void)conn, (void)dst, (void)rgba;
    return 0;
}
int mfws_submit_async(void) {
    return 0;
}
uint64_t mfws_submit_nowait(void);
uint64_t mfws_submit_nowait(void) {
    return 0;
}
int mfws_wait_job(uint64_t seq);
int mfws_wait_job(uint64_t seq) {
    (void)seq;
    return 1;
}
void mfws_flush(void) {}
void mfws_flush_for(const struct mfws_use *uses, unsigned n) {
    (void)uses, (void)n;
}
void mfws_flush_air(const struct mfws_use *dst, const struct mfws_use *reads, unsigned n, int how) {
    (void)dst, (void)reads, (void)n, (void)how;
}
uint64_t mfws_fold(const struct mf_gpu_pass *src, const struct mfws_use *reads, unsigned n) {
    (void)src, (void)reads, (void)n;
    return 0;
}
int mfws_fold_finish(uint64_t id) {
    (void)id;
    return 0;
}
void mfws_submit_pending(void) {}
void mfws_submit_for(const struct mfws_use *uses, unsigned n) {
    (void)uses, (void)n;
}
void mfws_flush_before_pass(void) {}
void mfws_wait_queued(const struct mf_gpu_submit *next) {
    (void)next;
}
void mfws_set_pre_flush(void (*fn)(void)) {
    (void)fn;
}
void mfws_count_conversion(uint64_t px, uint64_t full_px) {
    (void)px, (void)full_px;
}
const char *mfws_stats(void) {
    return "off";
}
void mfws_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void mfws_log(const char *fmt, ...) {
    (void)fmt;
}
