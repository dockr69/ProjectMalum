// Host checks for malum-kext/gpu_smmu.{hpp,cpp} against a fake table pool, flush and barrier.
#include "gpu_smmu.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace malum::gpu_smmu;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

constexpr uint64_t kPoolBase = 0x80000000ull;
constexpr int kPool = 64;
alignas(4096) uint64_t g_tables[kPool][512];
bool g_used[kPool];
int g_alloc_left; /* < 0: unlimited */
int g_flush_rc;
int g_flush_fail_at; /* > 0: only that flush (1-based) times out */
int g_flushes;
int g_live;
std::vector<std::string> g_log;

uint64_t *alloc_table(void *, uint64_t *phys) {
    if (g_alloc_left == 0) return nullptr;
    if (g_alloc_left > 0) --g_alloc_left;
    for (int i = 0; i < kPool; ++i)
        if (!g_used[i]) {
            g_used[i] = true;
            std::memset(g_tables[i], 0, sizeof g_tables[i]);
            *phys = kPoolBase + uint64_t(i) * 0x1000;
            ++g_live;
            g_log.push_back("alloc " + std::to_string(i));
            return g_tables[i];
        }
    return nullptr;
}
void free_table(void *, uint64_t phys) {
    const int i = int((phys - kPoolBase) / 0x1000);
    g_used[i] = false;
    --g_live;
    g_log.push_back("free " + std::to_string(i));
}
uint64_t *table_va(void *, uint64_t phys) { return g_tables[(phys - kPoolBase) / 0x1000]; }
int flush(void *, int bank) {
    g_log.push_back("flush " + std::to_string(bank));
    if (g_flush_fail_at > 0) return ++g_flushes == g_flush_fail_at ? kTimeout : kOk;
    return g_flush_rc;
}
void barrier(void *) { g_log.push_back("barrier"); }

Env env() {
    std::memset(g_used, 0, sizeof g_used);
    g_alloc_left = -1;
    g_flush_rc = kOk;
    g_flush_fail_at = g_flushes = 0;
    g_live = 0;
    g_log.clear();
    return Env{nullptr, alloc_table, free_table, table_va, flush, barrier};
}

bool ranges() {
    CHECK(range_ok(kVaHalf, kPage, true) && !range_ok(kVaHalf - kPage, 2 * kPage, true));
    CHECK(range_ok(0, kPage, false) && !range_ok(kVaHalf - kPage, 2 * kPage, false));
    CHECK(!range_ok(kVaHalf, 0, true) && !range_ok(~0ull - kPage + 1, kPage, true));
    CHECK(range_ok(2 * kVaHalf - kPage, kPage, true) && !range_ok(2 * kVaHalf, kPage, true));
    CHECK(pt_index(kVaHalf | 0x0000008040201000ull, 0) == 1 && pt_index(0x8040201000ull, 1) == 1 &&
          pt_index(0x8040201000ull, 2) == 1 && pt_index(0x8040201000ull, 3) == 1);
    return true;
}

bool map_one_page() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk && r.phys == kPoolBase);
    const uint64_t iova = kVaHalf | 0x1234000ull;
    CHECK(map(e, r, 0, true, iova, 0x9abc000ull, kPage) == kOk);
    CHECK(lookup(e, r, iova) == (0x9abc000ull | kDescPage));
    CHECK(lookup(e, r, iova + kPage) == 0);
    CHECK(g_live == 4); /* root + levels 1..3 */
    const uint64_t l0 = g_tables[0][pt_index(iova, 0)];
    CHECK((l0 & 3) == kDescTable && (l0 & kDescAddr) >= kPoolBase);
    CHECK(g_log.back() == "flush 0" && g_log[g_log.size() - 2] == "barrier"); /* tables visible before flush */
    CHECK(map(e, r, 1, false, 0x60000000ull, 0x1000000ull, 2 * kPage) == kOk);
    CHECK(lookup(e, r, 0x60001000ull) == (0x1001000ull | kDescPagePriv) && g_log.back() == "flush 1");
    return true;
}

bool rejects_bad_input() {
    const Env e = env();
    Root r{};
    CHECK(map(e, r, 0, true, kVaHalf, 0, kPage) == kInval); /* no root */
    CHECK(root_new(e, r) == kOk);
    const int live = g_live;
    CHECK(map(e, r, 0, true, kVaHalf | 0x800, 0x1000, kPage) == kInval);
    CHECK(map(e, r, 0, true, kVaHalf, 0x1800, kPage) == kInval);
    CHECK(map(e, r, 0, true, kVaHalf, 0x1000, 0x800) == kInval);
    CHECK(map(e, r, 0, true, 0x1000, 0x1000, kPage) == kInval);              /* file half under kernel flag */
    CHECK(map(e, r, 0, false, kVaHalf - kPage, 0x1000, 2 * kPage) == kInval); /* crosses into the kernel half */
    CHECK(map(e, r, 2, true, kVaHalf, 0x1000, kPage) == kInval);
    CHECK(map(e, r, 0, true, kVaHalf, 1ull << 48, kPage) == kInval); /* phys beyond 48 bits */
    CHECK(g_live == live);
    return true;
}

