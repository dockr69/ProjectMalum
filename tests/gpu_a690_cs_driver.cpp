// SPDX-License-Identifier: MIT
/* gpu_a690_cs input checks and bounds, without Mesa (the word-for-word check is gpu_a690_cs_ref.cpp). */

#include <cstdint>
#include <cstdio>

#include "gpu_a690_cs.hpp"
#include "gpu_iota_cs.inc"

using namespace ravyn::a690cs;

namespace {

int fails = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("  line %d: %s\n", __LINE__, #c);                                                              \
            ++fails;                                                                                                   \
        }                                                                                                              \
    } while (0)

const Dispatch kD{0x1000110000000ull, 0x1000120000000ull, {4, 1, 1}, {}};
uint32_t ib[1024];

size_t emit(const Program &p, const Dispatch &d = kD, size_t cap = 1024) { return emit_dispatch(ib, cap, p, d); }

} // namespace

int main() {
    const Program &good = ravyn::gpu_iota::kProgram;
    const size_t n = emit(good);
    CHECK(n > 0 && n < 1024);
    CHECK(emit(good, kD, n) == n);     /* exactly fits */
    CHECK(emit(good, kD, n - 1) == 0); /* one short: nothing */
    CHECK(emit_dispatch(nullptr, 1024, good, kD) == 0);

    Program p = good;
    p.pvtmem_size = 16; /* private memory is not set up */
    CHECK(emit(p) == 0);
    p = good;
    p.num_uavs = 0;
    CHECK(emit(p) == 0);
    p.num_uavs = kMaxUavs + 1;
    CHECK(emit(p) == 0);
    p = good;
    p.local_size[0] = 0;
    CHECK(emit(p) == 0);
    p = good;
    p.local_size[0] = 64;
    p.local_size[1] = 32; /* 2048 invocations per group */
    CHECK(emit(p) == 0);
    p = good;
    p.instrlen = 2; /* longer than the code */
    CHECK(emit(p) == 0);
    p = good;
    p.imm_vec4 = good.constlen;
    CHECK(emit(p) == 0);
    p = good;
    p.max_reg = 64;
    CHECK(emit(p) == 0);

    Dispatch d = kD;
    d.shader_iova += 64; /* shader 128-byte aligned */
    CHECK(emit(good, d) == 0);
    d = kD;
    d.desc_iova += 32;
    CHECK(emit(good, d) == 0);
    d = kD;
    d.grid[0] = 0;
    CHECK(emit(good, d) == 0);

    uint32_t desc[kDescDwords];
    CHECK(uav_descriptor(desc, 0, 64) == kInval);
    CHECK(uav_descriptor(desc, 0x1002, 64) == kInval);
    CHECK(uav_descriptor(desc, 0x1000, 6) == kInval);
    CHECK(uav_descriptor(desc, 0x1000, 256) == kOk && desc[1] == 64);

    /* the iota program as air2ir3 reported it */
    CHECK(good.code_dwords == 32 && good.instrlen == 1 && good.constlen == 8 && good.num_uavs == 1);
    CHECK(good.local_size[0] == 16 && good.local_id_regid == 0 && good.wg_id_regid == 192);
    CHECK(good.imm_vec4 == 4 && good.imm_dwords == 2 && good.imm[1] == 3);
    std::printf("%s gpu_a690_cs\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
