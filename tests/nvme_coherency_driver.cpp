// SPDX-License-Identifier: MIT
/* Host test: before the disk is published, nvme_core shows that the drive reads what the CPU only wrote to its
 * caches, and goes back to uncached memory if it does not. It compiles the driver's own check and fallback
 * (cut out by test_nvme_coherency.py). Memory has two sides here: what the CPU sees, and DRAM, which a cache
 * clean updates. A drive that does not snoop reads DRAM. */

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

int g_failures = 0;
const char *g_case = "";

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s [%s]\n", __FILE__, __LINE__, #cond, g_case);                \
            ++g_failures;                                                                                    \
        }                                                                                                    \
    } while (0)

constexpr uint32_t kPrpPageSize = 4096u, kRam = 64u * 4096u;
constexpr uint8_t kIoRead = 2u;
alignas(4096) uint8_t g_cpu[kRam], g_dram[kRam];
uint32_t g_top;
int g_live, g_released_busy;

struct Model {
    bool sq_snooped = true, list_snooped = true, stuck = false, alloc_fails = false;
    int writes_seen = 1; /* what the check of the other direction returns */
    bool busy = false;   /* holds a command it has not answered */
} g_hw;

struct DmaRegion {
    uint8_t *va = nullptr;
    uint64_t phys = 0u;
    size_t size_bytes = 0u;
    bool alloc(size_t bytes, size_t, bool) {
        if (g_hw.alloc_fails) return false;
        va = g_cpu + g_top;
        phys = g_top + 4096u;
        size_bytes = bytes;
        g_top += static_cast<uint32_t>(bytes);
        ++g_live;
        return true;
    }
    void release() {
        if (!va) return;
        if (g_hw.busy) ++g_released_busy;
        va = nullptr;
        --g_live;
    }
    template <typename T> T *as() const { return reinterpret_cast<T *>(va); }
};

struct NvmeSqe {
    uint8_t opc;
    uint16_t cid;
    uint32_t nsid;
    uint64_t prp1, prp2;
    uint32_t cdw10, cdw11, cdw12;
};
struct QueuePair {
    DmaRegion sq_dma;
    uint16_t sq_tail = 3u;
};
struct NvmeDriver {
    bool online = true, coherent_dma = true, cache_maintenance = false, needs_reset = false;
    int lock = 0;
    const char *tag = "[T]";
    QueuePair io_q;
    DmaRegion prp_list_dma;
    struct {
        bool online = true;
        uint32_t sector_bytes = 512u, max_transfer_bytes = 128u * 1024u;
        uint64_t total_blocks = 1000u;
    } info;
    uint64_t to_dma(uint64_t pa) const { return pa; }
} g_drive;
NvmeDriver *g_nvme = &g_drive;
bool is_online() {
    return g_drive.online;
}

template <typename... A> void klog(const char *, A...) {}
void mem_zero(void *p, size_t n) {
    std::memset(p, 0, n);
}
void cpu_cache_clean_inv(void *va, size_t len) {
    const size_t at = static_cast<uint8_t *>(va) - g_cpu;
    std::memcpy(g_dram + at, g_cpu + at, len);
}
namespace platform {
struct ScopedIoLock {
    explicit ScopedIoLock(int &) {}
    ~ScopedIoLock() {}
};
} // namespace platform

uint8_t *view(uint64_t phys, bool snooped) {
    return (snooped ? g_cpu : g_dram) + (phys - 4096u);
}

/* The drive: fetches the SQ entry and the PRP list as it sees them, and reads into what they name. */
bool submit_sync_cmd(NvmeDriver &d, QueuePair &q, NvmeSqe cmd, uint64_t) {
    auto *slot = q.sq_dma.as<NvmeSqe>() + q.sq_tail;
    cmd.cid = 7u;
    *slot = cmd;
    NvmeSqe fetched;
    std::memcpy(&fetched, view(q.sq_dma.phys, g_hw.sq_snooped) + q.sq_tail * sizeof(NvmeSqe), sizeof(fetched));
    if (fetched.cid != cmd.cid) { /* a stale entry: no answer for this command */
        g_hw.busy = true;
        d.needs_reset = true;
        return false;
    }
    const auto *list = reinterpret_cast<const uint64_t *>(view(fetched.prp2, g_hw.list_snooped));
    std::memset(view(fetched.prp1, true), 0, 4096u);
    for (uint32_t i = 0; i + 1u < (fetched.cdw12 + 1u) * 512u / 4096u; ++i)
        std::memset(view(list[i], true), 0, 4096u);
    return true;
}
bool stop_controller(NvmeDriver &) {
    if (!g_hw.stuck) g_hw.busy = false;
    return !g_hw.stuck;
}
int g_enables;
bool alloc_memory(NvmeDriver &d) {
    return d.io_q.sq_dma.alloc(4096u, 4096u, d.coherent_dma) && d.prp_list_dma.alloc(4096u, 4096u, d.coherent_dma);
}
void release_memory(NvmeDriver &d) {
    d.io_q.sq_dma.release();
    d.prp_list_dma.release();
}
bool enable_controller_and_create_ioq(NvmeDriver &) {
    ++g_enables;
    return true;
}
int g_write_checks;
int device_writes_check(NvmeDriver &d) {
    ++g_write_checks;
    if (g_hw.writes_seen == 0) d.cache_maintenance = true; /* as the real one does */
    return d.coherent_dma ? g_hw.writes_seen : 1;
}

#include "nvme_coherency.inc"

/* published: the check lets the disk be published. coherent: with cacheable memory. */
void run(const char *name, Model hw, bool published, bool coherent) {
    g_case = name;
    g_hw = hw;
    g_top = 0u;
    g_live = g_released_busy = g_enables = g_write_checks = 0;
    std::memset(g_cpu, 0, sizeof(g_cpu));
    std::memset(g_dram, 0, sizeof(g_dram));
    g_drive = {};
    const bool alloc_fails = g_hw.alloc_fails;
    g_hw.alloc_fails = false;
    CHECK(alloc_memory(g_drive));
    g_hw.alloc_fails = alloc_fails;
    CHECK(check_dma_coherency() == published);
    CHECK(g_released_busy == 0);
    if (!published) return;
    CHECK(g_drive.coherent_dma == coherent && g_drive.cache_maintenance == !coherent);
    CHECK(g_enables == (coherent ? 0 : 1) && g_write_checks == (coherent ? 1 : 2));
    CHECK(g_live == 2); /* the rings and the list: the check's pages are gone */
}

} // namespace

int main() {
    run("coherent", {}, true, true);
    run("stale SQ entry", {.sq_snooped = false}, true, false);
    run("stale PRP list", {.list_snooped = false}, true, false);
    run("writes not seen", {.writes_seen = 0}, true, false);
    run("write check did not run", {.writes_seen = -1}, true, false);
    /* A drive that cannot be stopped keeps its memory, and the disk is not published. */
    run("stale SQ entry, not stopped", {.sq_snooped = false, .stuck = true}, false, false);
    CHECK(g_live == 3 && !g_drive.online);
    if (g_failures) return 1;
    std::puts("nvme coherency: OK");
    return 0;
}
