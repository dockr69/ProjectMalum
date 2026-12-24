// Host checks for malum-kext/gpu_a690_vm.{hpp,cpp}: a client address space against a fake table pool, flush and
// backing allocator.
#include "gpu_a690_vm.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

using namespace malum;
using namespace malum::a690vm;
namespace sm = malum::gpu_smmu;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

constexpr uint64_t kPage = 0x1000, kTableBase = 0x40000000ull, kMemBase = 0x100000000ull;

struct Table {
    alignas(4096) uint64_t e[512];
};
std::vector<std::unique_ptr<Table>> g_tables;
std::vector<bool> g_table_live;
int g_table_left; /* < 0: unlimited */
int g_flush_fail_at, g_flushes;

uint64_t *alloc_table(void *, uint64_t *phys) {
    if (g_table_left == 0) return nullptr;
    if (g_table_left > 0) --g_table_left;
    g_tables.push_back(std::make_unique<Table>());
    std::memset(g_tables.back()->e, 0, sizeof g_tables.back()->e);
    g_table_live.push_back(true);
    *phys = kTableBase + (g_tables.size() - 1) * kPage;
    return g_tables.back()->e;
}
void free_table(void *, uint64_t phys) { g_table_live[(phys - kTableBase) / kPage] = false; }
uint64_t *table_va(void *, uint64_t phys) { return g_tables[(phys - kTableBase) / kPage]->e; }
int flush(void *, int) { return ++g_flushes == g_flush_fail_at ? sm::kTimeout : sm::kOk; }
void barrier(void *) {}

struct Backing {
    uint64_t base, bytes;
    bool live;
};
std::vector<Backing> g_mem;
uint64_t g_next_phys;
int g_mem_left;   /* < 0: unlimited */
bool g_scatter;   /* every page its own physical run */

bool g_cached; /* the last backing's cache mode */
uint64_t mem_alloc(void *, uint64_t bytes, bool cached) {
    g_cached = cached;
    if (g_mem_left == 0 || bytes == 0 || bytes % kPage) return 0;
    if (g_mem_left > 0) --g_mem_left;
    g_mem.push_back({g_next_phys, bytes, true});
    g_next_phys += (g_scatter ? 2 : 1) * bytes + kPage;
    return g_mem.size();
}
int g_frees;
void mem_free(void *, uint64_t cookie) {
    g_mem.at(cookie - 1).live = false;
    ++g_frees;
}
uint64_t mem_phys(void *, uint64_t cookie, uint64_t off) {
    const Backing &b = g_mem.at(cookie - 1);
    if (off >= b.bytes || off % kPage) return ~0ull;
    return b.base + (g_scatter ? 2 * off : off);
}

int tables_live() {
    int n = 0;
    for (bool l : g_table_live) n += l;
    return n;
}
int mem_live() {
    int n = 0;
    for (const Backing &b : g_mem) n += b.live;
    return n;
}

sm::Env smmu_env() {
    g_tables.clear();
    g_table_live.clear();
    g_table_left = -1;
    g_flush_fail_at = g_flushes = 0;
    return sm::Env{nullptr, alloc_table, free_table, table_va, flush, barrier};
}
MemEnv mem_env() {
    g_mem.clear();
    g_next_phys = kMemBase;
    g_mem_left = -1;
    g_frees = 0;
    g_scatter = false;
    return MemEnv{nullptr, mem_alloc, mem_free, mem_phys};
}

/* Fresh fakes and a Vm on bank 0. */
struct Fixture {
    sm::Env smmu = smmu_env();
    MemEnv mem = mem_env();
    std::unique_ptr<Vm> vm = std::make_unique<Vm>();
    bool ok = vm->init(smmu, mem, 0) == kOk;
    uint64_t desc(uint64_t iova) const { return sm::lookup(smmu, sm::Root{vm->table()}, iova); }
};

