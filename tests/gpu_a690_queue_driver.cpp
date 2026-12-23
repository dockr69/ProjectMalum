// Host checks for malum-kext/gpu_a690_queue.{hpp,cpp}: submissions from two clients through the kernel ring,
// executed by a fake CP that decodes the ring (table switches, IBs, fences), with a fake clock.
#include "gpu_a690_queue.hpp"
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

using namespace malum;
using namespace malum::a690queue;
namespace sm = malum::gpu_smmu;
namespace vm = malum::a690vm;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

constexpr uint64_t kPage = 0x1000, kTableBase = 0x40000000ull, kMemBase = 0x100000000ull;
constexpr uint64_t kFenceIova = 0x0001000000010000ull, kInfoIova = kFenceIova + gpu_ring::kMemptrsSmmuInfo;
constexpr uint64_t kEmpty = 0x7f000ull; /* the empty table's phys (never walked here) */

/* ---- tables and backing (as in gpu_a690_vm_driver) ---- */
struct Table {
    alignas(4096) uint64_t e[512];
};
std::vector<std::unique_ptr<Table>> g_tables;
uint64_t *alloc_table(void *, uint64_t *phys) {
    g_tables.push_back(std::make_unique<Table>());
    std::memset(g_tables.back()->e, 0, sizeof g_tables.back()->e);
    *phys = kTableBase + (g_tables.size() - 1) * kPage;
    return g_tables.back()->e;
}
void free_table(void *, uint64_t) {}
uint64_t *table_va(void *, uint64_t phys) { return g_tables[(phys - kTableBase) / kPage]->e; }
int flush(void *, int) { return sm::kOk; }
void barrier(void *) {}
uint64_t g_next_phys;
uint64_t mem_alloc(void *, uint64_t bytes, bool) {
    const uint64_t base = g_next_phys;
    g_next_phys += bytes + kPage;
    return base;
}
void mem_free(void *, uint64_t) {}
uint64_t mem_phys(void *, uint64_t cookie, uint64_t off) { return cookie + off; }

/* ---- the fake CP ---- */
struct Exec {
    uint64_t table, iova;
    uint32_t dwords;
};
alignas(64) uint32_t g_ring[gpu_ring::kRingDwords];
alignas(64) uint32_t g_memptrs[1024];
uint32_t g_wptr;
uint64_t g_table;        /* the CP's TTBR0 */
uint32_t g_switch_vm;    /* the vm id the last switch recorded */
uint32_t g_switches, g_kicks;
bool g_hung;             /* the CP stops at the first IB */
bool g_lazy;             /* the CP runs only when the clock advances */
std::vector<Exec> g_exec;
uint64_t g_now;

void run_cp() {
    uint32_t &rptr = g_memptrs[gpu_ring::kMemptrsRptr / 4];
    while (rptr != g_wptr) {
        const uint32_t h = g_ring[rptr];
        const uint32_t n = (h >> 30) == 1 ? (h & 0x7fu) : (h & 0x3fffu);
        auto at = [&](uint32_t i) { return g_ring[(rptr + 1 + i) % gpu_ring::kRingDwords]; };
        if ((h >> 28) == 7) {
            const uint32_t op = (h >> 16) & 0x7fu;
            if (op == gpu_ring::CP_SMMU_TABLE_UPDATE) {
                g_table = at(0) | uint64_t(at(1) & 0xffffu) << 32;
                ++g_switches;
            } else if (op == gpu_ring::CP_MEM_WRITE) {
                if ((at(0) | uint64_t(at(1)) << 32) == kInfoIova) g_switch_vm = at(4);
            } else if (op == gpu_ring::CP_INDIRECT_BUFFER) {
                if (g_hung) return;
                g_exec.push_back({g_table, at(0) | uint64_t(at(1)) << 32, at(2)});
            } else if (op == gpu_ring::CP_EVENT_WRITE && n == 4) {
                if ((at(1) | uint64_t(at(2)) << 32) == kFenceIova) g_memptrs[0] = at(3);
            }
        }
        rptr = (rptr + 1 + n) % gpu_ring::kRingDwords;
    }
}
void kick(void *, uint32_t wptr) {
    g_wptr = wptr;
    ++g_kicks;
    if (!g_lazy) run_cp();
}
uint64_t now_us(void *) { return g_now; }
uint32_t g_cpu_switches;
int g_cpu_switch_rc;
int set_ttbr0(void *, uint64_t table) {
    if (g_cpu_switch_rc != kOk) return g_cpu_switch_rc;
    /* only legal with the CP idle */
    if (g_memptrs[gpu_ring::kMemptrsRptr / 4] != g_wptr) return kIo;
    g_table = table;
    ++g_cpu_switches;
    return kOk;
}
void delay_us(void *, uint32_t us) {
    g_now += us;
    run_cp();
}