bool exist_changes_nothing() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    CHECK(map(e, r, 0, true, kVaHalf | 0x3000, 0x5000, kPage) == kOk);
    CHECK(map(e, r, 0, true, kVaHalf | 0x1000, 0x7000, 4 * kPage) == kExist);
    CHECK(lookup(e, r, kVaHalf | 0x1000) == 0 && lookup(e, r, kVaHalf | 0x3000) == (0x5000 | kDescPage));
    return true;
}

bool nomem_undoes_partial_map() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    g_alloc_left = 3; /* levels 1..3 for the first 2 MB, none for the second */
    const uint64_t iova = kVaHalf | 0x1fe000ull;
    CHECK(map(e, r, 0, true, iova, 0x40000000ull, 4 * kPage) == kNoMem);
    for (uint64_t off = 0; off < 4 * kPage; off += kPage) CHECK(lookup(e, r, iova + off) == 0);
    CHECK(g_live == 3); /* the emptied level-3 table went back; root and levels 1, 2 stay */
    /* no table at all for the first page: nothing was mapped, nothing to undo */
    Root r2{};
    g_alloc_left = -1;
    CHECK(root_new(e, r2) == kOk);
    g_alloc_left = 0;
    CHECK(map(e, r2, 0, false, 0x100000000ull, 0x40000000ull, kPage) == kNoMem);
    CHECK(lookup(e, r2, 0x100000000ull) == 0);
    return true;
}

bool flush_timeout_undoes_map() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    g_flush_rc = kTimeout;
    CHECK(map(e, r, 0, true, kVaHalf, 0x2000, kPage) == kTimeout);
    CHECK(lookup(e, r, kVaHalf) == 0);
    CHECK(g_live == 4); /* the level-3 table is kept: the walker may still hold it */
    return true;
}

/* Security review: a TLB flush that times out must not be followed by freeing a table. */
bool unmap_timeout_frees_nothing() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    CHECK(map(e, r, 0, true, kVaHalf, 0x2000, kPage) == kOk);
    g_flush_rc = kTimeout;
    CHECK(unmap(e, r, 0, kVaHalf, kPage) == kTimeout);
    CHECK(g_live == 4 && lookup(e, r, kVaHalf) == 0);
    g_flush_rc = kOk;
    CHECK(map(e, r, 0, true, kVaHalf, 0x2000, kPage) == kOk);
    g_flush_fail_at = 2; /* the leaf flush passes, the one before freeing the table does not */
    CHECK(unmap(e, r, 0, kVaHalf, kPage) == kTimeout);
    CHECK(g_live == 4);
    for (const std::string &l : g_log) CHECK(l.rfind("free ", 0) != 0);
    CHECK(unmap(e, r, 0, kVaHalf, 0) == kInval);
    return true;
}

/* Security review: kernel-owned buffers can be mapped privileged and/or read-only. */
bool permissions() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    CHECK(map(e, r, 0, true, kVaHalf, 0x1000, kPage, kPermPriv) == kOk);
    CHECK(lookup(e, r, kVaHalf) == (0x1000 | kDescPagePriv));
    CHECK(map(e, r, 0, true, kVaHalf | 0x1000, 0x2000, kPage, kPermReadOnly) == kOk);
    CHECK(lookup(e, r, kVaHalf | 0x1000) == (0x2000 | kDescPage | kDescReadOnly));
    CHECK(map(e, r, 0, true, kVaHalf | 0x2000, 0x3000, kPage, kPermPriv | kPermReadOnly) == kOk);
    CHECK(lookup(e, r, kVaHalf | 0x2000) == (0x3000 | kDescPagePriv | kDescReadOnly));
    CHECK(map(e, r, 1, false, 0x60000000ull, 0x4000, kPage, kPermRw) == kOk); /* GMU: always privileged */
    CHECK(lookup(e, r, 0x60000000ull) == (0x4000 | kDescPagePriv));
    CHECK(map(e, r, 0, true, kVaHalf | 0x5000, 0x5000, kPage, 1u << 5) == kInval);
    CHECK(map(e, r, 0, false, 0x70000000ull, 0x6000, kPage, kPermCoherent) == kOk);
    CHECK(lookup(e, r, 0x70000000ull) == (0x6000 | 0xf47)); /* write-back, inner shareable */
    return true;
}

