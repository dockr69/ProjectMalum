// SPDX-License-Identifier: MIT
/* gpu_a690_cs against Mesa: the reference IB is built from Mesa's generated register headers (gen_header.py
 * c-defines over a6xx.xml, a6xx_descriptors.xml, adreno_pm4.xml, a6xx_enums.xml, adreno_common.xml of the
 * pinned Mesa), following computerator's a6xx.cc for CHIP = A6XX with LPAC, and compared word for word. */

#define FD_NO_DEPRECATED_PACK
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>

#include <cstring>
static inline uint32_t fui(float f) { /* util/u_math.h, needed by the float register helpers */
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}
#include "adreno_common.xml.h"
#include "adreno_pm4.xml.h"
#include "a6xx_enums.xml.h"
#include "a7xx_enums.xml.h"
#include "a8xx_enums.xml.h"
#include "a6xx.xml.h"
#include "a6xx_descriptors.xml.h"

#include "gpu_a690_cs.hpp"
#include "gpu_ring.hpp"

using namespace ravyn;

namespace {

struct Ref {
    std::vector<uint32_t> v;
    void w(uint32_t x) { v.push_back(x); }
    void reg(uint32_t r, uint32_t x) {
        w(gpu_ring::pkt4(r, 1));
        w(x);
    }
    void reg64(uint32_t r, uint64_t x) {
        w(gpu_ring::pkt4(r, 2));
        w(uint32_t(x));
        w(uint32_t(x >> 32));
    }
    void consts(uint32_t base, const uint32_t *d, uint32_t n) {
        const uint32_t vec4s = (n + 3) / 4;
        w(gpu_ring::pkt7(CP_LOAD_STATE6_FRAG, 3 + vec4s * 4));
        w(CP_LOAD_STATE6_0_DST_OFF(base) | CP_LOAD_STATE6_0_STATE_TYPE(ST6_CONSTANTS) |
          CP_LOAD_STATE6_0_STATE_SRC(SS6_DIRECT) | CP_LOAD_STATE6_0_STATE_BLOCK(SB6_CS_SHADER) |
          CP_LOAD_STATE6_0_NUM_UNIT(vec4s));
        w(0);
        w(0);
        for (uint32_t i = 0; i < vec4s * 4; ++i) w(i < n ? d[i] : 0);
    }
};

/* FD690 raw_magic_regs from freedreno_devices.py, by Mesa's register names */
const uint32_t kMagicRef[][2] = {
    {REG_A6XX_SP_UNKNOWN_AAF2, 0x00c00000}, {REG_A6XX_PC_MODE_CNTL, 0x1f},
    {REG_A6XX_PC_POWER_CNTL, 7},            {REG_A6XX_VFD_POWER_CNTL, 7},
    {REG_A6XX_TPL1_DBG_ECO_CNTL, 0x04c00000}, {REG_A6XX_GRAS_DBG_ECO_CNTL, 0},
    {REG_A6XX_SP_CHICKEN_BITS, 0x00001400}, {REG_A6XX_SP_DBG_ECO_CNTL, 0x1200000},
    {REG_A6XX_HLSQ_DBG_ECO_CNTL, 0},        {REG_A6XX_VPC_DBG_ECO_CNTL, 0x2000400},
    {REG_A6XX_UCHE_UNKNOWN_0E12, 0x1},      {REG_A6XX_RB_RBP_CNTL, 0x0},
    {REG_A6XX_RB_DBG_ECO_CNTL, 0x100000},
};

std::vector<uint32_t> reference(const a690cs::Program &p, const a690cs::Dispatch &d) {
    Ref o;
    const a6xx_threadsize thr = p.double_threadsize ? THREAD128 : THREAD64;
    const a6xx_const_ram_mode mode = p.constlen > 256   ? CONSTLEN_512
                                     : p.constlen > 192 ? CONSTLEN_256
                                     : p.constlen > 128 ? CONSTLEN_192
                                                        : CONSTLEN_128;
    const int s = (int(p.shared_size) - 1) / 1024;
    const uint32_t shared = uint32_t(s > 1 ? s : 1);
    const uint32_t bs = (p.branchstack < 64 ? p.branchstack : 64);

    o.reg(REG_A6XX_SP_PERFCTR_SHADER_MASK, A6XX_SP_PERFCTR_SHADER_MASK_CS);
    o.reg(REG_A6XX_SP_NC_MODE_CNTL_2, 0);
    for (const auto &m : kMagicRef) o.reg(m[0], m[1]);

    o.reg(REG_A6XX_SP_MODE_CNTL, A6XX_SP_MODE_CNTL_CONSTANT_DEMOTION_ENABLE | A6XX_SP_MODE_CNTL_ISAMMODE(ISAMMODE_GL));
    o.reg(REG_A6XX_SP_UPDATE_CNTL, A6XX_SP_UPDATE_CNTL_VS_STATE | A6XX_SP_UPDATE_CNTL_HS_STATE |
                                       A6XX_SP_UPDATE_CNTL_DS_STATE | A6XX_SP_UPDATE_CNTL_GS_STATE |
                                       A6XX_SP_UPDATE_CNTL_FS_STATE | A6XX_SP_UPDATE_CNTL_CS_STATE |
                                       A6XX_SP_UPDATE_CNTL_GFX_UAV);
    o.reg(REG_A6XX_SP_CS_CONST_CONFIG,
          A6XX_SP_CS_CONST_CONFIG_CONSTLEN((p.constlen + 3) & ~3u) | A6XX_SP_CS_CONST_CONFIG_ENABLED);
    o.reg(REG_A6XX_SP_CS_CONFIG, A6XX_SP_CS_CONFIG_ENABLED | A6XX_SP_CS_CONFIG_NTEX(0) | A6XX_SP_CS_CONFIG_NSAMP(0) |
                                     A6XX_SP_CS_CONFIG_NUAV(p.num_uavs));
    o.reg(REG_A6XX_SP_CS_INSTR_SIZE, p.instrlen);
    o.reg(REG_A6XX_SP_CS_CNTL_0, A6XX_SP_CS_CNTL_0_HALFREGFOOTPRINT(p.max_half_reg + 1) |
                                     A6XX_SP_CS_CNTL_0_FULLREGFOOTPRINT(p.max_reg + 1) |
                                     A6XX_SP_CS_CNTL_0_BRANCHSTACK((bs + 1) & ~1u) |
                                     A6XX_SP_CS_CNTL_0_THREADSIZE(thr) |
                                     (p.mergedregs ? A6XX_SP_CS_CNTL_0_MERGEDREGS : 0));
    o.reg(REG_A6XX_SP_CS_CNTL_1, A6XX_SP_CS_CNTL_1_SHARED_SIZE(shared) | A6XX_SP_CS_CNTL_1_CONSTANTRAMMODE(mode));
    o.reg(REG_A6XX_HLSQ_CS_CTRL_REG1,
          A6XX_HLSQ_CS_CTRL_REG1_SHARED_SIZE(shared) | A6XX_HLSQ_CS_CTRL_REG1_CONSTANTRAMMODE(mode));
    o.reg(REG_A6XX_SP_CS_CONST_CONFIG_0,
          A6XX_SP_CS_CONST_CONFIG_0_WGIDCONSTID(p.wg_id_regid) | A6XX_SP_CS_CONST_CONFIG_0_WGSIZECONSTID(0xfc) |
              A6XX_SP_CS_CONST_CONFIG_0_WGOFFSETCONSTID(0xfc) |
              A6XX_SP_CS_CONST_CONFIG_0_LOCALIDREGID(p.local_id_regid));
    o.reg(REG_A6XX_SP_CS_WGE_CNTL, A6XX_SP_CS_WGE_CNTL_LINEARLOCALIDREGID(0xfc) | A6XX_SP_CS_WGE_CNTL_THREADSIZE(thr));
    o.reg(REG_A6XX_SP_CS_WIE_CNTL_0,
          A6XX_SP_CS_WIE_CNTL_0_WGIDCONSTID(p.wg_id_regid) | A6XX_SP_CS_WIE_CNTL_0_WGSIZECONSTID(0xfc) |
              A6XX_SP_CS_WIE_CNTL_0_WGOFFSETCONSTID(0xfc) | A6XX_SP_CS_WIE_CNTL_0_LOCALIDREGID(p.local_id_regid));
    o.reg(REG_A6XX_SP_CS_WIE_CNTL_1,
          A6XX_SP_CS_WIE_CNTL_1_LINEARLOCALIDREGID(0xfc) | A6XX_SP_CS_WIE_CNTL_1_THREADSIZE(thr));
    o.reg64(REG_A6XX_SP_CS_BASE, d.shader_iova);
    o.reg(REG_A6XX_SP_CS_INSTR_SIZE, p.instrlen);

    o.w(gpu_ring::pkt7(CP_LOAD_STATE6_FRAG, 3));
    o.w(CP_LOAD_STATE6_0_STATE_TYPE(ST6_SHADER) | CP_LOAD_STATE6_0_STATE_SRC(SS6_INDIRECT) |
        CP_LOAD_STATE6_0_STATE_BLOCK(SB6_CS_SHADER) | CP_LOAD_STATE6_0_NUM_UNIT(p.instrlen < 127 ? p.instrlen : 127));
    o.w(uint32_t(d.shader_iova));
    o.w(uint32_t(d.shader_iova >> 32));

    uint32_t dims = 0;
    while (dims < 3 && d.grid[dims]) ++dims;
    const uint32_t g[3] = {d.grid[0], d.grid[1] ? d.grid[1] : 1, d.grid[2] ? d.grid[2] : 1};
    if (p.driver_params_size_vec4) {
        const uint32_t sub = p.double_threadsize ? 128 : 64;
        const uint32_t dp[16] = {g[0], g[1], g[2], dims, 0, 0, 0, sub, p.local_size[0], p.local_size[1],
                                 p.local_size[2], uint32_t(__builtin_ctz(sub)), 0, 0, 0, 0};
        uint32_t n = std::min<uint32_t>({p.driver_params_size_vec4 * 4, 16, (p.constlen - p.driver_params_vec4) * 4});
        o.consts(p.driver_params_vec4, dp, n);
    }
    if (p.imm_dwords)
        o.consts(p.imm_vec4, p.imm, std::min<uint32_t>(p.imm_dwords, (p.constlen - p.imm_vec4) * 4));

    for (uint32_t i = 0; i < p.num_ubo_ranges; ++i) { /* ir3_emit_user_consts -> fd6_emit_const_bo */
        const a690cs::UboRange &r = p.ubo[i];
        if (16 * p.constlen <= r.offset) continue;
        const uint32_t size = std::min(r.end - r.start, 16 * p.constlen - r.offset);
        const uint64_t src = d.ubo_iova[r.block] + r.start;
        o.w(gpu_ring::pkt7(CP_LOAD_STATE6_FRAG, 3));
        o.w(CP_LOAD_STATE6_0_DST_OFF(r.offset / 4 / 4) | CP_LOAD_STATE6_0_STATE_TYPE(ST6_CONSTANTS) |
            CP_LOAD_STATE6_0_STATE_SRC(SS6_INDIRECT) | CP_LOAD_STATE6_0_STATE_BLOCK(SB6_CS_SHADER) |
            CP_LOAD_STATE6_0_NUM_UNIT((size / 4 + 3) / 4));
        o.w(CP_LOAD_STATE6_1_EXT_SRC_ADDR(uint32_t(src)));
        o.w(CP_LOAD_STATE6_2_EXT_SRC_ADDR_HI(uint32_t(src >> 32)));
    }

    o.w(gpu_ring::pkt7(CP_LOAD_STATE6_FRAG, 3));
    o.w(CP_LOAD_STATE6_0_STATE_TYPE(ST6_UAV) | CP_LOAD_STATE6_0_STATE_SRC(SS6_INDIRECT) |
        CP_LOAD_STATE6_0_STATE_BLOCK(SB6_CS_SHADER) | CP_LOAD_STATE6_0_NUM_UNIT(p.num_uavs));
    o.w(uint32_t(d.desc_iova));
    o.w(uint32_t(d.desc_iova >> 32));
    o.reg64(REG_A6XX_SP_CS_UAV_BASE, d.desc_iova);
    o.reg(REG_A6XX_SP_CS_USIZE, p.num_uavs);

    o.w(gpu_ring::pkt7(CP_SET_MARKER, 1));
    o.w(A6XX_CP_SET_MARKER_0_MODE(RM6_COMPUTE));

    const uint16_t *l = p.local_size;
    o.reg(REG_A6XX_SP_CS_NDRANGE_0, A6XX_SP_CS_NDRANGE_0_KERNELDIM(dims) | A6XX_SP_CS_NDRANGE_0_LOCALSIZEX(l[0] - 1) |
                                        A6XX_SP_CS_NDRANGE_0_LOCALSIZEY(l[1] - 1) |
                                        A6XX_SP_CS_NDRANGE_0_LOCALSIZEZ(l[2] - 1));
    o.reg(REG_A6XX_SP_CS_NDRANGE_1, A6XX_SP_CS_NDRANGE_1_GLOBALSIZE_X(l[0] * g[0]));
    o.reg(REG_A6XX_SP_CS_NDRANGE_2, 0);
    o.reg(REG_A6XX_SP_CS_NDRANGE_3, A6XX_SP_CS_NDRANGE_3_GLOBALSIZE_Y(l[1] * g[1]));
    o.reg(REG_A6XX_SP_CS_NDRANGE_4, 0);
    o.reg(REG_A6XX_SP_CS_NDRANGE_5, A6XX_SP_CS_NDRANGE_5_GLOBALSIZE_Z(l[2] * g[2]));
    o.reg(REG_A6XX_SP_CS_NDRANGE_6, 0);
    o.reg(REG_A6XX_SP_CS_KERNEL_GROUP_X, 1);
    o.reg(REG_A6XX_SP_CS_KERNEL_GROUP_Y, 1);
    o.reg(REG_A6XX_SP_CS_KERNEL_GROUP_Z, 1);

    o.w(gpu_ring::pkt7(CP_EXEC_CS, 4));
    o.w(0);
    o.w(CP_EXEC_CS_1_NGROUPS_X(g[0]));
    o.w(CP_EXEC_CS_2_NGROUPS_Y(g[1]));
    o.w(CP_EXEC_CS_3_NGROUPS_Z(g[2]));
    o.w(gpu_ring::pkt7(CP_WAIT_FOR_IDLE, 0));
    return o.v;
}

int fails = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("  line %d: %s\n", __LINE__, #c);                                                              \
            ++fails;                                                                                                   \
        }                                                                                                              \
    } while (0)

