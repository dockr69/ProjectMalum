// Host checks for malum-kext/gpu_a690_service.{hpp,cpp}: clients, msm-style parameters and buffer flags,
// submissions through the real queue and ring into a fake CP, deferred close, client retirement and hangs.
#include "gpu_a690_service.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

using namespace ravyn;
using namespace ravyn::a690svc;
namespace sm = ravyn::gpu_smmu;
namespace vm = ravyn::a690vm;
namespace aq = ravyn::a690queue;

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
constexpr uint64_t kEmpty = 0x7f000ull;

/* ---- tables, backing and objects with live counts ---- */
struct Table {
    alignas(4096) uint64_t e[512];
};
std::vector<std::unique_ptr<Table>> g_tables;
std::vector<bool> g_table_live;
uint64_t *alloc_table(void *, uint64_t *phys) {
    g_tables.push_back(std::make_unique<Table>());
    std::memset(g_tables.back()->e, 0, sizeof g_tables.back()->e);
    g_table_live.push_back(true);
    *phys = kTableBase + (g_tables.size() - 1) * kPage;
    return g_tables.back()->e;
}
void free_table(void *, uint64_t phys) { g_table_live[(phys - kTableBase) / kPage] = false; }
uint64_t *table_va(void *, uint64_t phys) { return g_tables[(phys - kTableBase) / kPage]->e; }
int flush(void *, int) { return sm::kOk; }
void barrier(void *) {}
uint64_t g_next_phys;
int g_mem_live;
uint64_t mem_alloc(void *, uint64_t bytes) {
    const uint64_t base = g_next_phys;
    g_next_phys += bytes + kPage;
    ++g_mem_live;
    return base;
}
void mem_free(void *, uint64_t) { --g_mem_live; }
uint64_t mem_phys(void *, uint64_t cookie, uint64_t off) { return cookie + off; }
int g_obj_live, g_obj_left;
void *obj_alloc(void *, size_t bytes) {
    if (g_obj_left == 0) return nullptr;
    if (g_obj_left > 0) --g_obj_left;
    ++g_obj_live;
    return std::calloc(1, bytes);
}
void obj_free(void *, void *p, size_t) {
    --g_obj_live;
    std::free(p);
}
int tables_live() {
    int n = 0;
    for (bool l : g_table_live) n += l;
    return n;
}

/* ---- the fake CP (as in gpu_a690_queue_driver) ---- */
alignas(64) uint32_t g_ring[gpu_ring::kRingDwords];
alignas(64) uint32_t g_memptrs[1024];
uint32_t g_wptr;
uint64_t g_table;
uint32_t g_ibs;
bool g_hung, g_lazy;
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
            } else if (op == gpu_ring::CP_INDIRECT_BUFFER) {
                if (g_hung) return;
                ++g_ibs;
            } else if (op == gpu_ring::CP_EVENT_WRITE && n == 4) {
                if ((at(1) | uint64_t(at(2)) << 32) == kFenceIova) g_memptrs[0] = at(3);
            }
        }
        rptr = (rptr + 1 + n) % gpu_ring::kRingDwords;
    }
}
void kick(void *, uint32_t wptr) {
    g_wptr = wptr;
    if (!g_lazy) run_cp();
}
uint64_t now_us(void *) { return g_now; }
void delay_us(void *, uint32_t us) {
    g_now += us;
    run_cp();
}

struct Fixture {
    sm::Env smmu{nullptr, alloc_table, free_table, table_va, flush, barrier};
    vm::MemEnv mem{nullptr, mem_alloc, mem_free, mem_phys};
    gpu_ring::Ring ring{g_ring, g_memptrs + gpu_ring::kMemptrsRptr / 4};
    std::unique_ptr<aq::Queue> q;
    std::unique_ptr<Service> svc;
    Fixture() {
        g_tables.clear();
        g_table_live.clear();
        g_next_phys = kMemBase;
        g_mem_live = g_obj_live = 0;
        g_obj_left = -1;
        std::memset(g_ring, 0, sizeof g_ring);
        std::memset(g_memptrs, 0, sizeof g_memptrs);
        g_wptr = g_ibs = 0;
        g_table = kEmpty;
        g_hung = g_lazy = false;
        g_now = 1000;
        q = std::make_unique<aq::Queue>(ring, g_memptrs, kFenceIova, kInfoIova, kEmpty,
                                        aq::Env{nullptr, kick, now_us, delay_us});
        svc = std::make_unique<Service>(*q, smmu, mem, ObjEnv{nullptr, obj_alloc, obj_free});
    }
};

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

bool runs_out_cleanly() {
    Fixture f;
    uint32_t ids[kMaxClients] = {}, extra = 0;
    for (uint32_t i = 0; i < kMaxClients; ++i) CHECK(f.svc->open(ids[i]) == kOk);
    CHECK(f.svc->open(extra) == kNoSpc);
    CHECK(f.svc->close(ids[3]) == kOk && f.svc->open(extra) == kOk && extra != ids[3]);
    f.svc->shutdown();
    g_obj_left = 0;
    CHECK(f.svc->open(extra) == kNoMem && g_obj_live == 0);
    std::printf("PASS runs_out_cleanly\n");
    return true;
}

} // namespace

int main() {
    const bool ok = params() && buffer_flags() && submit_wait_and_isolation() && close_is_deferred() &&
                    client_close_retires() && hang_stops_and_counts() && runs_out_cleanly();
    if (!ok) return 1;
    std::printf("PASS gpu_a690_service\n");
    return 0;
}