struct Fixture {
    sm::Env smmu{nullptr, alloc_table, free_table, table_va, flush, barrier};
    vm::MemEnv mem{nullptr, mem_alloc, mem_free, mem_phys};
    gpu_ring::Ring ring{g_ring, g_memptrs + gpu_ring::kMemptrsRptr / 4};
    std::unique_ptr<vm::Vm> a = std::make_unique<vm::Vm>(), b = std::make_unique<vm::Vm>();
    std::unique_ptr<Queue> q;
    Fixture() {
        g_tables.clear();
        g_next_phys = kMemBase;
        std::memset(g_ring, 0, sizeof g_ring);
        std::memset(g_memptrs, 0, sizeof g_memptrs);
        g_wptr = 0;
        g_table = kEmpty;
        g_switch_vm = g_switches = g_kicks = 0;
        g_hung = g_lazy = false;
        g_cpu_switches = 0;
        g_cpu_switch_rc = kOk;
        g_exec.clear();
        g_now = 1000;
        (void)a->init(smmu, mem, 0);
        (void)b->init(smmu, mem, 0);
        q = std::make_unique<Queue>(ring, g_memptrs, kFenceIova, kInfoIova, kEmpty,
                                    Env{nullptr, kick, now_us, delay_us, nullptr});
    }
    /* the CPU switches TTBR0 (no CP aperture) */
    void cpu_mode() {
        q = std::make_unique<Queue>(ring, g_memptrs, kFenceIova, kInfoIova, kEmpty,
                                    Env{nullptr, kick, now_us, delay_us, set_ttbr0});
    }
};

bool runs_and_switches_tables() {
    Fixture f;
    uint32_t ha = 0, hb = 0;
    uint64_t ia = 0, ib = 0;
    CHECK(f.a->bo_new(kPage, vm::kBoGpuReadOnly, ha, ia) == vm::kOk);
    CHECK(f.b->bo_new(kPage, vm::kBoGpuReadOnly, hb, ib) == vm::kOk);
    const IbRef ra{ha, 8, 0x10}, rb{hb, 4, 0};
    uint32_t s1 = 0, s2 = 0, s3 = 0;
    CHECK(f.q->submit(*f.a, 7, SubmitReq{&ra, 1, nullptr, 0}, s1) == kOk && s1 == 1);
    CHECK(g_switches == 1 && g_switch_vm == 7 && g_table == f.a->table());
    CHECK(f.q->submit(*f.a, 7, SubmitReq{&ra, 1, nullptr, 0}, s2) == kOk && s2 == 2);
    CHECK(g_switches == 1); /* same client: no switch */
    CHECK(f.q->submit(*f.b, 9, SubmitReq{&rb, 1, nullptr, 0}, s3) == kOk && s3 == 3);
    CHECK(g_switches == 2 && g_switch_vm == 9);
    CHECK(g_exec.size() == 3);
    CHECK(g_exec[0].table == f.a->table() && g_exec[0].iova == ia + 0x10 && g_exec[0].dwords == 8);
    CHECK(g_exec[2].table == f.b->table() && g_exec[2].iova == ib && g_exec[2].dwords == 4);
    CHECK(f.q->completed() == 3 && f.q->wait(3, 100, 10) == kOk && g_kicks == 3);
    std::printf("PASS runs_and_switches_tables\n");
    return true;
}

