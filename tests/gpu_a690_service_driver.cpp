// Host checks for malum-kext/gpu_a690_service.{hpp,cpp}: clients, msm-style parameters and buffer flags,
// submissions through the real queue and ring into a fake CP, deferred close, client retirement and hangs.
#include "gpu_a690_fakes.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

using namespace malum;
using namespace malum::a690svc;
namespace sm = malum::gpu_smmu;
namespace vm = malum::a690vm;
namespace aq = malum::a690queue;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

using namespace fake;

bool params() {
    Fixture f;
    uint32_t c = 0;
    CHECK(f.svc->open(c) == kOk && c != 0 && f.svc->clients() == 1 && g_obj_live == 1);
    uint64_t v = 0;
    CHECK(f.svc->get_param(c, kParamGpuId, v) == kOk && v == 690);
    CHECK(f.svc->get_param(c, kParamChipId, v) == kOk && v == 0x06090000);
    CHECK(f.svc->get_param(c, kParamGmemSize, v) == kOk && v == 4u << 20);
    CHECK(f.svc->get_param(c, kParamGmemBase, v) == kOk && v == 0);
    CHECK(f.svc->get_param(c, kParamFaults, v) == kOk && v == 0);
    CHECK(f.svc->get_param(c, kParamPriorities, v) == kOk && v == 1);
    CHECK(f.svc->get_param(c, kParamVaStart, v) == kOk && v == vm::kVaBase);
    CHECK(f.svc->get_param(c, kParamVaSize, v) == kOk && v == vm::kVaSize);
    CHECK(f.svc->get_param(c, 0x05 /* TIMESTAMP */, v) == kInval);
    CHECK(f.svc->get_param(c + 1, kParamGpuId, v) == kNoEnt && f.svc->get_param(0, kParamGpuId, v) == kNoEnt);
    f.svc->shutdown();
    CHECK(g_obj_live == 0 && tables_live() == 0);
    std::printf("PASS params\n");
    return true;
}

bool buffer_flags() {
    Fixture f;
    uint32_t c = 0, h = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(c) == kOk);
    vm::BoInfo bi{};
    CHECK(f.svc->gem_new(c, 100, 0, h, iova) == kOk && f.svc->gem_info(c, h, bi) == kOk);
    CHECK(bi.flags == vm::kBoCpuWc && bi.size == kPage && bi.iova == iova);
    CHECK(f.svc->gem_new(c, kPage, kMsmBoGpuReadOnly | kMsmBoCached, h, iova) == kOk);
    CHECK(f.svc->gem_info(c, h, bi) == kOk && bi.flags == (vm::kBoGpuReadOnly | vm::kBoCpuCached));
    CHECK(f.svc->gem_new(c, kPage, kMsmBoUncached, h, iova) == kOk && f.svc->gem_info(c, h, bi) == kOk &&
          bi.flags == vm::kBoCpuWc);
    CHECK(f.svc->gem_new(c, kPage, kMsmBoCached | kMsmBoWc, h, iova) == kInval);
    CHECK(f.svc->gem_new(c, kPage, 0x00080000 /* CACHED_COHERENT */, h, iova) == kInval);
    CHECK(f.svc->gem_new(c, kPage, 0x1 /* SCANOUT */, h, iova) == kInval);
    CHECK(f.svc->gem_new(c, 0, 0, h, iova) == kInval);
    CHECK(f.svc->gem_new(c + 0x10000, kPage, 0, h, iova) == kNoEnt);
    f.svc->shutdown();
    CHECK(g_obj_live == 0 && g_mem_live == 0);
    std::printf("PASS buffer_flags\n");
    return true;
}

