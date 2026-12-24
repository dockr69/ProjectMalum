// SPDX-License-Identifier: MIT
/* Host test: nvme_core.cpp knows whether the controller stopped. A controller that does not clear CSTS.RDY
 * after CC.EN=0 may still write to the buffers it was given, so those are neither freed nor handed back. It
 * compiles the driver's own reset, recovery and submit functions (cut out by test_nvme_core_stop.py). */

#include <cstddef>
#include <cstdint>
#include <cstdio>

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

/* The controller. stuck: CSTS.RDY stays set after CC.EN=0. dead_enable: it stops but does not come back. */
struct Model {
    bool stuck = false, dead_enable = false, command_times_out = false, command_fails = false;
    uint32_t cc = 1u;
    int freed = 0;
} g_hw;

#include "nvme_core_stop_consts.inc"

struct MmioRegion {
    uint32_t rd32(uint32_t off) const {
        if (off != kRegCsts) return 0u;
        if (g_hw.cc & 1u) return g_hw.dead_enable ? 0u : 1u;
        return g_hw.stuck ? 1u : 0u;
    }
    void wr32(uint32_t off, uint32_t v) const {
        if (off == kRegCc) g_hw.cc = v;
    }
};

namespace platform {
void dsb_st() {}
template <typename P> bool wait_us_until(uint64_t, uint32_t, P &&done) {
    return done();
}
struct Region {
    uint64_t phys;
};
} // namespace platform

template <typename... A> void klog(const char *, A...) {}

struct QueuePair {
    platform::Region sq_dma, cq_dma;
};
struct NvmeDriver {
    bool online = true, needs_reset = false, may_write = false, buffer_held = false;
    MmioRegion bar0;
    QueuePair admin_q, io_q;
    uint64_t (*to_dma)(uint64_t) = [](uint64_t pa) { return pa; };
    const char *tag = "[TEST]";
    uint32_t timeout_ms = 500u, resets = 0u, io_errors = 0u;
    struct {
        bool online = true;
    } info;
};

#include "nvme_core_stop_types.inc"

/* The diagnostics after a reset may use the cached mapping only of a stopped controller, and before the rings
 * are written again. */
int g_reports_after_reset, g_rings_cleared;
void reset_queue_indices(QueuePair &) {
    ++g_rings_cleared;
}
bool submit_sync_cmd(NvmeDriver &d, QueuePair &q, NvmeSqe, uint64_t) {
    if (&q == &d.admin_q) return true;
    if (g_hw.command_times_out) d.needs_reset = true;
    return !g_hw.command_times_out && !g_hw.command_fails;
}
void report_after_reset(NvmeDriver &d) {
    ++g_reports_after_reset;
    CHECK((g_hw.cc & 1u) == 0u && d.may_write == g_hw.stuck);
    CHECK(g_rings_cleared == 0);
}
void cleanup_driver(NvmeDriver *) {
    ++g_hw.freed;
}

#include "nvme_core_stop.inc"

/* One I/O command. held: the buffer must stay where it is. */
void command(const char *name, Model hw, bool works, bool held, bool online) {
    g_case = name;
    g_hw = hw;
    NvmeDriver d{};
    g_rings_cleared = 0;
    CHECK(submit_io_cmd_locked(d, {}, 5000000u) == works);
    CHECK(d.buffer_held == held);
    CHECK(d.online == online);
    if (!online) {
        /* A request that waited for the lock: the drive never saw its buffer. */
        CHECK(!submit_io_cmd_locked(d, {}, 5000000u) && !d.buffer_held);
    }
}

void discard(const char *name, Model hw, int freed) {
    g_case = name;
    g_hw = hw;
    NvmeDriver d{};
    g_rings_cleared = 0;
    discard_driver(&d);
    CHECK(g_hw.freed == freed && (g_hw.cc & 1u) == 0u);
}

} // namespace

int main() {
    command("answered", {}, true, false, true);
    command("error answer", {.command_fails = true}, false, false, true);
    command("timeout, reset works", {.command_times_out = true}, false, false, true);
    command("timeout, stops but stays dead", {.dead_enable = true, .command_times_out = true}, false, false,
            false);
    command("timeout, does not stop", {.stuck = true, .command_times_out = true}, false, true, false);
    discard("failed start", {}, 1);
    discard("failed start, controller does not stop", {.stuck = true}, 0);
    CHECK(g_reports_after_reset > 0);
    if (g_failures) return 1;
    std::puts("nvme core stop: OK");
    return 0;
}