bool maps_pages_and_guard() {
    Fixture f;
    CHECK(f.ok && f.vm->table() != 0);
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.vm->bo_new(5000, 0, h, iova) == kOk && h != 0 && iova == kVaBase);
    BoInfo bi{};
    CHECK(f.vm->bo_info(h, bi) == kOk && bi.iova == iova && bi.size == 2 * kPage && bi.flags == 0);
    CHECK((f.desc(iova) & sm::kDescAddr) == g_mem[0].base && (f.desc(iova) & ~sm::kDescAddr) == sm::kDescPage);
    CHECK((f.desc(iova + kPage) & sm::kDescAddr) == g_mem[0].base + kPage);
    CHECK(f.desc(iova + 2 * kPage) == 0); /* guard */
    CHECK(g_flushes == 1);                /* one contiguous run */
    uint32_t h2 = 0;
    uint64_t iova2 = 0;
    CHECK(f.vm->bo_new(kPage, kBoGpuReadOnly, h2, iova2) == kOk && h2 != h);
    CHECK(iova2 == iova + 3 * kPage); /* after the guard page */
    CHECK(f.desc(iova2) == ((g_mem[1].base & sm::kDescAddr) | sm::kDescPage | sm::kDescReadOnly));
    uint32_t h3 = 0;
    uint64_t iova3 = 0;
    CHECK(f.vm->bo_new(kPage, kBoCpuCached | kBoGpuCoherent, h3, iova3) == kOk);
    CHECK((f.desc(iova3) & ~sm::kDescAddr) == (sm::kDescPage | sm::kDescCoherent));
    CHECK(f.vm->bo_close(h3, 0) == kOk);
    CHECK(f.vm->live() == 2);
    f.vm->destroy();
    CHECK(tables_live() == 0 && mem_live() == 0);
    std::printf("PASS maps_pages_and_guard\n");
    return true;
}

bool scattered_backing() {
    Fixture f;
    g_scatter = true;
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.vm->bo_new(3 * kPage, 0, h, iova) == kOk);
    for (uint64_t off = 0; off < 3 * kPage; off += kPage)
        CHECK((f.desc(iova + off) & sm::kDescAddr) == g_mem[0].base + 2 * off);
    CHECK(g_flushes == 3); /* one map per run */
    f.vm->destroy();
    std::printf("PASS scattered_backing\n");
    return true;
}

bool rejects_bad_arguments() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.vm->bo_new(0, 0, h, iova) == kInval);
    CHECK(f.vm->bo_new(kMaxBoBytes + 1, 0, h, iova) == kInval);
    CHECK(f.vm->bo_new(~0ull, 0, h, iova) == kInval);
    CHECK(f.vm->bo_new(kPage, 1u << 5, h, iova) == kInval);
    CHECK(f.vm->live() == 0 && mem_live() == 0 && g_mem.empty());
    BoInfo bi{};
    CHECK(f.vm->bo_info(0, bi) == kNoEnt && f.vm->bo_info(0xffffffffu, bi) == kNoEnt);
    CHECK(f.vm->bo_free(0, 0) == kNoEnt && f.vm->bo_use(12345, 1) == kNoEnt);
    f.vm->destroy();
    std::printf("PASS rejects_bad_arguments\n");
    return true;
}

bool stale_handles_and_reuse() {
    Fixture f;
    uint32_t a = 0, b = 0;
    uint64_t ia = 0, ib = 0;
    CHECK(f.vm->bo_new(kPage, 0, a, ia) == kOk);
    CHECK(f.vm->bo_free(a, 0) == kOk);
    CHECK(f.desc(ia) == 0 && mem_live() == 0);
    BoInfo bi{};
    CHECK(f.vm->bo_info(a, bi) == kNoEnt && f.vm->bo_free(a, 0) == kNoEnt);
    CHECK(f.vm->bo_new(kPage, 0, b, ib) == kOk && b != a && ib == ia); /* first fit reuses the range */
    CHECK(f.vm->bo_info(a, bi) == kNoEnt && f.vm->bo_info(b, bi) == kOk);
    f.vm->destroy();
    std::printf("PASS stale_handles_and_reuse\n");
    return true;
}