bool submit_wait_and_isolation() {
    Fixture f;
    uint32_t a = 0, b = 0, ha = 0, hb = 0;
    uint64_t ia = 0, ib = 0;
    CHECK(f.svc->open(a) == kOk && f.svc->open(b) == kOk && a != b);
    CHECK(f.svc->gem_new(a, kPage, kMsmBoGpuReadOnly, ha, ia) == kOk);
    CHECK(f.svc->gem_new(b, 2 * kPage, kMsmBoGpuReadOnly, hb, ib) == kOk);
    const aq::IbRef ra{ha, 4, 0};
    uint32_t fence = 0;
    CHECK(f.svc->submit(a, aq::SubmitReq{&ra, 1, nullptr, 0}, fence) == kOk && fence == 1);
    CHECK(f.svc->wait(a, fence, 1000) == kOk && g_ibs == 1);
    /* b's buffer is larger: a's handle number in b's space names b's own buffer, never a's */
    const aq::IbRef rb{ha, 4, kPage};
    CHECK(f.svc->submit(b, aq::SubmitReq{&rb, 1, nullptr, 0}, fence) == kOk);
    CHECK(f.svc->wait(b, fence, 1000) == kOk);
    CHECK(f.svc->submit(a, aq::SubmitReq{&rb, 1, nullptr, 0}, fence) == kInval); /* a's is one page */
    CHECK(f.svc->wait(a, fence + 5, 1000) == kInval);
    f.svc->shutdown();
    std::printf("PASS submit_wait_and_isolation\n");
    return true;
}

