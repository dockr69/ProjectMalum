// SPDX-License-Identifier: MIT
/* Host test: what nvme_core.cpp logs when a command is not answered as it should be (nvme_diag.hpp). The two
 * mappings of the rings are two arrays here, so that they can differ as stale cache lines would. */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "nvme_diag.hpp"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                             \
            ++g_failures;                                                                                    \
        }                                                                                                    \
    } while (0)

struct Sqe {
    uint8_t opc;
    uint8_t flags;
    uint16_t cid;
    uint64_t prp1, prp2;
    uint32_t cdw10, cdw11, cdw12;
};
struct Cqe {
    uint32_t dw0;
    uint16_t cid, status;
};
struct Region {
    void *uncached;
    void *cached;
    template <typename T> T *as() const { return static_cast<T *>(uncached); }
};
struct Queue {
    Region sq_dma, cq_dma;
    uint32_t depth;
    uint16_t qid, sq_tail, cq_head;
    uint8_t cq_phase;
};
struct Driver {
    const char *tag = "[T]";
    bool coherent_dma = false;
    Region prp_list_dma;
    struct {
        uint32_t sector_bytes = 512u;
    } info;
};

Sqe g_sq[4], g_sq_cached[4];
Cqe g_cq[4], g_cq_cached[4];
uint64_t g_prp[512], g_prp_cached[512];
std::vector<std::string> g_lines;
uint32_t g_slept;

auto log_line = [](const char *fmt, auto... args) {
    char line[256];
    std::snprintf(line, sizeof(line), fmt, args...);
    g_lines.emplace_back(line);
};
/* The cached mapping: every use of it, and every clean+invalidate, in order. A line read through it stays in
 * the cache, where the drive's coherent DMA would find it later: each one has to be dropped again. */
std::vector<std::string> g_alias;
const Region *g_rings[3];
std::string name(const Region &r) {
    return &r == g_rings[0] ? "sq" : &r == g_rings[1] ? "cq" : "prp";
}
auto cached = [](const Region &r) {
    g_alias.push_back("read " + name(r));
    return static_cast<const void *>(r.cached);
};
auto drop = [](const Region &r) { g_alias.push_back("drop " + name(r)); };

/* Every read through the cached mapping comes before the drop of its region, and all three are dropped. */
bool all_dropped() {
    bool sq = false, cq = false, prp = false;
    for (const auto &e : g_alias) {
        bool &dropped = e.ends_with("sq") ? sq : e.ends_with("cq") ? cq : prp;
        if (e.starts_with("drop"))
            dropped = true;
        else if (dropped)
            return false;
    }
    return sq && cq && prp;
}

bool logged(size_t i, const char *text) {
    const bool found = i < g_lines.size() && g_lines[i].find(text) != std::string::npos;
    if (!found) std::fprintf(stderr, "  line %zu: %s\n", i, i < g_lines.size() ? g_lines[i].c_str() : "(none)");
    return found;
}

/* Get Features at start: what is asked, and what is logged for the answers. */
void features() {
    static uint32_t data[1024];
    std::vector<uint32_t> asked;
    bool answers = true;
    auto submit = [&](const Sqe &cmd, uint32_t *dw0) {
        CHECK(cmd.opc == 0x0Au && cmd.prp1 == 0xD000u); /* Get Features, never Set */
        asked.push_back(cmd.cdw10);
        std::memset(data, 0, sizeof(data));
        if (cmd.cdw10 == 0x0Cu) {
            data[0] = (100u << 8) | (3u << 3); /* PS0: to state 3 after 100 ms */
            data[2] = (2000u << 8) | (4u << 3);
        }
        *dw0 = cmd.cdw10 == 0x0Cu ? 1u : 0u;
        return answers;
    };
    g_lines.clear();
    malum::nvme_diag::power_features<Sqe>("[T]", 0xD000u, data, submit, log_line);
    CHECK(asked.size() == 2u && asked[0] == 0x0Cu && asked[1] == 0x0Du);
    CHECK(g_lines.size() == 2u);
    CHECK(logged(0, "APST on, 2 transitions set, from state 0 to 3 after 100 ms"));
    CHECK(logged(1, "HMB off after our reset"));
    g_lines.clear();
    answers = false;
    malum::nvme_diag::power_features<Sqe>("[T]", 0xD000u, data, submit, log_line);
    CHECK(logged(0, "APST not read") && logged(1, "HMB not read"));
    g_lines.clear();
}

} // namespace