bool busy_until_fence() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kOk);
    CHECK(f.vm->bo_free(h, 0) == kOk); /* never used: free at once */
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kOk);
    CHECK(f.vm->bo_use(h, 5) == kOk);
    CHECK(f.vm->bo_free(h, 4) == kBusy && f.vm->live() == 1);
    CHECK(f.vm->bo_free(h, 5) == kOk && f.vm->live() == 0);
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kOk);
    CHECK(f.vm->bo_use(h, 2) == kOk); /* across the wrap */
    CHECK(f.vm->bo_free(h, 0xfffffff0u) == kBusy && f.vm->bo_free(h, 3) == kOk);
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kOk);
    f.vm->submitted(9); /* a submission that did not list the buffer */
    CHECK(f.vm->bo_free(h, 8) == kBusy && f.vm->bo_free(h, 9) == kOk);
    f.vm->destroy();
    std::printf("PASS busy_until_fence\n");
    return true;
}

bool resolves_indirect_buffers() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.vm->bo_new(2 * kPage, kBoGpuReadOnly, h, iova) == kOk);
    gpu_ring::Ib ib{};
    CHECK(f.vm->resolve_ib(h, 0x40, 16, ib) == kOk && ib.iova == iova + 0x40 && ib.dwords == 16);
    CHECK(f.vm->resolve_ib(h, 0, 2 * kPage / 4, ib) == kOk);     /* the whole buffer */
    CHECK(f.vm->resolve_ib(h, 4, 2 * kPage / 4, ib) == kInval);  /* one word past */
    CHECK(f.vm->resolve_ib(h, 2, 4, ib) == kInval);              /* unaligned */
    CHECK(f.vm->resolve_ib(h, 0, 0, ib) == kInval);
    CHECK(f.vm->resolve_ib(h, 0, 1u << 20, ib) == kInval);
    CHECK(f.vm->resolve_ib(h, ~0ull - 3, 4, ib) == kInval);      /* offset overflow */
    CHECK(f.vm->resolve_ib(h + 1, 0, 4, ib) == kNoEnt);
    f.vm->destroy();
    std::printf("PASS resolves_indirect_buffers\n");
    return true;
}

bool runs_out_cleanly() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    g_mem_left = 0;
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kNoMem && f.vm->live() == 0);
    g_mem_left = -1;
    const int before = tables_live();
    g_table_left = 0; /* the first map needs level 1-3 tables */
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kNoMem);
    CHECK(f.vm->live() == 0 && mem_live() == 0 && tables_live() == before);
    /* a later run fails: the runs before it are unmapped again (scattered pages, the 513th needs a new
     * level-3 table) */
    g_scatter = true;
    g_table_left = 3;
    CHECK(f.vm->bo_new(0x200000 + kPage, 0, h, iova) == kNoMem);
    CHECK(f.desc(kVaBase) == 0 && f.desc(kVaBase + 0x1ff000) == 0);
    CHECK(f.vm->live() == 0 && f.vm->quarantined() == 0 && mem_live() == 0);
    g_scatter = false;
    g_table_left = -1;
    /* every slot */
    for (uint32_t i = 0; i < kMaxBos; ++i) CHECK(f.vm->bo_new(kPage, 0, h, iova) == kOk);
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kNoSpc);
    f.vm->destroy();
    CHECK(tables_live() == 0 && mem_live() == 0);
    /* the address range: 15 buffers of kMaxBoBytes and their guards fit in 4 GB, a 16th does not */
    Fixture g;
    for (int i = 0; i < 15; ++i) CHECK(g.vm->bo_new(kMaxBoBytes, 0, h, iova) == kOk);
    CHECK(g.vm->bo_new(kMaxBoBytes, 0, h, iova) == kNoSpc);
    /* what is left: 4 GB - 15 * (256 MB + 4 KB) = 256 MB - 60 KB, a buffer of 256 MB - 64 KB and its guard */
    CHECK(g.vm->bo_new(kMaxBoBytes - 16 * kPage + 1, 0, h, iova) == kNoSpc);
    CHECK(g.vm->bo_new(kMaxBoBytes - 16 * kPage, 0, h, iova) == kOk);
    CHECK(iova + kMaxBoBytes - 16 * kPage + kPage == kVaBase + kVaSize);
    g.vm->destroy();
    std::printf("PASS runs_out_cleanly\n");
    return true;
}

