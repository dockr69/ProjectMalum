// A libdrm_malum backend for host runs of the real Turnip: connections are clients of the real service, queue and
// ring (malum-kext) on the fake CP of gpu_a690_fakes.hpp, which retires IBs without executing them. Buffers are
// host memory, and surface 7 is one that every connection may import. Linked into a test libdrm.dylib in place of the
// IOKit backend; libdrm_malum serialises all calls.
#include "gpu_a690_fakes.hpp"
#include "gpu_a690_uc.hpp"
#include "libdrm_malum.h"
#include "malum_msm.h"

#include <IOSurface/IOSurface.h>
#include <cstdio>
#include <cerrno>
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
std::vector<Conn *> g_conns;
uint64_t g_surface_iova; /* of the newest import */

uint32_t sleep_cb(void *, uint32_t us) {
    delay_us(nullptr, us);
    return us;
}
uint32_t call(void *ctx, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t *nout,
              const void *sin, size_t sin_size) {
    Conn &c = *static_cast<Conn *>(ctx);
    /* MALUM_FAKE_IOSURFACE=1: real surfaces (a window's swapchain), each its own memory */
    if (sel == malum::a690uc::kGemImport && std::getenv("MALUM_FAKE_IOSURFACE")) {
        if (IOSurfaceRef s = IOSurfaceLookup(IOSurfaceID(in[0]))) {
            g_surface_id = uint32_t(in[0]);
            g_surface_bytes = int64_t(IOSurfaceGetAllocSize(s));
            g_surface_memory = kSurfaceBase + in[0] * 0x4000000ull;
            CFRelease(s);
        }
    }
    malum::a690uc::Call k{sel, in, nin, out, nout ? *nout : 0, sin, sin_size, nullptr, sleep_cb};
    const int rc = malum::a690uc::dispatch(*g_fx->svc, c.client, k);
    if (nout) *nout = k.nout;
    if (sel == malum::a690uc::kGemImport && rc == kOk) g_surface_iova = out[1];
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
void need_fixture() {
    if (!g_fx) {
        g_fx = new Fixture;
        g_surface_owner = kAnyClient;
        if (std::getenv("MALUM_FAKE_REPORT")) std::atexit(report);
    }
}
uint32_t g_opens;
int g_refuse;
malum_msm *open_conn(void *) {
    need_fixture();
    if (g_refuse) {
        errno = g_refuse;
        return nullptr;
    }
    auto *c = new Conn;
    ++g_opens;
    if (const int rc = g_fx->svc->open(c->client); rc != kOk) {
        delete c;
        errno = rc == kNoSpc ? ENOSPC : EIO;
        return nullptr;
    }
    malum_msm *d = malum_msm_create(&kOps, c);
    if (!d) delete c;
    else g_conns.push_back(c);
    return d;
}
void close_conn(void *, malum_msm *d) {
    auto *c = static_cast<Conn *>(malum_msm_ctx(d));
    malum_msm_destroy(d);
    g_fx->svc->close(c->client);
    std::erase(g_conns, c);
    delete c;
}

} // namespace

extern "C" malum_drm_backend malum_drm_default_backend(void) {
    return malum_drm_backend{nullptr, present, open_conn, close_conn, now_ns};
}

/* what the smoke test checks against */
extern "C" uint32_t malum_fake_ibs(void) { return g_ibs; }
extern "C" void malum_fake_surface(uint64_t bytes) {
    need_fixture();
    g_surface_bytes = int64_t(bytes);
}
extern "C" uint32_t malum_fake_opens(void) { return g_opens; }
extern "C" void malum_fake_refuse(int err) { g_refuse = err; } /* connections fail with this errno */
extern "C" void malum_fake_stall(void) { g_hung = true; }        /* the CP stops */
extern "C" void malum_fake_hang(void) { g_fx->svc->hang(); }     /* and the hang is declared */
/* the CP goes on again, long enough after for the queue to take work again */
extern "C" void malum_fake_heal(void) {
    g_hung = false;
    g_now += 2 * kReviveWindowUs;
    run_cp();
    g_fx->svc->watchdog(g_now);
}
extern "C" uint32_t malum_fake_open_now(void) { return uint32_t(g_conns.size()); }
extern "C" void malum_fake_surface_id(uint32_t id) { g_surface_id = id; } /* in place of 7 */
extern "C" int malum_fake_surface_refs(void) { return g_surface_refs; }
extern "C" uint64_t malum_fake_surface_iova(void) { return g_surface_iova; }
/* how often the mapped buffers (command streams among them) hold `iova` as two dwords followed by `next` */
extern "C" uint32_t malum_fake_count_words(uint64_t iova, uint32_t next) {
    const uint32_t want[3] = {uint32_t(iova), uint32_t(iova >> 32), next};
    uint32_t n = 0;
    for (const Conn *c : g_conns)
        for (const auto &[handle, m] : c->mem)
            for (size_t i = 0; i + sizeof want <= m.size(); i += 4) n += std::memcmp(&m[i], want, sizeof want) == 0;
    return n;
}