bool close_is_deferred() {
    Fixture f;
    uint32_t c = 0, h = 0, rt = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(c) == kOk);
    CHECK(f.svc->gem_new(c, kPage, kMsmBoGpuReadOnly, h, iova) == kOk && f.svc->gem_new(c, kPage, 0, rt, iova) == kOk);
    g_lazy = true;
    const aq::IbRef r{h, 4, 0};
    uint32_t fence = 0;
    CHECK(f.svc->submit(c, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    CHECK(f.svc->gem_close(c, rt) == kOk && g_mem_live == 2); /* not in the list, still deferred */
    vm::BoInfo bi{};
    CHECK(f.svc->gem_info(c, rt, bi) == kNoEnt && f.svc->gem_close(c, rt) == kNoEnt);
    CHECK(f.svc->wait(c, fence, 1000) == kOk && g_mem_live == 1); /* the wait reaps */
    f.svc->shutdown();
    CHECK(g_mem_live == 0);
    std::printf("PASS close_is_deferred\n");
    return true;
}

bool client_close_retires() {
    Fixture f;
    uint32_t a = 0, b = 0, h = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(a) == kOk && f.svc->open(b) == kOk);
    CHECK(f.svc->close(b) == kOk && f.svc->zombies() == 0 && g_obj_live == 1); /* never current: at once */
    CHECK(f.svc->gem_new(a, kPage, 0, h, iova) == kOk);
    g_lazy = true;
    const aq::IbRef r{h, 4, 0};
    uint32_t fence = 0;
    CHECK(f.svc->submit(a, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    const int tables = tables_live();
    CHECK(f.svc->close(a) == kOk && f.svc->clients() == 0 && f.svc->zombies() == 1);
    CHECK(tables_live() == tables && g_mem_live == 1); /* the GPU may still walk a's table */
    uint64_t v = 0;
    CHECK(f.svc->get_param(a, kParamGpuId, v) == kNoEnt && f.svc->close(a) == kNoEnt);
    uint32_t c = 0;
    CHECK(f.svc->open(c) == kOk);
    CHECK(f.svc->wait(c, fence + 1, 1000) == kOk); /* the switch to the empty table */
    CHECK(g_table == kEmpty && f.svc->zombies() == 0 && g_mem_live == 0 && g_obj_live == 1);
    f.svc->shutdown();
    CHECK(g_obj_live == 0 && tables_live() == 0);
    std::printf("PASS client_close_retires\n");
    return true;
}

bool hang_stops_and_counts() {
    Fixture f;
    uint32_t c = 0, h = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(c) == kOk && f.svc->gem_new(c, kPage, 0, h, iova) == kOk);
    g_hung = true;
    const aq::IbRef r{h, 4, 0};
    uint32_t fence = 0;
    CHECK(f.svc->submit(c, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    CHECK(f.svc->wait(c, fence, 200) == kTimeout);
    f.svc->hang();
    uint64_t v = 0;
    CHECK(f.svc->get_param(c, kParamFaults, v) == kOk && v == 1);
    CHECK(f.svc->submit(c, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kIo);
    CHECK(f.svc->close(c) == kIo && f.svc->zombies() == 1); /* no switch possible: waits for the reset */
    f.svc->reap();
    CHECK(f.svc->zombies() == 1 && g_obj_live == 1);
    f.svc->shutdown(); /* the GPU is stopped */
    CHECK(f.svc->zombies() == 0 && g_obj_live == 0 && g_mem_live == 0 && tables_live() == 0);
    std::printf("PASS hang_stops_and_counts\n");
    return true;
}

bool watchdog_declares_hang() {
    Fixture f;
    uint32_t c = 0, h = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(c) == kOk && f.svc->gem_new(c, kPage, 0, h, iova) == kOk);
    f.svc->watchdog(0);
    f.svc->watchdog(uint64_t(kHangUs) * 10); /* idle: no outstanding work is never a hang */
    CHECK(!f.q->dead());
    const aq::IbRef r{h, 4, 0};
    uint32_t fence = 0;
    g_lazy = true; /* the CP runs only when told */
    CHECK(f.svc->submit(c, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    const uint64_t t0 = 1000000;
    f.svc->watchdog(t0);
    f.svc->watchdog(t0 + kHangUs - 1);
    CHECK(!f.q->dead() && f.svc->poll(c, fence) == kAgain);
    run_cp(); /* progress restarts the window */
    CHECK(f.svc->poll(c, fence) == kOk);
    g_hung = true;
    CHECK(f.svc->submit(c, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    uint32_t e = 0, he = 0, fe = 0; /* queued behind the hung job: innocent */
    CHECK(f.svc->open(e) == kOk && f.svc->gem_new(e, kPage, 0, he, iova) == kOk);
    const aq::IbRef re{he, 4, 0};
    CHECK(f.svc->submit(e, aq::SubmitReq{&re, 1, nullptr, 0}, fe) == kOk && fe == fence + 1);
    f.svc->watchdog(t0 + kHangUs);
    run_cp();
    f.svc->watchdog(t0 + 2 * kHangUs - 1);
    CHECK(!f.q->dead());
    f.svc->watchdog(t0 + 2 * kHangUs);
    uint64_t v = 0;
    CHECK(f.q->dead() && f.svc->get_param(c, kParamFaults, v) == kOk && v == 1);
    CHECK(f.svc->culprit() == c && f.svc->banned(c) && !f.svc->banned(e)); /* only the head of the queue */
    CHECK(f.svc->poll(c, fence) == kIo); /* a waiter learns at once */
    f.svc->watchdog(t0 + 10 * kHangUs);
    CHECK(f.svc->get_param(c, kParamFaults, v) == kOk && v == 1); /* counted once */
    /* the job finishes after all (a long job, not a dead GPU): the queue re-arms, the guilty client stays out */
    uint32_t d = 0, hd = 0;
    CHECK(f.svc->open(d) == kOk && f.svc->gem_new(d, kPage, 0, hd, iova) == kOk);
    g_hung = false;
    run_cp();
    f.svc->watchdog(t0 + 11 * kHangUs);
    CHECK(!f.q->dead());
    CHECK(f.svc->submit(c, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kIo);
    const aq::IbRef rd{hd, 4, 0};
    CHECK(f.svc->submit(d, aq::SubmitReq{&rd, 1, nullptr, 0}, fence) == kOk);
    run_cp();
    CHECK(f.svc->poll(d, fence) == kOk);
    CHECK(f.svc->banned(c) && !f.svc->banned(d) && !f.svc->banned(0xdead));
    CHECK(f.svc->submit(e, aq::SubmitReq{&re, 1, nullptr, 0}, fe) == kOk); /* e was never shut out */
    run_cp();
    /* re-arming is bounded in time: at most kMaxRevives hangs per kReviveWindowUs re-arm (hangs at 2, 11, 12, 12) */
    static_assert(kReviveWindowUs == 12ull * kHangUs, "the times below assume a 60 s window");
    for (uint32_t i = 1; i < kMaxRevives; ++i) {
        f.svc->hang();
        f.svc->watchdog(t0 + 12 * kHangUs);
        CHECK(!f.q->dead());
    }
    f.svc->hang();
    f.svc->watchdog(t0 + 13 * kHangUs);
    CHECK(f.q->dead());
    f.svc->watchdog(t0 + 14 * kHangUs);     /* the hang at 2 is still in the window */
    CHECK(f.q->dead());
    f.svc->watchdog(t0 + 14 * kHangUs + 1); /* now it has left it: the GPU is not locked for good */
    CHECK(!f.q->dead());
    f.svc->shutdown();
    std::printf("PASS watchdog_declares_hang\n");
    return true;
}

/* The GPU reset after a declared hang: what was outstanding is lost for good (kIo, also after the reset), the
 * queue takes work again from the next fence on, the culprit stays out, zombies go. */
bool reset_after_hang() {
    Fixture f;
    uint32_t c = 0, h = 0, e = 0, he = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(c) == kOk && f.svc->gem_new(c, kPage, 0, h, iova) == kOk);
    CHECK(f.svc->open(e) == kOk && f.svc->gem_new(e, kPage, 0, he, iova) == kOk);
    const aq::IbRef r{h, 4, 0}, re{he, 4, 0};
    uint32_t done = 0, f1 = 0, f2 = 0, f3 = 0;
    CHECK(f.svc->submit(e, aq::SubmitReq{&re, 1, nullptr, 0}, done) == kOk && f.svc->poll(e, done) == kOk);
    CHECK(!f.svc->may_reset()); /* nothing hung */
    g_hung = true;
    CHECK(f.svc->submit(c, aq::SubmitReq{&r, 1, nullptr, 0}, f1) == kOk);
    CHECK(f.svc->submit(e, aq::SubmitReq{&re, 1, nullptr, 0}, f2) == kOk);
    f.svc->hang();
    CHECK(f.svc->may_reset() && f.svc->culprit() == c);
    CHECK(f.svc->close(c) == kOk && f.svc->zombies() == 1); /* its last job is lost: it waits for the reset */
    /* the hardware reset: CP stopped and restarted on an empty ring, the fence word left at reset_begin()'s */
    auto reset = [&] {
        const uint32_t keep = f.svc->reset_begin();
        g_hung = false;
        std::memset(g_ring, 0, sizeof g_ring);
        f.ring.reset();
        g_memptrs[gpu_ring::kMemptrsRptr / 4] = g_wptr = 0;
        g_memptrs[0] = keep;
        g_table = kEmpty;
        f.svc->reset_done();
        return keep;
    };
    CHECK(reset() == f2);
    CHECK(!f.q->dead() && !f.svc->may_reset());
    CHECK(f.svc->poll(e, f1) == kIo && f.svc->poll(e, f2) == kIo && f.svc->wait(e, f2, 100) == kIo);
    CHECK(f.svc->poll(e, done) == kOk); /* finished before the hang: still good */
    CHECK(f.svc->zombies() == 0);
    CHECK(f.svc->submit(e, aq::SubmitReq{&re, 1, nullptr, 0}, f3) == kOk && f3 == f2 + 1);
    CHECK(g_table != kEmpty); /* the reset left the empty table current: e's is switched in again */
    CHECK(f.svc->poll(e, f3) == kOk && f.svc->wait(e, f3, 100) == kOk);
    uint64_t v = 0;
    CHECK(f.svc->get_param(e, kParamFaults, v) == kOk && v == 1); /* Turnip: device lost */
    /* at most kMaxRevives hangs per window get a reset (the first one above included), as re-arming */
    for (uint32_t i = 1; i < kMaxRevives; ++i) {
        uint32_t x = 0, hx = 0, fl = 0; /* each reset loses one job, of a client of its own (the culprit) */
        CHECK(f.svc->open(x) == kOk && f.svc->gem_new(x, kPage, 0, hx, iova) == kOk);
        const aq::IbRef rx{hx, 4, 0};
        g_hung = true;
        CHECK(f.svc->submit(x, aq::SubmitReq{&rx, 1, nullptr, 0}, fl) == kOk);
        f.svc->hang();
        CHECK(f.svc->may_reset() && f.svc->culprit() == x && reset() == fl);
        CHECK(f.svc->poll(e, fl) == kIo);
    }
    CHECK(f.svc->poll(e, f1) == kIo && f.svc->poll(e, f2) == kIo); /* lost in the first reset: still lost */
    g_hung = true; /* this time with a job outstanding, so the queue cannot re-arm by itself */
    CHECK(f.svc->submit(e, aq::SubmitReq{&re, 1, nullptr, 0}, f3) == kOk);
    f.svc->hang();
    CHECK(!f.svc->may_reset() && f.q->dead());
    f.svc->watchdog(g_now + kReviveWindowUs + 1); /* the window passed: another reset may run */
    CHECK(f.svc->may_reset());
    f.svc->shutdown();
    std::printf("PASS reset_after_hang\n");
    return true;
}

bool retire_retried_until_idle() {
    Fixture f;
    f.cpu_mode();
    uint32_t a = 0, b = 0, h = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(a) == kOk && f.svc->open(b) == kOk && f.svc->gem_new(a, kPage, 0, h, iova) == kOk);
    const aq::IbRef r{h, 4, 0};
    uint32_t fence = 0;
    CHECK(f.svc->submit(a, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    g_hung = true;
    CHECK(f.svc->submit(a, aq::SubmitReq{&r, 1, nullptr, 0}, fence) == kOk);
    CHECK(f.svc->close(a) == kAgain && f.svc->zombies() == 1); /* never idle: no switch yet */
    f.svc->reap();
    CHECK(f.svc->zombies() == 1 && g_table != kEmpty);
    g_hung = false;
    run_cp();
    uint64_t v = 0;
    CHECK(f.svc->get_param(b, kParamGpuId, v) == kOk);
    f.svc->reap(); /* retries the switch, then destroys */
    f.svc->reap();
    CHECK(f.svc->zombies() == 0 && g_table == kEmpty && g_obj_live == 1);
    f.svc->shutdown();
    std::printf("PASS retire_retried_until_idle\n");
    return true;
}

bool runs_out_cleanly() {
    Fixture f;
    uint32_t ids[kMaxClients] = {}, extra = 0;
    for (uint32_t i = 0; i < kMaxClients; ++i) CHECK(f.svc->open(ids[i]) == kOk);
    CHECK(f.svc->open(extra) == kNoSpc);
    /* handles: the slot in the low half, 1-based, the generation above; every slot works, none beyond */
    uint64_t v = 0;
    for (uint32_t i = 0; i < kMaxClients; ++i) {
        CHECK((ids[i] & 0xffffu) == i + 1 && ids[i] >> 16 != 0);
        CHECK(f.svc->get_param(ids[i], kParamGpuId, v) == kOk);
    }
    CHECK(f.svc->get_param((ids[0] & 0xffff0000u) | (kMaxClients + 1), kParamGpuId, v) == kNoEnt);
    CHECK(f.svc->close(ids[3]) == kOk && f.svc->open(extra) == kOk && extra != ids[3]);
    f.svc->shutdown();
    g_obj_left = 0;
    CHECK(f.svc->open(extra) == kNoMem && g_obj_live == 0);
    std::printf("PASS runs_out_cleanly\n");
    return true;
}

bool one_process_cannot_take_all_slots() {
    static_assert(kMaxClientsPerProcess < kMaxClients / 4, "several programs must fit beside a greedy one");
    static_assert(kMaxClients < 0xffff, "the slot travels in 16 bits");
    Fixture f;
    uint32_t mine[kMaxClientsPerProcess] = {}, other = 0, extra = 0;
    for (uint32_t i = 0; i < kMaxClientsPerProcess; ++i) CHECK(f.svc->open(mine[i], 7) == kOk);
    CHECK(f.svc->open(extra, 7) == kNoSpc);
    CHECK(f.svc->open(other, 8) == kOk); /* another process is not affected */
    CHECK(f.svc->close(mine[0]) == kOk);
    run_cp();
    CHECK(f.svc->open(extra, 7) == kOk); /* a closed slot counts no longer */
    CHECK(f.svc->open(extra) == kOk);    /* owner 0 (not a process): no limit of its own */
    f.svc->shutdown();
    std::printf("PASS one_process_cannot_take_all_slots (%zu bytes per open client)\n", sizeof(malum::a690vm::Vm));
    return true;
}

/* Several programs that each submit as much as they are let: nobody is ever refused for good, everybody gets the
 * same share and waits a bounded time, whether the ring fills (the CP switches tables) or every switch needs an
 * idle GPU (the CPU does). */
bool share(bool cpu, uint32_t n, uint32_t nib, uint32_t &fullest) {
    Fixture f;
    if (cpu) f.cpu_mode();
    std::vector<uint32_t> c(n), h(n), got(n, 0);
    std::vector<uint64_t> last(n);
    uint64_t iova = 0, gap = 0;
    for (uint32_t i = 0; i < n; ++i)
        CHECK(f.svc->open(c[i]) == kOk && f.svc->gem_new(c[i], kPage, 0, h[i], iova) == kOk);
    g_job_us = 100; /* per indirect buffer */
    g_lazy = true;
    for (uint64_t &t : last) t = g_now;
    fullest = gpu_ring::kRingDwords;
    const uint64_t round = uint64_t(n) * nib * g_job_us, end = g_now + 40 * round;
    while (g_now < end) {
        for (uint32_t i = 0; i < n; ++i) {
            std::vector<aq::IbRef> ibs(nib, aq::IbRef{h[i], 4, 0});
            uint32_t fence = 0;
            const int rc = f.svc->submit(c[i], aq::SubmitReq{ibs.data(), nib, nullptr, 0}, fence);
            CHECK(rc == kOk || rc == kAgain);
            if (rc != kOk) continue;
            ++got[i];
            if (g_now - last[i] > gap) gap = g_now - last[i];
            last[i] = g_now;
        }
        if (f.ring.space() < fullest) fullest = f.ring.space();
        delay_us(nullptr, 50);
    }
    uint32_t lo = got[0], hi = got[0];
    for (uint32_t i = 0; i < n; ++i) {
        lo = got[i] < lo ? got[i] : lo;
        hi = got[i] > hi ? got[i] : hi;
        if (g_now - last[i] > gap) gap = g_now - last[i];
    }
    CHECK(lo >= 10 && hi - lo <= kMaxInFlight + 1);
    CHECK(gap <= kMaxInFlight * round);
    g_job_us = 0;
    g_lazy = false;
    run_cp();
    f.svc->shutdown();
    return true;
}

bool clients_share_the_queue() {
    uint32_t fullest = 0;
    CHECK(share(false, 40, 16, fullest) && fullest < 100); /* the ring was full */
    CHECK(share(false, 2, 1, fullest));
    CHECK(share(true, 4, 4, fullest));
    std::printf("PASS clients_share_the_queue\n");
    return true;
}

/* A client that was refused and then does not come back holds nobody back for long, and one that asks for more
 * than its share is not in anybody's way. */
bool a_waiter_that_leaves() {
    Fixture f;
    f.cpu_mode();
    uint32_t a = 0, b = 0, ha = 0, hb = 0, fence = 0;
    uint64_t iova = 0;
    CHECK(f.svc->open(a) == kOk && f.svc->gem_new(a, kPage, 0, ha, iova) == kOk);
    CHECK(f.svc->open(b) == kOk && f.svc->gem_new(b, kPage, 0, hb, iova) == kOk);
    const aq::IbRef ra{ha, 4, 0}, rb{hb, 4, 0};
    const aq::SubmitReq qa{&ra, 1, nullptr, 0}, qb{&rb, 1, nullptr, 0};
    g_lazy = true;
    for (uint32_t i = 0; i < kMaxInFlight; ++i) CHECK(f.svc->submit(a, qa, fence) == kOk);
    CHECK(f.svc->submit(a, qa, fence) == kAgain); /* its own limit */
    run_cp();
    CHECK(f.svc->submit(a, qa, fence) == kOk);
    CHECK(f.svc->submit(b, qb, fence) == kAgain); /* a switch: in line */
    run_cp();
    CHECK(f.svc->submit(a, qa, fence) == kAgain); /* b's turn first */
    g_now += kWaiterStaleUs;
    CHECK(f.svc->submit(a, qa, fence) == kOk); /* b never came back */
    CHECK(f.svc->submit(b, qb, fence) == kAgain);
    run_cp();
    CHECK(f.svc->submit(a, qa, fence) == kAgain);
    CHECK(f.svc->close(b) == kOk); /* a waiter that closes leaves the line */
    CHECK(f.svc->submit(a, qa, fence) == kOk);
    g_lazy = false;
    run_cp();
    f.svc->shutdown();
    std::printf("PASS a_waiter_that_leaves\n");
    return true;
}

/* A hang is the fault of who ran it and the loss of whose work the reset drops: everybody else (the desktop with
 * nothing queued) keeps its fault count, and so its VkDevice. */
bool faults_are_per_client() {
    Fixture f;
    uint32_t bad = 0, queued = 0, idle = 0, hb = 0, hq = 0, hi = 0, fence = 0;
    uint64_t iova = 0, v = 0;
    CHECK(f.svc->open(bad) == kOk && f.svc->gem_new(bad, kPage, 0, hb, iova) == kOk);
    CHECK(f.svc->open(queued) == kOk && f.svc->gem_new(queued, kPage, 0, hq, iova) == kOk);
    CHECK(f.svc->open(idle) == kOk && f.svc->gem_new(idle, kPage, 0, hi, iova) == kOk);
    const aq::IbRef ri{hi, 4, 0}, rb{hb, 4, 0}, rq{hq, 4, 0};
    CHECK(f.svc->submit(idle, aq::SubmitReq{&ri, 1, nullptr, 0}, fence) == kOk); /* done at once */
    g_hung = true;
    CHECK(f.svc->submit(bad, aq::SubmitReq{&rb, 1, nullptr, 0}, fence) == kOk);
    CHECK(f.svc->submit(queued, aq::SubmitReq{&rq, 1, nullptr, 0}, fence) == kOk);
    f.svc->hang();
    f.svc->reset_begin();
    CHECK(f.svc->get_param(bad, kParamFaults, v) == kOk && v == 1);
    CHECK(f.svc->get_param(queued, kParamFaults, v) == kOk && v == 1);
    CHECK(f.svc->get_param(idle, kParamFaults, v) == kOk && v == 0);
    f.svc->shutdown();
    std::printf("PASS faults_are_per_client\n");
    return true;
}

/* The screen is imported like a surface, but it is never mapped with the CPU's caches on: the display's memory has
 * one write-combined mapping already. */
bool screen_is_write_combined() {
    Fixture f;
    uint32_t c = 0, h = 0, again = 0;
    uint64_t iova = 0, iova2 = 0, size = 0;
    CHECK(f.svc->open(c) == kOk);
    g_surface_owner = c;
    g_surface_id = kScreenSurface;
    CHECK(f.svc->gem_import(c, kScreenSurface, h, iova, size) == kOk && size == 3 * kPage);
    vm::BoInfo bi{};
    CHECK(f.svc->gem_info(c, h, bi) == kOk && bi.flags == vm::kBoCpuWc);
    CHECK(f.svc->gem_import(c, kScreenSurface, again, iova2, size) == kOk && again == h && iova2 == iova);
    CHECK(g_surface_refs == 1);
    CHECK(f.svc->gem_close(c, h) == kOk && g_surface_refs == 0);
    f.svc->shutdown();
    CHECK(g_mem_live == 0);
    std::printf("PASS screen_is_write_combined\n");
    return true;
}

} // namespace

int main() {
    const bool ok = params() && buffer_flags() && submit_wait_and_isolation() && close_is_deferred() &&
                    client_close_retires() && hang_stops_and_counts() && runs_out_cleanly() &&
                    retire_retried_until_idle() && watchdog_declares_hang() && reset_after_hang() &&
                    one_process_cannot_take_all_slots() && clients_share_the_queue() && a_waiter_that_leaves() && faults_are_per_client() &&
                    screen_is_write_combined();
    if (!ok) return 1;
    std::printf("PASS gpu_a690_service\n");
    return 0;
}
