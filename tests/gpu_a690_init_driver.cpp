// Host checks for malum-kext/gpu_a690_init.{hpp,cpp}: the A690 hw_init sequence and CP protect table.
#include "gpu_a690_init.hpp"
#include <cstdio>
#include <initializer_list>

using namespace ravyn::a690;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

static const RegWrite *find(const RegWrite *w, size_t n, Win win, uint32_t word, size_t from = 0) {
    for (size_t i = from; i < n; ++i)
        if (w[i].win == win && w[i].word == word) return &w[i];
    return nullptr;
}

int main() {
    RegWrite w[kHwInitWrites + 8];
    CHECK(hw_init_sequence(w, kHwInitWrites - 1) == 0); /* too small: nothing */
    const size_t n = hw_init_sequence(w, sizeof(w) / sizeof(w[0]));
    CHECK(n == kHwInitWrites);

    /* GBIF halt released first, interrupts left masked last (polled bring-up). */
    CHECK(w[0].win == Win::Gpu && w[0].word == 0x3c45 && w[0].value == 0);
    CHECK(w[1].word == 0x0016 && w[1].value == 0);
    CHECK(w[n - 1].word == 0x0038 && w[n - 1].value == 0);

    /* UCHE trap at the top of the kernel (TTBR1, bit 48) half, as Linux a6xx_hw_init writes it for every non-a7xx
     * A6xx (adreno_gpu->uche_trap_base = 0x1fffffffff000, also Turnip's default without MSM_PARAM_UCHE_TRAP_BASE):
     * a trap at the top of the user half would cut UCHE off from the whole kernel half. 64-bit pairs lo, hi. */
    auto wr64 = [&](uint32_t word) {
        const RegWrite *lo = find(w, n, Win::Gpu, word), *hi = find(w, n, Win::Gpu, word + 1);
        return lo && hi ? uint64_t(hi->value) << 32 | lo->value : 0;
    };
    CHECK(wr64(0x0e09) == 0x0001fffffffff000ull); /* UCHE_TRAP_BASE */
    CHECK(wr64(0x0e07) == 0x0001fffffffff000ull); /* UCHE_WRITE_THRU_BASE */
    CHECK(wr64(0x0e05) == 0x0001ffffffffffc0ull); /* UCHE_WRITE_RANGE_MAX = trap base + 0xfc0 */

    /* The zap-less SECVID_TRUST_CNTL fallback is a separate, gated decision, never part of hw_init. */
    CHECK(!find(w, n, Win::Gpu, kRbbmSecvidTrustCntl));

    /* Protection: CNTL 0xb (bits 0, 1, 3), then 35 entries in slots 0x850.. and the last in slot 47. */
    const RegWrite *cntl = find(w, n, Win::Gpu, kCpProtectCntl);
    CHECK(cntl && cntl->value == 0xbu);
    const size_t p = static_cast<size_t>(cntl - w) + 1;
    for (size_t i = 0; i < 35; ++i) {
        CHECK(w[p + i].win == Win::Gpu && w[p + i].value == kProtect[i]);
        CHECK(w[p + i].word == (i < 34 ? 0x0850u + i : 0x087fu));
    }
    for (size_t i = 1; i < 35; ++i) CHECK(decode_protect(kProtect[i]).base > decode_protect(kProtect[i - 1]).base);
    /* Upstream-decoded facts (audit 1.6): first span read-only 0x0..0x4ff; slot 32 no-access 0xf000+0xbff;
     * slot 33 read-only 0xfc00+0x1fff; the last no-access from 0x11c00 on. */
    CHECK(decode_protect(kProtect[0]).base == 0 && decode_protect(kProtect[0]).len == 0x4ff &&
          !decode_protect(kProtect[0]).no_read);
    CHECK(decode_protect(kProtect[32]).base == 0xf000 && decode_protect(kProtect[32]).len == 0xbff &&
          decode_protect(kProtect[32]).no_read);
    CHECK(decode_protect(kProtect[33]).base == 0xfc00 && decode_protect(kProtect[33]).len == 0x1fff &&
          !decode_protect(kProtect[33]).no_read);
    CHECK(decode_protect(kProtect[34]).base == 0x11c00 && decode_protect(kProtect[34]).len == 0 &&
          decode_protect(kProtect[34]).no_read);

    /* GMU writes stay in the GMU window; byte offsets are window-relative. */
    for (size_t i = 0; i < n; ++i) {
        if (w[i].win != Win::Gmu) {
            CHECK(w[i].word < kGmuWindowWord && byte_offset(w[i]) == w[i].word * 4u);
            continue;
        }
        CHECK(w[i].word >= kGmuWindowWord && w[i].word < 0x24000u);
        CHECK(byte_offset(w[i]) == (w[i].word - kGmuWindowWord) * 4u);
    }
    const RegWrite *cgc = find(w, n, Win::Gmu, 0x23b09);
    CHECK(cgc && cgc->value == 0x00020200 && byte_offset(*cgc) == 0x24c24u); /* upstream gmu_cgc_mode */

    /* SPTPRAC clock control: off before the clock gating table, on after it. */
    const RegWrite *off = find(w, n, Win::Gmu, 0x1a880);
    CHECK(off && off->value == 0);
    const RegWrite *on = find(w, n, Win::Gmu, 0x1a880, static_cast<size_t>(off - w) + 1);
    CHECK(on && on->value == 1 && find(w, n, Win::Gpu, 0x00b0) > off && find(w, n, Win::Gpu, 0x00b0) < on);

    /* 64-bit registers: low then high word. */
    const RegWrite *max = find(w, n, Win::Gpu, 0x0e05);
    CHECK(max && max->value == 0xffffffc0u && max[1].word == 0x0e06 && max[1].value == 0x0001ffffu);

    /* Spot values the audit confirmed against upstream: prim_fifo_threshold, CP_CHICKEN_DBG, APRIV. */
    CHECK(find(w, n, Win::Gpu, 0x9e00)->value == 0x00800200u);
    CHECK(find(w, n, Win::Gpu, 0x0841)->value == 0x00028801u);
    CHECK(find(w, n, Win::Gpu, 0x0844)->value == 0x0000006eu);

    /* Every address-mode register set to 1 (64-bit addressing). */
    for (uint32_t r : {0x0842u, 0x0c01u, 0x8601u, 0x8e05u, 0x9e01u, 0xbe05u, 0xa601u, 0x9601u, 0x0e00u, 0xae01u,
                       0xb601u, 0xf810u})
        CHECK(find(w, n, Win::Gpu, r) && find(w, n, Win::Gpu, r)->value == 1u);

    /* Pin the whole sequence (order, windows, words, values) against accidental edits. */
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i)
        for (uint32_t x : {static_cast<uint32_t>(w[i].win), w[i].word, w[i].value})
            for (int b = 0; b < 4; ++b) h = (h ^ ((x >> (8 * b)) & 0xffu)) * 16777619u;
    std::printf("fnv 0x%08x\n", h);
    CHECK(h == FNV_PIN);
    std::puts("gpu_a690_init PASS");
    return 0;
}
