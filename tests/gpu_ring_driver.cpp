// Host checks for malum-kext/gpu_ring.{hpp,cpp}: PM4 packets, the ring and the submission streams.
#include "gpu_ring.hpp"
#include <cstdio>
#include <cstring>

using namespace malum::gpu_ring;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

uint32_t g_ring[kRingDwords];
volatile uint32_t g_rptr;

Ring fresh(uint32_t at = 0) {
    std::memset(g_ring, 0xcc, sizeof g_ring);
    g_rptr = 0;
    Ring r(g_ring, &g_rptr);
    r.reset();
    for (uint32_t i = 0; i < at; ++i) r.emit(0);
    g_rptr = at;
    return r;
}

bool packets() {
    for (uint32_t v = 0; v < 0x10000; ++v)
        if (((__builtin_popcount(v) + odd_parity(v)) & 1) != 1) CHECK(false);
    CHECK(odd_parity(0x80000000u) == 0 && odd_parity(0x80000001u) == 1);
    CHECK(pkt7(CP_ME_INIT, 8) == 0x70c80008u); /* popcount(8) odd: no count parity; 0x48 even: opcode parity */
    for (uint32_t op = 0; op < 0x80; ++op)
        for (uint32_t n = 0; n < 0x4000; n += 0x3f) {
            const uint32_t h = pkt7(op, n);
            CHECK((h >> 28) == 7 && (h & 0x7fff) == n && ((h >> 16) & 0x7f) == op);
            CHECK(((__builtin_popcount(n) + ((h >> 15) & 1)) & 1) == 1 &&
                  ((__builtin_popcount(op) + ((h >> 23) & 1)) & 1) == 1);
        }
    const uint32_t h4 = pkt4(CP_SCRATCH_2, 1);
    CHECK((h4 >> 28) == 4 && (h4 & 0x7f) == 1 && ((h4 >> 8) & 0x3ffff) == CP_SCRATCH_2);
    CHECK(((__builtin_popcount(CP_SCRATCH_2) + ((h4 >> 27) & 1)) & 1) == 1 && ((h4 >> 7) & 1) == 0);
    return true;
}

bool fences() {
    CHECK(fence_passed(5, 5) && fence_passed(6, 5) && !fence_passed(4, 5));
    CHECK(fence_passed(2, 0xfffffffeu) && !fence_passed(0xfffffffeu, 2)); /* across the wrap */
    return true;
}

bool ring_space_and_reserve() {
    Ring r = fresh();
    CHECK(r.space() == kRingDwords - 1 && r.idle());
    CHECK(r.reserve(kRingDwords) == kTooBig && r.reserve(kRingDwords - 1) == kOk);
    r.emit(1);
    CHECK(r.space() == kRingDwords - 2 && !r.idle());
    g_rptr = 1;
    CHECK(r.idle() && r.space() == kRingDwords - 1);
    g_rptr = kRingDwords; /* the GPU wrote nonsense */
    CHECK(r.space() == 0 && r.reserve(1) == kIo && !r.rptr_valid());
    return true;
}

bool me_init() {
    Ring r = fresh();
    CHECK(emit_me_init(r) == kOk && r.wptr() == kMeInitWords);
    CHECK(g_ring[0] == pkt7(CP_ME_INIT, 8) && g_ring[1] == 0x2f && g_ring[2] == 3 && g_ring[3] == 0x20000000);
    for (int i = 4; i < 9; ++i) CHECK(g_ring[i] == 0);
    return true;
}

bool submit_layout() {
    Ring r = fresh();
    const Ib ibs[2] = {{0x1000000100ull, 64}, {0x1000000200ull, 0xfffff}};
    const uint64_t fence = 0x1000004000ull;
    CHECK(emit_submit(r, ibs, 2, 77, fence, nullptr) == kOk);
    CHECK(r.wptr() == submit_words(2, false) && r.wptr() == 19);
    const uint32_t *w = g_ring;
    CHECK(w[0] == pkt7(CP_EVENT_WRITE, 1) && w[1] == 0x18 && w[3] == 0x19);
    CHECK(w[4] == pkt7(CP_INDIRECT_BUFFER, 3) && w[5] == 0x100 && w[6] == 0x10 && w[7] == 64);
    CHECK(w[8] == pkt7(CP_INDIRECT_BUFFER, 3) && w[11] == 0xfffff);
    CHECK(w[12] == pkt4(CP_SCRATCH_2, 1) && w[13] == 77);
    CHECK(w[14] == pkt7(CP_EVENT_WRITE, 4) && w[15] == (EV_IRQ | EV_CACHE_FLUSH_TS));
    CHECK(w[16] == 0x4000 && w[17] == 0x10 && w[18] == 77);
    return true;
}