bool rejects_without_side_effects() {
    Fixture f;
    uint32_t h = 0, other = 0;
    uint64_t iova = 0;
    CHECK(f.a->bo_new(kPage, 0, h, iova) == vm::kOk);
    CHECK(f.b->bo_new(kPage, 0, other, iova) == vm::kOk);
    const IbRef good{h, 4, 0}, past{h, 2, kPage - 4}, foreign{other + 0x10000, 4, 0};
    IbRef many[kMaxIbs + 1];
    for (IbRef &r : many) r = good;
    uint32_t seqno = 77, bos[kMaxBos + 1] = {};
    const uint32_t wptr = f.ring.wptr();
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&good, 0, nullptr, 0}, seqno) == kInval);
    CHECK(f.q->submit(*f.a, 1, SubmitReq{nullptr, 1, nullptr, 0}, seqno) == kInval);
    CHECK(f.q->submit(*f.a, 1, SubmitReq{many, kMaxIbs + 1, nullptr, 0}, seqno) == kInval);
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&good, 1, nullptr, 1}, seqno) == kInval);
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&good, 1, bos, kMaxBos + 1}, seqno) == kInval);
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&past, 1, nullptr, 0}, seqno) == kInval);
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&foreign, 1, nullptr, 0}, seqno) == kNoEnt);
    bos[0] = h;
    bos[1] = 0x12345678u;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&good, 1, bos, 2}, seqno) == kNoEnt);
    CHECK(seqno == 77 && f.ring.wptr() == wptr && f.q->last() == 0 && g_kicks == 0 && g_switches == 0);
    CHECK(f.a->bo_free(h, 0) == vm::kOk); /* never marked busy by the rejected requests */
    vm::Vm empty;
    CHECK(f.q->submit(empty, 1, SubmitReq{&good, 1, nullptr, 0}, seqno) == kInval); /* not initialised */
    std::printf("PASS rejects_without_side_effects\n");
    return true;
}

bool marks_buffers_busy() {
    Fixture f;
    uint32_t ibh = 0, rt = 0, unused = 0;
    uint64_t iova = 0;
    CHECK(f.a->bo_new(kPage, vm::kBoGpuReadOnly, ibh, iova) == vm::kOk);
    CHECK(f.a->bo_new(kPage, 0, rt, iova) == vm::kOk);
    CHECK(f.a->bo_new(kPage, 0, unused, iova) == vm::kOk);
    g_lazy = true;
    const IbRef r{ibh, 4, 0};
    uint32_t seqno = 0;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&r, 1, &rt, 1}, seqno) == kOk);
    CHECK(f.a->bo_free(ibh, f.q->completed()) == vm::kBusy);
    CHECK(f.a->bo_free(rt, f.q->completed()) == vm::kBusy);
    /* not in the buffer list, but from the same address space: still busy */
    CHECK(f.a->bo_free(unused, f.q->completed()) == vm::kBusy);
    uint32_t other = 0;
    CHECK(f.b->bo_new(kPage, 0, other, iova) == vm::kOk && f.b->bo_free(other, f.q->completed()) == vm::kOk);
    CHECK(f.q->wait(seqno, 1000, 10) == kOk);
    CHECK(f.a->bo_free(ibh, f.q->completed()) == vm::kOk && f.a->bo_free(rt, f.q->completed()) == vm::kOk);
    CHECK(f.a->bo_free(unused, f.q->completed()) == vm::kOk);
    std::printf("PASS marks_buffers_busy\n");
    return true;
}

bool waits_are_bounded() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.a->bo_new(kPage, 0, h, iova) == vm::kOk);
    const IbRef r{h, 4, 0};
    uint32_t seqno = 0;
    CHECK(f.q->wait(1, 100, 10) == kInval); /* not issued */
    g_hung = true;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&r, 1, nullptr, 0}, seqno) == kOk);
    const uint64_t t0 = g_now;
    CHECK(f.q->wait(seqno, 500, 50) == kTimeout);
    CHECK(g_now - t0 >= 500 && g_now - t0 < 600);
    CHECK(!f.q->dead()); /* the queue does not decide on its own */
    f.q->fail();
    uint32_t s2 = 0;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&r, 1, nullptr, 0}, s2) == kIo && f.q->last() == seqno);
    CHECK(f.q->retire_vm(*f.a, s2) == kIo);
    std::printf("PASS waits_are_bounded\n");
    return true;
}

bool retire_switches_away() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.a->bo_new(kPage, 0, h, iova) == vm::kOk);
    const IbRef r{h, 4, 0};
    uint32_t seqno = 0, rs = 0;
    CHECK(f.q->retire_vm(*f.a, rs) == kOk && rs == 0 && g_kicks == 0); /* never current */
    CHECK(f.q->submit(*f.a, 3, SubmitReq{&r, 1, nullptr, 0}, seqno) == kOk);
    CHECK(f.q->retire_vm(*f.b, rs) == kOk && rs == seqno && g_kicks == 1); /* b is not current */
    CHECK(f.q->retire_vm(*f.a, rs) == kOk && rs == seqno + 1);
    CHECK(g_table == kEmpty && g_switch_vm == 0 && g_exec.size() == 1);
    CHECK(f.q->wait(rs, 100, 10) == kOk);
    CHECK(f.q->retire_vm(*f.a, rs) == kOk && rs == seqno + 1 && g_kicks == 2); /* already away */
    f.a->destroy();
    std::printf("PASS retire_switches_away\n");
    return true;
}