bool flush_timeouts_quarantine() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    g_flush_fail_at = g_flushes + 1; /* the map's flush */
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kTimeout);
    CHECK(f.vm->live() == 0 && f.vm->quarantined() == 1 && mem_live() == 1);
    uint32_t h2 = 0;
    uint64_t iova2 = 0;
    CHECK(f.vm->bo_new(kPage, 0, h2, iova2) == kOk && iova2 != iova); /* the range stays reserved */
    g_flush_fail_at = g_flushes + 1; /* the unmap's flush */
    CHECK(f.vm->bo_free(h2, 0) == kTimeout);
    BoInfo bi{};
    CHECK(f.vm->bo_info(h2, bi) == kNoEnt && f.vm->quarantined() == 2 && mem_live() == 2);
    f.vm->destroy();
    CHECK(tables_live() == 0 && mem_live() == 0 && f.vm->quarantined() == 0);
    std::printf("PASS flush_timeouts_quarantine\n");
    return true;
}

bool deferred_close() {
    Fixture f;
    uint32_t h = 0, idle = 0;
    uint64_t iova = 0, iova2 = 0;
    CHECK(f.vm->bo_new(kPage, kBoCpuWc, h, iova) == kOk);
    BoInfo bi{};
    CHECK(f.vm->bo_info(h, bi) == kOk && bi.flags == kBoCpuWc);
    CHECK(f.vm->bo_new(kPage, kBoCpuWc | kBoCpuCached, idle, iova2) == kInval); /* one cache mode */
    CHECK(!g_cached); /* write-combined unless the client asked for cached memory */
    uint32_t hc = 0;
    CHECK(f.vm->bo_new(kPage, kBoCpuCached, hc, iova2) == kOk && g_cached && f.vm->bo_free(hc, 0) == kOk);
    CHECK(f.vm->bo_new(kPage, 0, idle, iova2) == kOk);
    CHECK(f.vm->bo_close(idle, 0) == kOk && f.vm->live() == 1 && mem_live() == 1); /* idle: at once */
    f.vm->submitted(4);
    CHECK(f.vm->bo_close(h, 3) == kOk);              /* busy: deferred, but the handle is gone */
    gpu_ring::Ib ib{};
    CHECK(f.vm->bo_info(h, bi) == kNoEnt && f.vm->resolve_ib(h, 0, 4, ib) == kNoEnt && f.vm->bo_use(h, 5) == kNoEnt);
    CHECK(f.vm->bo_close(h, 3) == kNoEnt && f.vm->bo_free(h, 9) == kNoEnt);
    CHECK(f.desc(iova) != 0 && mem_live() == 1);     /* still mapped for the GPU */
    CHECK(f.vm->reap(3) == 0 && f.desc(iova) != 0);
    CHECK(f.vm->reap(4) == 1 && f.desc(iova) == 0 && mem_live() == 0 && f.vm->live() == 0);
    uint32_t again = 0;
    CHECK(f.vm->bo_new(kPage, 0, again, iova2) == kOk && iova2 == iova); /* range reusable after the reap */
    /* a deferred close whose unmap flush times out ends in quarantine */
    f.vm->submitted(6);
    CHECK(f.vm->bo_close(again, 5) == kOk);
    g_flush_fail_at = g_flushes + 1;
    CHECK(f.vm->reap(6) == 0 && f.vm->quarantined() == 1);
    f.vm->destroy();
    CHECK(mem_live() == 0 && tables_live() == 0);
    std::printf("PASS deferred_close\n");
    return true;
}