bool submit_with_switch() {
    Ring r = fresh();
    const Ib ib{0x2000, 4};
    const VmSwitch sw{0x0000000d81234000ull, 0x1000000810ull, 9};
    CHECK(emit_submit(r, &ib, 1, 3, 0x1000000000ull, &sw) == kOk);
    CHECK(r.wptr() == submit_words(1, true) && r.wptr() == 41);
    const uint32_t *w = g_ring;
    CHECK(w[0] == pkt7(CP_SET_PROTECTED_MODE, 1) && w[1] == 0);
    /* the next client must not read the last one's counters: RBBM_PERFCTR_SRAM_INIT_CMD = 1 (a6xx_set_pagetable) */
    CHECK(w[2] == pkt4(0x050e, 1) && w[3] == 1);
    CHECK(w[4] == pkt7(CP_SMMU_TABLE_UPDATE, 4) && w[5] == 0x81234000u && w[6] == 0xdu && w[7] == 0 && w[8] == 0);
    CHECK(w[9] == pkt7(CP_MEM_WRITE, 5) && w[10] == 0x810 && w[11] == 0x10 && w[12] == 0x81234000u &&
          w[13] == 0xdu && w[14] == 9);
    CHECK(w[15] == pkt7(CP_EVENT_WRITE, 1) && w[16] == EV_CACHE_INVALIDATE);
    /* CP_WAIT_REG_MEM: WRITE_EQ on register RBBM_PERFCTR_SRAM_INIT_STATUS, ref 1, mask 1, no delay */
    CHECK(w[17] == pkt7(0x3c, 6) && w[18] == 3 && w[19] == 0x050f && w[20] == 0 && w[21] == 1 && w[22] == 1 &&
          w[23] == 0);
    CHECK(w[24] == pkt7(CP_SET_PROTECTED_MODE, 1) && w[25] == 1);
    CHECK(w[26] == pkt7(CP_EVENT_WRITE, 1) && w[27] == 0x18);
    /* bits 48 and up of the table address word are the ASID field: CP_SMMU_TABLE_UPDATE carries ASID 0 */
    r = fresh();
    const VmSwitch asid{0x0005000d81234000ull, 0x1000000810ull, 9};
    CHECK(emit_submit(r, &ib, 1, 3, 0x1000000000ull, &asid) == kOk && g_ring[6] == 0xdu);
    /* the switch counts toward the room needed: 20 words fit a plain submission, not a switching one */
    r = fresh(100);
    g_rptr = 121;
    CHECK(emit_submit(r, &ib, 1, 3, 0x1000000000ull, &sw) == kAgain && r.wptr() == 100);
    CHECK(emit_submit(r, &ib, 1, 3, 0x1000000000ull, nullptr) == kOk);
    return true;
}

bool submit_rejects_and_waits() {
    Ring r = fresh();
    Ib bad[1] = {{0, 4}};
    CHECK(emit_submit(r, bad, 1, 1, 0x1000, nullptr) == kInval);
    bad[0] = {0x1002, 4};
    CHECK(emit_submit(r, bad, 1, 1, 0x1000, nullptr) == kInval);
    bad[0] = {0x1000, 0};
    CHECK(emit_submit(r, bad, 1, 1, 0x1000, nullptr) == kInval);
    bad[0] = {0x1000, 0x100000};
    CHECK(emit_submit(r, bad, 1, 1, 0x1000, nullptr) == kInval);
    CHECK(emit_submit(r, nullptr, 1, 1, 0x1000, nullptr) == kInval);
    CHECK(emit_submit(r, nullptr, 0, 1, 0, nullptr) == kInval); /* no fence address */
    CHECK(emit_submit(r, nullptr, 0, 1, 0x1002, nullptr) == kInval);
    CHECK(r.wptr() == 0 && g_ring[0] == 0);
    CHECK(emit_submit(r, nullptr, 0, 1, 0x1000, nullptr) == kOk && r.wptr() == 11); /* fence only */
    r = fresh(100);
    g_rptr = 110; /* 9 words free: an 11-word submission must wait */
    CHECK(emit_submit(r, nullptr, 0, 1, 0x1000, nullptr) == kAgain && r.wptr() == 100 && g_ring[100] == 0);
    g_rptr = kRingDwords + 3;
    CHECK(emit_submit(r, nullptr, 0, 1, 0x1000, nullptr) == kIo);
    return true;
}

bool submit_wraps() {
    Ring r = fresh(kRingDwords - 5);
    CHECK(emit_submit(r, nullptr, 0, 42, 0x1000, nullptr) == kOk);
    CHECK(r.wptr() == 6 && g_ring[kRingDwords - 5] == pkt7(CP_EVENT_WRITE, 1) && g_ring[5] == 42);
    return true;
}

struct Case {
    const char *name;
    bool (*fn)();
};
const Case kCases[] = {
    {"packets", packets}, {"fences", fences}, {"ring_space_and_reserve", ring_space_and_reserve},
    {"me_init", me_init}, {"submit_layout", submit_layout}, {"submit_with_switch", submit_with_switch},
    {"submit_rejects_and_waits", submit_rejects_and_waits}, {"submit_wraps", submit_wraps},
};

} // namespace

int main() {
    int failed = 0;
    for (const Case &c : kCases) {
        const bool ok = c.fn();
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", c.name);
        failed += !ok;
    }
    return failed;
}