bool unmap_frees_empty_leaf_after_flush() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    const uint64_t iova = kVaHalf | 0x400000ull;
    CHECK(map(e, r, 0, true, iova, 0x2000, 2 * kPage) == kOk);
    unmap(e, r, 0, iova, kPage); /* partial: the table stays */
    CHECK(g_live == 4 && lookup(e, r, iova) == 0 && lookup(e, r, iova + kPage) == (0x3000 | kDescPage));
    g_log.clear();
    unmap(e, r, 0, iova + kPage, kPage);
    CHECK(g_live == 3);
    /* clear, barrier, flush; then unhook the table, barrier, flush, and only then free it */
    CHECK(g_log.size() == 5 && g_log[0] == "barrier" && g_log[1] == "flush 0" && g_log[2] == "barrier" &&
          g_log[3] == "flush 0" && g_log[4].rfind("free ", 0) == 0);
    CHECK(map(e, r, 0, true, iova, 0x8000, kPage) == kOk && g_live == 4); /* the slot is reusable */
    return true;
}

bool crossing_2m_uses_two_leaves() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    CHECK(map(e, r, 0, true, kVaHalf | 0x1ff000ull, 0x10000, 2 * kPage) == kOk);
    CHECK(g_live == 5);
    CHECK(lookup(e, r, kVaHalf | 0x200000ull) == (0x11000 | kDescPage));
    unmap(e, r, 0, kVaHalf | 0x1ff000ull, 2 * kPage);
    CHECK(g_live == 3);
    free_tree(e, r);
    CHECK(g_live == 0 && r.phys == 0);
    return true;
}

bool free_tree_frees_everything() {
    const Env e = env();
    Root r{};
    CHECK(root_new(e, r) == kOk);
    CHECK(map(e, r, 0, true, kVaHalf, 0x1000, kPage) == kOk);
    CHECK(map(e, r, 0, true, kVaHalf | (1ull << 39), 0x2000, kPage) == kOk); /* another level-0 slot */
    CHECK(g_live == 7);
    free_tree(e, r);
    CHECK(g_live == 0);
    return true;
}

bool bank_registers() {
    BankWrite w[kBankWrites];
    CHECK(bank_config(0, Walk::NonCacheable, 0x81000000ull, 0x82000000ull, w, kBankWrites - 1) == 0);
    CHECK(bank_config(2, Walk::NonCacheable, 0, 0, w, kBankWrites) == 0);
    CHECK(bank_config(1, Walk::Coherent, 0, 0, w, kBankWrites) == 0); /* no evidence for a coherent GMU walk */
    CHECK(bank_config(0, Walk::NonCacheable, 0x81000000ull, 0x82000000ull, w, kBankWrites) == kBankWrites);
    CHECK(!w[0].gr1 && w[0].off == 0x004 && w[0].value == 0x303); /* ACTLR first, as upstream */
    CHECK(w[1].gr1 && w[1].off == 0x800 && w[1].value == 1 && w[2].gr1 && w[2].off == 0 && w[2].value == 0x1f300);
    CHECK(w[4].off == 0x030 && w[4].value == 0x80100010u);
    CHECK(w[5].off == 0x020 && w[5].is64 && w[5].value == 0x81000000ull);
    CHECK(w[6].off == 0x028 && w[6].is64 && w[6].value == 0x82000000ull);
    CHECK(w[9].off == 0x000 && w[9].value == 0x1167); /* SCTLR (translation on) last */
    CHECK(bank_config(0, Walk::Coherent, 0x81000000ull, 0x82000000ull, w, kBankWrites) == kBankWrites);
    CHECK(w[4].value == 0xb5103510u);
    CHECK(bank_config(1, Walk::NonCacheable, 0x83000000ull, 0, w, kBankWrites) == kBankWrites);
    CHECK(w[1].off == 0x804 && w[2].off == 0x004 && w[4].value == 0x00800010u);
    CHECK(w[5].value == (0x83000000ull | 1ull << 48) && w[6].value == 1ull << 48); /* ASID 1, TTBR1 empty */
    return true;
}

struct Case {
    const char *name;
    bool (*fn)();
};
const Case kCases[] = {
    {"ranges", ranges},
    {"map_one_page", map_one_page},
    {"rejects_bad_input", rejects_bad_input},
    {"exist_changes_nothing", exist_changes_nothing},
    {"nomem_undoes_partial_map", nomem_undoes_partial_map},
    {"flush_timeout_undoes_map", flush_timeout_undoes_map},
    {"unmap_timeout_frees_nothing", unmap_timeout_frees_nothing},
    {"permissions", permissions},
    {"unmap_frees_empty_leaf_after_flush", unmap_frees_empty_leaf_after_flush},
    {"crossing_2m_uses_two_leaves", crossing_2m_uses_two_leaves},
    {"free_tree_frees_everything", free_tree_frees_everything},
    {"bank_registers", bank_registers},
};

} // namespace

int main(int argc, char **argv) {
    int failed = 0;
    for (const Case &c : kCases) {
        if (argc > 1 && std::strcmp(argv[1], c.name) != 0) continue;
        const bool ok = c.fn();
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", c.name);
        failed += !ok;
    }
    return failed;
}
