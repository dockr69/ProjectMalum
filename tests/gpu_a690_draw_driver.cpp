// SPDX-License-Identifier: MIT
/* gpu_a690_draw without Mesa: invalid input and short buffers give 0, never a partial IB; the IB ends with the
 * draw, the CCU flush to flush_iova and a wait for idle. */

#include <cstdint>
#include <cstdio>
#include <vector>

#include "gpu_a690_draw.hpp"
#include "gpu_green_fs.inc"
#include "gpu_rect_vs.inc"
#include "gpu_ring.hpp"

using namespace ravyn;

namespace {

int fails = 0;

void check(bool ok, const char *what) {
    if (!ok) {
        std::printf("FAIL %s\n", what);
        ++fails;
    }
}

a690draw::Draw base() {
    a690draw::Draw d{};
    d.vs_iova = 0x8010500000ull;
    d.fs_iova = 0x8010510000ull;
    d.rt = {0x8010540000ull, 32, 32, 128};
    d.flush_iova = 0x8010541000ull;
    d.flush_value = 4;
    return d;
}

size_t emit(const a690draw::Shader &vs, const a690draw::Shader &fs, const a690draw::Draw &d, size_t cap = 1024) {
    std::vector<uint32_t> ib(cap);
    return a690draw::emit_draw(ib.data(), cap, vs, fs, d);
}

} // namespace

int main() {
    const a690draw::Shader &vs = gpu_rect_vs::kShader, &fs = gpu_green_fs::kShader;
    std::vector<uint32_t> ib(1024, 0);
    const size_t n = a690draw::emit_draw(ib.data(), ib.size(), vs, fs, base());
    check(n > 16, "emits an IB");
    /* tail: draw (4), event with timestamp (5), wait for idle (1) */
    check(n > 10 && ib[n - 10] == gpu_ring::pkt7(56, 3) && ib[n - 8] == 1 && ib[n - 7] == 2, "two-vertex draw");
    check(n > 10 && ib[n - 6] == gpu_ring::pkt7(70, 4) && ib[n - 5] == 29 && ib[n - 4] == 0x10541000u &&
              ib[n - 3] == 0x80 && ib[n - 2] == 4,
          "CCU flush timestamp");
    check(n > 10 && ib[n - 1] == gpu_ring::pkt7(0x26, 0), "ends idle");

    check(a690draw::emit_draw(nullptr, 1024, vs, fs, base()) == 0, "null buffer");
    check(emit(vs, fs, base(), n) == n, "exact fit");
    check(emit(vs, fs, base(), n - 1) == 0, "one dword short");

    a690draw::Draw d = base();
    d.vs_iova += 64;
    check(emit(vs, fs, d) == 0, "unaligned VS");
    d = base();
    d.fs_iova = 0;
    check(emit(vs, fs, d) == 0, "no FS");
    d = base();
    d.rt.iova += 32;
    check(emit(vs, fs, d) == 0, "unaligned target");
    d = base();
    d.rt.pitch = 64;
    check(emit(vs, fs, d) == 0, "pitch below width");
    d = base();
    d.rt.pitch = 130;
    check(emit(vs, fs, d) == 0, "pitch not a 64-byte multiple");
    d = base();
    d.rt.width = 0;
    check(emit(vs, fs, d) == 0, "empty target");
    d = base();
    d.rt.height = a690draw::kMaxTargetDim + 1;
    check(emit(vs, fs, d) == 0, "target too tall");
    d = base();
    d.flush_iova = 0x8010541004ull;
    check(emit(vs, fs, d) == 0, "unaligned flush");

    a690draw::Shader v = vs;
    v.in_regid = a690draw::kInvalidReg;
    check(emit(v, fs, base()) == 0, "VS without vertex id");
    v = vs;
    v.out_regid = a690draw::kInvalidReg;
    check(emit(v, fs, base()) == 0, "VS without position");
    v = vs;
    v.constlen = 0;
    check(emit(v, fs, base()) == 0, "VS immediates without constants");
    v = vs;
    v.instrlen = 2;
    check(emit(v, fs, base()) == 0, "instrlen beyond the code");
    v = vs;
    v.max_reg = 64;
    check(emit(v, fs, base()) == 0, "register footprint");
    a690draw::Shader f = fs;
    f.in_regid = 0;
    check(emit(vs, f, base()) == 0, "FS inputs");
    f = fs;
    f.out_regid = a690draw::kInvalidReg;
    check(emit(vs, f, base()) == 0, "FS without color");
    f = fs;
    f.code = nullptr;
    check(emit(vs, f, base()) == 0, "FS without code");

    if (fails) return 1;
    std::printf("PASS gpu_a690_draw\n");
    return 0;
}
