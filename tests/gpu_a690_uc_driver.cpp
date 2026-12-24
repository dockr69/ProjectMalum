// Host checks for malum-kext/gpu_a690_uc.{hpp,cpp}: the user client's method table decoding into the service,
// with malformed calls (counts, sizes, 64-bit values, structure lengths) rejected before the service sees them.
#include "gpu_a690_uc.hpp"
#include "gpu_a690_fakes.hpp"
#include <cstdio>

using namespace fake;
using namespace malum::a690uc;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

/* the user client's lock, released while a wait sleeps */
bool g_locked;
uint32_t g_sleeps;
/* sleeps 4x what was asked, like a glue rounding up to its sleep granularity: the timeout counts what it reports */
uint32_t sleep_unlocked(void *, uint32_t us) {
    if (!g_locked) std::abort(); /* sleeping without the lock held: the glue would unlock twice */
    g_locked = false;
    ++g_sleeps;
    delay_us(nullptr, 4 * us);
    g_locked = true;
    return 4 * us;
}

int call(Service &svc, uint32_t client, uint32_t sel, std::vector<uint64_t> in, uint64_t *out, uint32_t nout,
         const void *sin = nullptr, size_t sin_size = 0, uint32_t *written = nullptr) {
    /* XNU always passes its inline structure buffer, also with nothing in it (board, 2026-12-23) */
    static const uint64_t kInline[512] = {};
    if (!sin && !sin_size) sin = kInline;
    Call c{sel, in.empty() ? nullptr : in.data(), uint32_t(in.size()), out, nout, sin, sin_size, nullptr,
           sleep_unlocked};
    g_locked = true;
    const int rc = dispatch(svc, client, c);
    if (written) *written = c.nout;
    return rc;
}

std::vector<uint8_t> submit_blob(std::vector<aq::IbRef> ibs, std::vector<uint32_t> bos) {
    SubmitHeader h{uint32_t(ibs.size()), uint32_t(bos.size())};
    std::vector<uint8_t> b(sizeof h + ibs.size() * sizeof(aq::IbRef) + bos.size() * 4);
    std::memcpy(b.data(), &h, sizeof h);
    if (!ibs.empty()) std::memcpy(b.data() + sizeof h, ibs.data(), ibs.size() * sizeof(aq::IbRef));
    if (!bos.empty()) std::memcpy(b.data() + sizeof h + ibs.size() * sizeof(aq::IbRef), bos.data(), bos.size() * 4);
    return b;
}

bool round_trip() {
    Fixture f;
    uint32_t c = 0;
    CHECK(f.svc->open(c) == kOk);
    uint64_t out[4] = {};
    uint32_t n = 0;
    CHECK(call(*f.svc, c, kGetParam, {kParamGpuId}, out, 1, nullptr, 0, &n) == kOk && out[0] == 690 && n == 1);
    CHECK(call(*f.svc, c, kGemNew, {kPage, kMsmBoGpuReadOnly}, out, 2) == kOk);
    const uint32_t ib = uint32_t(out[0]);
    const uint64_t ib_iova = out[1];
    CHECK(call(*f.svc, c, kGemNew, {kPage, 0}, out, 2) == kOk);
    const uint32_t rt = uint32_t(out[0]);
    CHECK(call(*f.svc, c, kGemInfo, {ib}, out, 3, nullptr, 0, &n) == kOk && out[0] == ib_iova && out[1] == kPage &&
          out[2] == (vm::kBoGpuReadOnly | vm::kBoCpuWc) && n == 3);
    const auto blob = submit_blob({aq::IbRef{ib, 4, 0}}, {rt});
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, blob.data(), blob.size(), &n) == kOk && out[0] == 1 && n == 1);
    CHECK(call(*f.svc, c, kWait, {1, 1000}, out, 0) == kOk && g_ibs == 1);
    CHECK(call(*f.svc, c, kGemClose, {rt}, out, 0) == kOk);
    CHECK(call(*f.svc, c, kGemInfo, {rt}, out, 3, nullptr, 0, &n) == kNoEnt && n == 0);
    f.svc->shutdown();
    std::printf("PASS round_trip\n");
    return true;
}