bool ring_full_is_again() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.a->bo_new(kPage, 0, h, iova) == vm::kOk);
    g_lazy = true; /* nothing consumed until the clock moves */
    IbRef r[kMaxIbs];
    for (IbRef &x : r) x = IbRef{h, 4, 0};
    uint32_t seqno = 0, n = 0;
    int rc = kOk;
    while ((rc = f.q->submit(*f.a, 1, SubmitReq{r, kMaxIbs, nullptr, 0}, seqno)) == kOk) ++n;
    CHECK(rc == kAgain && n > 100 && f.q->last() == n);
    CHECK(f.q->wait(n, 100, 10) == kOk); /* the CP drains it */
    CHECK(f.q->submit(*f.a, 1, SubmitReq{r, kMaxIbs, nullptr, 0}, seqno) == kOk && seqno == n + 1);
    std::printf("PASS ring_full_is_again\n");
    return true;
}

bool cpu_switch_only_when_idle() {
    Fixture f;
    f.cpu_mode();
    uint32_t ha = 0, hb = 0;
    uint64_t ia = 0, ib = 0;
    CHECK(f.a->bo_new(kPage, 0, ha, ia) == vm::kOk && f.b->bo_new(kPage, 0, hb, ib) == vm::kOk);
    const IbRef ra{ha, 4, 0}, rb{hb, 4, 0};
    uint32_t s1 = 0, s2 = 0, s3 = 0;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&ra, 1, nullptr, 0}, s1) == kOk);
    CHECK(g_switches == 0 && g_cpu_switches == 1 && g_table == f.a->table()); /* nothing on the ring */
    CHECK(g_exec.size() == 1 && g_exec[0].table == f.a->table());
    g_lazy = true;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&ra, 1, nullptr, 0}, s2) == kOk && g_cpu_switches == 1);
    /* b needs the table while a's work is queued: kAgain at once, no waiting inside the call */
    const uint64_t t0 = g_now;
    CHECK(f.q->submit(*f.b, 2, SubmitReq{&rb, 1, nullptr, 0}, s3) == kAgain && f.q->last() == s2);
    CHECK(g_now == t0 && g_cpu_switches == 1);
    CHECK(f.q->wait(s2, 1000, 10) == kOk && g_exec.size() == 2 && g_exec[1].table == f.a->table());
    CHECK(f.q->submit(*f.b, 2, SubmitReq{&rb, 1, nullptr, 0}, s3) == kOk && s3 == s2 + 1);
    CHECK(g_cpu_switches == 2);
    CHECK(f.q->wait(s3, 1000, 10) == kOk && g_exec.size() == 3 && g_exec[2].table == f.b->table());
    /* a hung GPU never goes idle: kAgain, nothing queued */
    g_hung = true;
    CHECK(f.q->submit(*f.b, 2, SubmitReq{&rb, 1, nullptr, 0}, s3) == kOk);
    const uint32_t last = f.q->last();
    const uint64_t t1 = g_now;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&ra, 1, nullptr, 0}, s1) == kAgain && f.q->last() == last);
    CHECK(f.q->retire_vm(*f.b, s1) == kAgain && g_table == f.b->table() && g_now == t1);
    g_hung = false;
    run_cp();
    CHECK(f.q->retire_vm(*f.b, s1) == kOk && s1 == f.q->last() && g_table == kEmpty);
    /* a failing switch is reported, the table stays */
    g_cpu_switch_rc = kTimeout;
    CHECK(f.q->submit(*f.a, 1, SubmitReq{&ra, 1, nullptr, 0}, s1) == kIo && g_table == kEmpty);
    std::printf("PASS cpu_switch_only_when_idle\n");
    return true;
}

} // namespace

int main() {
    const bool ok = runs_and_switches_tables() && rejects_without_side_effects() && marks_buffers_busy() &&
                    waits_are_bounded() && retire_switches_away() && ring_full_is_again() &&
                    cpu_switch_only_when_idle();
    if (!ok) return 1;
    std::printf("PASS gpu_a690_queue\n");
    return 0;
}