/* As many buffers as a Metal client holds, freed and made again in mixed order: ranges never overlap, a hole is
 * reused first fit, and nothing is lost. */
bool thousands_of_buffers() {
    static_assert(kMaxBos >= 4096);
    Fixture f;
    struct Bo {
        uint32_t h;
        uint64_t iova, size;
    };
    std::vector<Bo> bos;
    auto add = [&](uint64_t pages) {
        Bo b{0, 0, pages * kPage};
        if (f.vm->bo_new(b.size, 0, b.h, b.iova) != kOk) return false;
        bos.push_back(b);
        return true;
    };
    for (uint32_t i = 0; i < kMaxBos; ++i) CHECK(add(1 + i % 3));
    for (uint32_t round = 0; round < 3; ++round) {
        for (size_t i = round; i < bos.size(); i += 2) { /* every second one goes */
            CHECK(f.vm->bo_free(bos[i].h, 0) == kOk);
            bos.erase(bos.begin() + long(i));
        }
        while (bos.size() < kMaxBos) CHECK(add(1 + (bos.size() + round) % 4));
        std::vector<Bo> s = bos;
        std::sort(s.begin(), s.end(), [](const Bo &a, const Bo &b) { return a.iova < b.iova; });
        for (size_t i = 1; i < s.size(); ++i) CHECK(s[i].iova >= s[i - 1].iova + s[i - 1].size + kPage);
        for (const Bo &b : bos) {
            BoInfo bi{};
            CHECK(f.vm->bo_info(b.h, bi) == kOk && bi.iova == b.iova && bi.size == b.size);
        }
    }
    CHECK(f.vm->live() == kMaxBos && mem_live() == int(kMaxBos));
    std::sort(bos.begin(), bos.end(), [](const Bo &a, const Bo &b) { return a.iova < b.iova; });
    const Bo hole = bos[bos.size() / 2];
    CHECK(f.vm->bo_free(hole.h, 0) == kOk);
    uint32_t h = 0;
    uint64_t iova = 0;
    CHECK(f.vm->bo_new(kPage, 0, h, iova) == kOk && iova <= hole.iova);
    f.vm->destroy();
    CHECK(tables_live() == 0 && mem_live() == 0);
    CHECK(f.vm->bo_new(kPage, 0, h, iova) != kOk || iova == kVaBase); /* an emptied space starts over */
    f.vm->destroy();
    std::printf("PASS thousands_of_buffers\n");
    return true;
}