bool waits_sleep_unlocked() {
    Fixture f;
    uint32_t c = 0;
    CHECK(f.svc->open(c) == kOk);
    uint64_t out[2] = {};
    CHECK(call(*f.svc, c, kGemNew, {kPage, 0}, out, 2) == kOk);
    const auto blob = submit_blob({aq::IbRef{uint32_t(out[0]), 4, 0}}, {});
    g_lazy = true; /* the CP runs only while the caller sleeps */
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, blob.data(), blob.size()) == kOk);
    const uint32_t fence = uint32_t(out[0]);
    g_sleeps = 0;
    CHECK(call(*f.svc, c, kWait, {fence, 1000}, out, 0) == kOk && g_sleeps >= 1);
    g_hung = true;
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, blob.data(), blob.size()) == kOk);
    g_sleeps = 0;
    const uint64_t t0 = g_now;
    CHECK(call(*f.svc, c, kWait, {uint32_t(out[0]), 500}, out, 0) == kTimeout);
    CHECK(g_now - t0 >= 500 && g_now - t0 < 800 && g_sleeps >= 2);
    CHECK(call(*f.svc, c, kWait, {fence, 0}, out, 0) == kOk); /* passed: no sleep needed */
    f.svc->shutdown();
    std::printf("PASS waits_sleep_unlocked\n");
    return true;
}

bool ioreturn_codes() {
    CHECK(to_ioreturn(a690svc::kOk) == 0);
    CHECK(to_ioreturn(a690svc::kNoEnt) == 0xe00002f0u && to_ioreturn(a690svc::kNoMem) == 0xe00002bdu);
    CHECK(to_ioreturn(a690svc::kBusy) == 0xe00002d5u && to_ioreturn(a690svc::kInval) == 0xe00002c2u);
    CHECK(to_ioreturn(a690svc::kNoSpc) == 0xe00002beu && to_ioreturn(a690svc::kAgain) == 0xe00002d8u);
    CHECK(to_ioreturn(a690svc::kTimeout) == 0xe00002d6u && to_ioreturn(a690svc::kIo) == 0xe00002cau);
    CHECK(to_ioreturn(-1234) == 0xe00002bcu); /* anything else: kIOReturnError */
    std::printf("PASS ioreturn_codes\n");
    return true;
}

bool malformed_calls() {
    Fixture f;
    uint32_t c = 0;
    CHECK(f.svc->open(c) == kOk);
    uint64_t out[4] = {};
    CHECK(call(*f.svc, c, kSelectors, {}, out, 4) == kInval);
    CHECK(call(*f.svc, c, kGetParam, {}, out, 1) == kInval);                          /* too few in */
    CHECK(call(*f.svc, c, kGetParam, {1, 2}, out, 1) == kInval);                      /* too many in */
    CHECK(call(*f.svc, c, kGetParam, {1}, out, 0) == kInval);                         /* no room out */
    CHECK(call(*f.svc, c, kGetParam, {1}, nullptr, 1) == kInval);
    CHECK(call(*f.svc, c, kGetParam, {0x100000001ull}, out, 1) == kInval);            /* 64-bit param */
    CHECK(call(*f.svc, c, kGetParam, {1}, out, 1, out, 8) == kInval);                 /* stray structure */
    CHECK(call(*f.svc, c, kGemNew, {kPage, 0x100000000ull}, out, 2) == kInval);       /* 64-bit flags */
    CHECK(call(*f.svc, c, kGemNew, {1ull << 40, 0}, out, 2) == kInval);               /* size: service says no */
    CHECK(call(*f.svc, c, kGemClose, {0x1ffffffffull}, out, 0) == kInval);
    CHECK(call(*f.svc, c, kWait, {1, kMaxWaitUs + 1}, out, 0) == kInval);
    CHECK(call(*f.svc, c, kWait, {1, 10}, out, 0) == kInval);                         /* fence not issued */
    /* submit structures */
    CHECK(call(*f.svc, c, kGemNew, {kPage, 0}, out, 2) == kOk);
    const uint32_t h = uint32_t(out[0]);
    auto blob = submit_blob({aq::IbRef{h, 4, 0}}, {});
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1) == kInval);                            /* no structure */
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, blob.data(), 4) == kInval);            /* short header */
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, blob.data(), blob.size() - 1) == kInval);
    blob.push_back(0);
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, blob.data(), blob.size()) == kInval);  /* trailing byte */
    const auto none = submit_blob({}, {});
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, none.data(), none.size()) == kInval);
    std::vector<aq::IbRef> many(aq::kMaxIbs + 1, aq::IbRef{h, 4, 0});
    const auto big = submit_blob(many, {});
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, big.data(), big.size()) == kInval);
    SubmitHeader huge{1, 0xffffffffu};
    CHECK(call(*f.svc, c, kSubmit, {}, out, 1, &huge, sizeof huge) == kInval);        /* no overflow in sizing */
    CHECK(f.q->last() == 0 && g_ibs == 0);
    f.svc->shutdown();
    std::printf("PASS malformed_calls\n");
    return true;
}

