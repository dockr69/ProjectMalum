// A libdrm_malum backend for host runs of the real Turnip: connections are clients of the real service, queue and
// ring (malum-kext) on the fake CP of gpu_a690_fakes.hpp, which retires IBs without executing them. Buffers are
// host memory. Linked into a test libdrm.dylib in place of the IOKit backend; libdrm_malum serialises all calls.
#include "gpu_a690_fakes.hpp"
#include "gpu_a690_uc.hpp"
#include "libdrm_malum.h"
#include "malum_msm.h"

#include <cstdio>
#include <cstdlib>
#include <map>
#include <time.h>

using namespace fake;

namespace {

struct Conn {
    uint32_t client = 0;
    std::map<uint32_t, std::vector<uint8_t>> mem;
};

Fixture *g_fx;

uint32_t sleep_cb(void *, uint32_t us) {
    delay_us(nullptr, us);
    return us;
}
uint32_t call(void *ctx, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t *nout,
              const void *sin, size_t sin_size) {
    Conn &c = *static_cast<Conn *>(ctx);
    malum::a690uc::Call k{sel, in, nin, out, nout ? *nout : 0, sin, sin_size, nullptr, sleep_cb};
    const int rc = malum::a690uc::dispatch(*g_fx->svc, c.client, k);
    if (nout) *nout = k.nout;
    return malum::a690uc::to_ioreturn(rc);
}
void *map(void *ctx, uint32_t handle, uint64_t *size) {
    Conn &c = *static_cast<Conn *>(ctx);
    malum::a690vm::BoInfo bi{};
    if (g_fx->svc->gem_info(c.client, handle, bi) != kOk) return nullptr;
    auto &m = c.mem[handle];
    m.assign(bi.size, 0);
    *size = bi.size;
    return m.data();
}
void unmap(void *ctx, uint32_t handle, void *) { static_cast<Conn *>(ctx)->mem.erase(handle); }
uint64_t now_ns(void *) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
void sleep_us(void *, uint32_t us) { delay_us(nullptr, us); }
const malum_conn_ops kOps{call, map, unmap, now_ns, sleep_us};

int present(void *) { return 1; }
/* MALUM_FAKE_REPORT=1: how much reached the fake CP, at exit (the smoke test checks it) */
void report() { std::fprintf(stderr, "malum fake CP: %u IBs, fence %u\n", g_ibs, g_memptrs[0]); }
malum_msm *open_conn(void *) {
    if (!g_fx) {
        g_fx = new Fixture;
        if (std::getenv("MALUM_FAKE_REPORT")) std::atexit(report);
    }
    auto *c = new Conn;
    if (g_fx->svc->open(c->client) != kOk) {
        delete c;
        return nullptr;
    }
    malum_msm *d = malum_msm_create(&kOps, c);
    if (!d) delete c;
    return d;
}
void close_conn(void *, malum_msm *d) {
    auto *c = static_cast<Conn *>(malum_msm_ctx(d));
    malum_msm_destroy(d);
    g_fx->svc->close(c->client);
    delete c;
}

} // namespace

extern "C" malum_drm_backend malum_drm_default_backend(void) {
    return malum_drm_backend{nullptr, present, open_conn, close_conn, now_ns};
}

/* what the smoke test checks against */
extern "C" uint32_t malum_fake_ibs(void) { return g_ibs; }