void compare(const char *name, const a690cs::Program &p, const a690cs::Dispatch &d) {
    const std::vector<uint32_t> want = reference(p, d);
    std::vector<uint32_t> got(want.size() + 16, 0xdeadbeef);
    const size_t n = a690cs::emit_dispatch(got.data(), got.size(), p, d);
    const int before = fails;
    CHECK(n == want.size());
    for (size_t i = 0; i < want.size() && i < n; ++i)
        if (got[i] != want[i]) {
            std::printf("  word %zu: got 0x%08x, Mesa 0x%08x\n", i, got[i], want[i]);
            ++fails;
            break;
        }
    std::printf("%s %s (%zu dwords)\n", fails == before ? "PASS" : "FAIL", name, n);
}

} // namespace

int main() {
    static const uint32_t code[64] = {};
    static const uint32_t imm[6] = {0x3fffffff, 3, 5, 7, 11, 13};
    a690cs::Program iota{code, 32, 1, 8, 0, -1, 0, false, true, 0, 192, {16, 1, 1}, 0, 0, 0, 4, 4, imm, 2, 1, 0, {}};
    const a690cs::Dispatch d{0x1000110000000ull, 0x1000120000040ull, {4, 1, 1}, {}};
    compare("iota_shape", iota, d);

    a690cs::Program wide = iota;
    wide.code_dwords = 64;
    wide.instrlen = 2;
    wide.constlen = 200; /* CONSTLEN_256 */
    wide.max_reg = 9;
    wide.max_half_reg = 3;
    wide.branchstack = 3;
    wide.double_threadsize = true;
    wide.mergedregs = false;
    wide.local_size[0] = 8;
    wide.local_size[1] = 4;
    wide.local_size[2] = 2;
    wide.shared_size = 3000;
    wide.driver_params_vec4 = 4;
    wide.imm_vec4 = 8;
    wide.imm_dwords = 6;
    wide.num_uavs = 3;
    compare("wide_program", wide, a690cs::Dispatch{d.shader_iova, d.desc_iova, {3, 2, 0}, {}});

    a690cs::Program ubo = iota; /* saxpy's shape: alpha in UBO 2's first 16 bytes, pushed to c4 */
    ubo.constlen = 12;
    ubo.imm_vec4 = 8;
    ubo.num_uavs = 2;
    ubo.num_ubo_ranges = 2;
    ubo.ubo[0] = {0, 64, 0, 64};
    ubo.ubo[1] = {1, 160, 32, 96}; /* runs past constlen (192 bytes): cut to 32 */
    a690cs::Dispatch du = d;
    du.ubo_iova[0] = 0x1000130000000ull;
    du.ubo_iova[1] = 0x1000130000100ull;
    compare("ubo_ranges", ubo, du);

    a690cs::Program cut = iota;
    cut.constlen = 5; /* driver params c0-c3 whole, immediates at c4 cut to one vec4 */
    cut.imm_dwords = 6;
    compare("constants_cut_at_constlen", cut, a690cs::Dispatch{d.shader_iova, d.desc_iova, {2, 0, 0}, {}});

    const int before = fails;
    /* descriptor: Mesa's fields for a linear R32_UINT buffer, unaligned start */
    uint32_t desc[16];
    const uint64_t iova = 0x1000120000044ull;
    CHECK(a690cs::uav_descriptor(desc, iova, 70000 * 4) == a690cs::kOk);
    CHECK(desc[0] == (A6XX_TEX_MEMOBJ_0_TILE_MODE(TILE6_LINEAR) | A6XX_TEX_MEMOBJ_0_SWAP(WZYX) |
                      A6XX_TEX_MEMOBJ_0_FMT(FMT6_32_UINT) | A6XX_TEX_MEMOBJ_0_MIPLVLS(0) |
                      A6XX_TEX_MEMOBJ_0_SWIZ_X(A6XX_TEX_X) | A6XX_TEX_MEMOBJ_0_SWIZ_Y(A6XX_TEX_Y) |
                      A6XX_TEX_MEMOBJ_0_SWIZ_Z(A6XX_TEX_Z) | A6XX_TEX_MEMOBJ_0_SWIZ_W(A6XX_TEX_W)));
    CHECK(desc[1] == (A6XX_TEX_MEMOBJ_1_WIDTH(70000 & 0x7fff) | A6XX_TEX_MEMOBJ_1_HEIGHT(70000 >> 15)));
    CHECK(desc[2] == (A6XX_TEX_MEMOBJ_2_STRUCTSIZETEXELS(1) | A6XX_TEX_MEMOBJ_2_STARTOFFSETTEXELS(1) |
                      A6XX_TEX_MEMOBJ_2_TYPE(A6XX_TEX_BUFFER)));
    CHECK(desc[3] == 0 && desc[4] == 0x20000040u && desc[5] == 0x10001u);
    for (int i = 6; i < 16; ++i) CHECK(desc[i] == 0);
    std::printf("%s descriptor\n", fails == before ? "PASS" : "FAIL");
    return fails ? 1 : 0;
}