/* A surface becomes a buffer of the client that may look it up, and of no other. */
bool imports_surfaces() {
    Fixture f;
    uint32_t a = 0, b = 0, n = 0;
    CHECK(f.svc->open(a) == kOk && f.svc->open(b) == kOk);
    g_surface_owner = a;
    uint64_t out[4] = {};
    CHECK(call(*f.svc, a, kGemImport, {7}, out, 3, nullptr, 0, &n) == kOk && n == 3 && out[2] == 3 * kPage);
    const uint64_t handle = out[0], iova = out[1];
    CHECK(call(*f.svc, a, kGemInfo, {handle}, out, 3) == kOk && out[0] == iova && out[1] == 3 * kPage &&
          out[2] == vm::kBoCpuCached);
    CHECK(call(*f.svc, b, kGemImport, {7}, out, 3, nullptr, 0, &n) == kNoEnt && n == 0);
    CHECK(call(*f.svc, a, kGemImport, {8}, out, 3) == kNoEnt);
    CHECK(call(*f.svc, a, kGemImport, {0}, out, 3) == kInval);
    CHECK(call(*f.svc, a, kGemImport, {}, out, 3) == kInval);
    CHECK(call(*f.svc, a, kGemImport, {7}, out, 2) == kInval);
    CHECK(call(*f.svc, a, kGemImport, {0x100000007ull}, out, 3) == kInval);
    CHECK(call(*f.svc, 999, kGemImport, {7}, out, 3) == kNoEnt);
    CHECK(g_mem_live == 1);
    /* the same surface again: the same buffer; its id given to a new surface meanwhile: another one */
    CHECK(call(*f.svc, a, kGemImport, {7}, out, 3) == kOk && out[0] == handle && out[1] == iova && g_mem_live == 1);
    g_surface_memory += 0x100000;
    CHECK(call(*f.svc, a, kGemImport, {7}, out, 3) == kOk && out[0] != handle && out[1] != iova && g_mem_live == 2);
    CHECK(call(*f.svc, a, kGemClose, {out[0]}, out, 0) == kOk && g_mem_live == 1);
    g_surface_bytes = int64_t(vm::kMaxBoBytes) + 1;
    CHECK(call(*f.svc, a, kGemImport, {7}, out, 3) == kInval && g_mem_live == 1);
    CHECK(call(*f.svc, a, kGemClose, {handle}, out, 0) == kOk && g_mem_live == 0);
    f.svc->shutdown();
    /* a glue without surfaces */
    vm::MemEnv none = f.mem;
    none.open_surface = nullptr;
    Service s(*f.q, f.smmu, none, ObjEnv{nullptr, obj_alloc, obj_free});
    CHECK(s.open(a) == kOk && call(s, a, kGemImport, {7}, out, 3) == kInval);
    s.shutdown();
    std::printf("PASS imports_surfaces\n");
    return true;
}

} // namespace

/* Which answers the kernel logs, and how often: a refused submission or a failed wait, not a poll that is early. */
bool refusals_are_logged_in_limits() {
    CHECK(worth_logging(kSubmit, kAgain, 0) && worth_logging(kSubmit, kIo, 0) && worth_logging(kSubmit, kInval, 0));
    CHECK(worth_logging(kWait, kIo, 0) && worth_logging(kWait, kInval, 0) && worth_logging(kWait, kNoEnt, 0));
    CHECK(worth_logging(kWait, kTimeout, 1000000) && !worth_logging(kWait, kTimeout, 0) &&
          !worth_logging(kWait, kTimeout, 999999));
    CHECK(!worth_logging(kSubmit, kOk, 0) && !worth_logging(kGemNew, kNoMem, 0));
    LogLimit l;
    uint32_t dropped = 9, n = 0;
    for (int i = 0; i < 100; ++i) n += l.allow(5000000, dropped);
    CHECK(n == LogLimit::kBurst);
    CHECK(l.allow(5000000 + LogLimit::kWindowUs, dropped) && dropped == 100 - LogLimit::kBurst);
    CHECK(l.allow(5000000 + LogLimit::kWindowUs, dropped) && dropped == 0);
    Fixture f; /* what the line says about the ring */
    f.cpu_mode();
    uint32_t c = 0, h = 0, fence = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(c) == kOk && f.svc->gem_new(c, kPage, 0, h, iova) == kOk);
    g_lazy = true;
    const malum::a690queue::IbRef r{h, 4, 0};
    CHECK(f.svc->submit(c, malum::a690queue::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    const malum::a690svc::State st = f.svc->state(c);
    CHECK(st.issued == fence && st.completed == fence - 1 && !st.dead && st.outstanding == 1 && st.waiting == 0 &&
          st.space < malum::gpu_ring::kRingDwords - 1);
    g_lazy = false;
    run_cp();
    f.svc->shutdown();
    std::printf("PASS refusals_are_logged_in_limits\n");
    return true;
}

int main() {
    if (!(imports_surfaces() && round_trip() && waits_sleep_unlocked() && ioreturn_codes() && malformed_calls() &&
          refusals_are_logged_in_limits()))
        return 1;
    std::printf("PASS gpu_a690_uc\n");
    return 0;
}