int main() {
    features();
    namespace diag = malum::nvme_diag;
    Driver d;
    d.prp_list_dma = {g_prp, g_prp_cached};
    Queue q{{g_sq, g_sq_cached}, {g_cq, g_cq_cached}, 4u, 1u, 0u, 2u, 1u};
    /* A 16 KiB read, issued in slot 3 (the tail has wrapped), with a PRP list. */
    const Sqe read{2u, 0u, 9u, 0x1000u, 0x2000u, 0x10u, 1u, 31u};
    g_sq[3] = g_sq_cached[3] = read;
    g_prp[0] = g_prp_cached[0] = 0x3000u;

    auto delay = [](uint32_t us) {
        g_slept += us;
        g_cq[2].status = 1u; /* arrives in the millisecond after the timeout */
        g_cq[2].cid = 9u;
    };
    g_rings[0] = &q.sq_dma;
    g_rings[1] = &q.cq_dma;
    g_rings[2] = &d.prp_list_dma;
    /* While the controller runs, only the uncached mapping is read: timeout() and answer() get no other. */
    diag::timeout<Cqe>(d, q, read, 5000u, 1u, log_line, delay);
    CHECK(g_slept == 1000u && g_lines.size() == 2u);
    CHECK(logged(0, "timeout q1 opc 0x02 cid 9 lba 4294967312 n 32 after 5000 ms: CSTS 0x1 sqt 0 cqh 2 ph 1"));
    CHECK(logged(1, "cqe st 0x0000 cid 0, 1 ms later st 0x0001 cid 9"));

    g_lines.clear();
    g_cq_cached[2] = {0u, 9u, 1u};
    diag::after_reset<Cqe, Sqe>(d, q, true, cached, drop, log_line);
    CHECK(g_lines.size() == 2u && logged(0, "after CC.EN=0: cqe posted (st 0x0001 cid 9), cached st 0x0001 cid 9"));
    CHECK(logged(1, "cached mapping: sqe same, prp list same"));
    CHECK(all_dropped());

    /* A ring that reads differently through the two mappings. */
    g_lines.clear();
    g_alias.clear();
    g_sq_cached[3].cid = 5u;
    g_prp_cached[1] = 1u; /* beyond what the command uses: 4 pages take 3 entries */
    g_prp_cached[2] = 1u;
    diag::after_reset<Cqe, Sqe>(d, q, true, cached, drop, log_line);
    CHECK(g_lines.size() == 2u && logged(1, "cached mapping: sqe DIFFERS, prp list DIFFERS"));
    CHECK(all_dropped());

    /* A controller that did not stop may still fetch: no line of the cached mapping is touched. */
    g_lines.clear();
    g_alias.clear();
    diag::after_reset<Cqe, Sqe>(d, q, false, cached, drop, log_line);
    CHECK(g_lines.size() == 1u && logged(0, "CC.EN=0 did not take: cqe posted (st 0x0001 cid 9)"));
    CHECK(g_alias.empty());

    /* Cacheable rings have one mapping: there is nothing to compare and nothing to drop. */
    g_lines.clear();
    g_alias.clear();
    d.coherent_dma = true;
    diag::after_reset<Cqe, Sqe>(d, q, true, cached, drop, log_line);
    CHECK(g_lines.size() == 1u && logged(0, "after CC.EN=0: cqe posted (st 0x0001 cid 9)"));
    CHECK(g_alias.empty() && g_lines[0].find("cached") == std::string::npos);
    d.coherent_dma = false;

    /* Another command's answer. */
    g_lines.clear();
    diag::answer(d, q, read, 5u, 0u, 1u, log_line);
    CHECK(g_lines.size() == 1u);
    CHECK(logged(0, "answer q1 opc 0x02 cid 9 lba 4294967312 n 32: got cid 5 status 0x0 CSTS 0x1"));

    /* An error status for the right command. An admin command has no block count. */
    g_lines.clear();
    Queue admin = q;
    admin.qid = 0u;
    const Sqe identify{6u, 0u, 2u, 0x1000u, 0u, 1u, 0u, 0u};
    diag::answer(d, admin, identify, 2u, 0x4002u, 1u, log_line);
    CHECK(g_lines.size() == 1u && logged(0, "q0 opc 0x06 cid 2 lba 1 n 0: got cid 2 status 0x4002 CSTS 0x1"));
    CHECK(g_alias.empty());

    if (g_failures) return 1;
    std::puts("nvme diagnostics: OK");
    return 0;
}