/* A backing someone else made (a surface): mapped like our own, given back exactly once whatever happens. */
bool adopts_backings() {
    Fixture f;
    uint32_t h = 0;
    uint64_t iova = 0;
    BoInfo bi{};
    uint64_t cookie = mem_alloc(nullptr, 3 * kPage, true);
    CHECK(f.vm->bo_adopt(cookie, 3 * kPage - 100, kBoCpuCached, h, iova) == kOk); /* rounds up to pages */
    CHECK(f.vm->bo_info(h, bi) == kOk && bi.cookie == cookie && bi.size == 3 * kPage && bi.flags == kBoCpuCached);
    CHECK((f.desc(iova + 2 * kPage) & sm::kDescAddr) == g_mem[0].base + 2 * kPage);
    f.vm->submitted(4);
    CHECK(f.vm->bo_close(h, 3) == kOk && mem_live() == 1); /* the GPU may still use it */
    CHECK(f.vm->reap(4) == 1 && mem_live() == 0);
    /* refused: the backing goes back at once */
    cookie = mem_alloc(nullptr, kPage, true);
    CHECK(f.vm->bo_adopt(cookie, 0, 0, h, iova) == kInval && mem_live() == 0);
    cookie = mem_alloc(nullptr, kPage, true);
    CHECK(f.vm->bo_adopt(cookie, kMaxBoBytes + 1, 0, h, iova) == kInval && mem_live() == 0);
    CHECK(f.vm->bo_adopt(0, kPage, 0, h, iova) == kInval);
    /* memory that does not start on a page would expose its neighbour */
    cookie = mem_alloc(nullptr, kPage, true);
    g_mem.back().base += 0x40;
    CHECK(f.vm->bo_adopt(cookie, kPage, 0, h, iova) == kInval && mem_live() == 0 && f.vm->live() == 0);
    /* unwired memory has no address */
    cookie = mem_alloc(nullptr, kPage, true);
    g_mem.back().base = 0;
    CHECK(f.vm->bo_adopt(cookie, kPage, 0, h, iova) == kInval && mem_live() == 0);
    g_next_phys = kMemBase;
    for (uint32_t i = 0; i < kMaxBos; ++i) CHECK(f.vm->bo_new(kPage, 0, h, iova) == kOk);
    cookie = mem_alloc(nullptr, kPage, true);
    CHECK(f.vm->bo_adopt(cookie, kPage, 0, h, iova) == kNoSpc && mem_live() == int(kMaxBos));
    f.vm->destroy();
    CHECK(tables_live() == 0 && mem_live() == 0);
    std::printf("PASS adopts_backings\n");
    return true;
}

/* The same backing twice is one buffer: one handle and range, and the second reference goes back. */
bool adopts_a_backing_once() {
    Fixture f;
    uint32_t h = 0, h2 = 0, h3 = 0, own = 0;
    uint64_t iova = 0, iova2 = 0, iova3 = 0;
    CHECK(f.vm->bo_new(kPage, 0, own, iova) == kOk);
    const uint64_t cookie = mem_alloc(nullptr, 3 * kPage, true);
    CHECK(f.vm->bo_adopt(cookie, 3 * kPage, kBoCpuCached, h, iova) == kOk && g_frees == 0);
    CHECK(f.vm->bo_adopt(cookie, 3 * kPage - 100, kBoCpuCached, h2, iova2) == kOk);
    CHECK(h2 == h && iova2 == iova && f.vm->live() == 2 && g_frees == 1);
    /* not with another size or other flags */
    CHECK(f.vm->bo_adopt(cookie, kPage, kBoCpuCached, h2, iova2) == kInval && g_frees == 2);
    CHECK(f.vm->bo_adopt(cookie, 3 * kPage, 0, h2, iova2) == kInval && g_frees == 3);
    /* closed while the GPU may use it: the old handle is gone, so the backing becomes a new buffer */
    f.vm->submitted(4);
    CHECK(f.vm->bo_close(h, 3) == kOk);
    CHECK(f.vm->bo_adopt(cookie, 3 * kPage, kBoCpuCached, h3, iova3) == kOk && h3 != h && iova3 != iova);
    CHECK(f.vm->reap(4) == 1 && g_frees == 4 && f.vm->live() == 2);
    CHECK(f.vm->bo_close(h3, 4) == kOk && g_frees == 5);
    CHECK(f.vm->bo_adopt(cookie, 3 * kPage, kBoCpuCached, h, iova) == kOk && h != h3);
    f.vm->destroy();
    std::printf("PASS adopts_a_backing_once\n");
    return true;
}

} // namespace

int main() {
    const bool ok = maps_pages_and_guard() && scattered_backing() && rejects_bad_arguments() &&
                    stale_handles_and_reuse() && busy_until_fence() && resolves_indirect_buffers() &&
                    runs_out_cleanly() && flush_timeouts_quarantine() && deferred_close() &&
                    thousands_of_buffers() && adopts_backings() &&
                    adopts_a_backing_once();
    if (!ok) return 1;
    std::printf("PASS gpu_a690_vm\n");
    return 0;
}
