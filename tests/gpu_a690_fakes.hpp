// Shared fakes for the P3 service tests (gpu_a690_service_driver, gpu_a690_uc_driver): a table pool, backing and
// object allocators with live counts, and a fake CP that executes the kernel ring (table switches, IBs, fences).
#pragma once
#include "gpu_a690_service.hpp"
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

namespace fake {

using namespace malum;
using namespace malum::a690svc;
namespace sm = malum::gpu_smmu;
namespace vm = malum::a690vm;
namespace aq = malum::a690queue;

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
uint64_t mem_alloc(void *, uint64_t bytes, bool) {
    const uint64_t base = g_next_phys;
    g_next_phys += bytes + kPage;
    ++g_mem_live;
    return base;
}
/* surfaces have their own physical range, so that a returned reference is told from a returned buffer */
constexpr uint64_t kSurfaceBase = 0x300000000ull;
int g_surface_refs;
void mem_free(void *, uint64_t cookie) {
    --g_mem_live;
    if (cookie >= kSurfaceBase) --g_surface_refs;
}
uint64_t mem_phys(void *, uint64_t cookie, uint64_t off) { return cookie + off; }
/* surfaces: id 7 (g_surface_id) belongs to the client in g_surface_owner (kAnyClient: to all), 3 pages; everything else is unknown.
 * Every open takes a reference on the same memory; g_surface_memory moves on when the id is given to a new surface. */
constexpr uint32_t kAnyClient = 0xffffffffu;
uint32_t g_surface_owner;
uint32_t g_surface_id = 7;
uint64_t g_surface_memory = kSurfaceBase;
int64_t g_surface_bytes = 3 * kPage;
uint64_t open_surface(void *, uint32_t client, uint32_t surface, uint64_t *size) {
    if (surface != g_surface_id || (client != g_surface_owner && g_surface_owner != kAnyClient)) return 0;
    *size = uint64_t(g_surface_bytes);
    ++g_mem_live;
    ++g_surface_refs;
    return g_surface_memory;
}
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
uint32_t g_job_us; /* each indirect buffer takes this long (0: at once) */
uint64_t g_job_start;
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
                if (g_job_us) {
                    if (!g_job_start) g_job_start = g_now;
                    if (g_now - g_job_start < g_job_us) return; /* still running: the read pointer stays */
                    g_job_start = 0;
                }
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
int set_ttbr0(void *, uint64_t table) {
    if (g_memptrs[gpu_ring::kMemptrsRptr / 4] != g_wptr) return -5; /* only with the CP idle */
    g_table = table;
    return 0;
}
void delay_us(void *, uint32_t us) {
    g_now += us;
    run_cp();
}

struct Fixture {
    sm::Env smmu{nullptr, alloc_table, free_table, table_va, flush, barrier};
    vm::MemEnv mem{nullptr, mem_alloc, mem_free, mem_phys, open_surface};
    gpu_ring::Ring ring{g_ring, g_memptrs + gpu_ring::kMemptrsRptr / 4};
    std::unique_ptr<aq::Queue> q;
    std::unique_ptr<Service> svc;
    Fixture() {
        g_tables.clear();
        g_table_live.clear();
        g_next_phys = kMemBase;
        g_mem_live = g_obj_live = 0;
        g_obj_left = -1;
        g_surface_owner = 0;
        g_surface_refs = 0;
        g_surface_memory = kSurfaceBase;
        g_surface_bytes = 3 * kPage;
        std::memset(g_ring, 0, sizeof g_ring);
        std::memset(g_memptrs, 0, sizeof g_memptrs);
        g_wptr = g_ibs = 0;
        g_table = kEmpty;
        g_hung = g_lazy = false;
        g_job_us = 0;
        g_job_start = 0;
        g_now = 1000;
        q = std::make_unique<aq::Queue>(ring, g_memptrs, kFenceIova, kInfoIova, kEmpty,
                                        aq::Env{nullptr, kick, now_us, delay_us, nullptr});
        svc = std::make_unique<Service>(*q, smmu, mem, ObjEnv{nullptr, obj_alloc, obj_free});
    }
    /* the CPU switches TTBR0 (no CP aperture) */
    void cpu_mode() {
        svc.reset();
        q = std::make_unique<aq::Queue>(ring, g_memptrs, kFenceIova, kInfoIova, kEmpty,
                                        aq::Env{nullptr, kick, now_us, delay_us, set_ttbr0});
        svc = std::make_unique<Service>(*q, smmu, mem, ObjEnv{nullptr, obj_alloc, obj_free});
    }
};

} // namespace fake
