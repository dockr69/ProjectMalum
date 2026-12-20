// SPDX-License-Identifier: MIT
/* A690 compute dispatch IB. The sequence follows Mesa's computerator (src/freedreno/computerator/a6xx.cc,
 * CHIP = A6XX with has_lpac): restore, program, shader preload, constants, UAVs, render mode, grid, CP_EXEC_CS.
 * Values from Mesa 8deb2050a62's a6xx.xml / a6xx_descriptors.xml / adreno_pm4.xml (A6XX variants). */

#include "gpu_a690_cs.hpp"

#include "gpu_ring.hpp"

namespace ravyn::a690cs {

namespace {

using gpu_ring::pkt4;
using gpu_ring::pkt7;

/* Registers (dword offsets, A6XX variants) */
constexpr uint32_t SP_PERFCTR_SHADER_MASK = 0xae0f, SP_NC_MODE_CNTL_2 = 0xae04, SP_MODE_CNTL = 0xab00,
                   SP_UPDATE_CNTL = 0xbb08, SP_CS_CONST_CONFIG = 0xb987, SP_CS_CONFIG = 0xa9bb,
                   SP_CS_INSTR_SIZE = 0xa9bc, SP_CS_CNTL_0 = 0xa9b0, SP_CS_CNTL_1 = 0xa9b1,
                   HLSQ_CS_CTRL_REG1 = 0xb9d0, SP_CS_CONST_CONFIG_0 = 0xb997, SP_CS_WGE_CNTL = 0xb998,
                   SP_CS_WIE_CNTL_0 = 0xa9c2, SP_CS_WIE_CNTL_1 = 0xa9c3, SP_CS_BASE = 0xa9b4,
                   SP_CS_UAV_BASE = 0xa9f2, SP_CS_USIZE = 0xaa00, SP_CS_NDRANGE_0 = 0xb990,
                   SP_CS_KERNEL_GROUP_X = 0xb999;

/* FD690 raw_magic_regs (freedreno_devices.py), in table order */
struct Magic {
    uint32_t reg, value;
};
constexpr Magic kMagic[] = {
    {0xaaf2, 0x00c00000}, /* SP_UNKNOWN_AAF2 */
    {0x9804, 0x1f},       /* PC_MODE_CNTL */
    {0x9805, 7},          /* PC_POWER_CNTL */
    {0xa0f8, 7},          /* VFD_POWER_CNTL */
    {0xb600, 0x04c00000}, /* TPL1_DBG_ECO_CNTL */
    {0x8600, 0},          /* GRAS_DBG_ECO_CNTL */
    {0xae03, 0x00001400}, /* SP_CHICKEN_BITS */
    {0xae00, 0x1200000},  /* SP_DBG_ECO_CNTL */
    {0xbe04, 0},          /* HLSQ_DBG_ECO_CNTL */
    {0x9600, 0x2000400},  /* VPC_DBG_ECO_CNTL */
    {0x0e12, 0x1},        /* UCHE_UNKNOWN_0E12 */
    {0x8e01, 0x0},        /* RB_RBP_CNTL */
    {0x8e04, 0x100000},   /* RB_DBG_ECO_CNTL */
};

/* PM4 opcodes and CP_LOAD_STATE6 fields */
constexpr uint32_t CP_WAIT_FOR_IDLE = 0x26, CP_EXEC_CS = 0x33, CP_LOAD_STATE6_FRAG = 0x34, CP_SET_MARKER = 0x65;
constexpr uint32_t ST6_SHADER = 0, ST6_CONSTANTS = 1, ST6_UAV = 3, SS6_DIRECT = 0, SS6_INDIRECT = 2,
                   SB6_CS_SHADER = 13, RM6_COMPUTE = 8;
constexpr uint32_t load_state6_0(uint32_t dst_off, uint32_t type, uint32_t src, uint32_t units) {
    return dst_off | type << 14 | src << 16 | SB6_CS_SHADER << 18 | units << 22;
}

constexpr uint32_t THREAD64 = 0, THREAD128 = 1, ISAMMODE_GL = 2;
constexpr uint32_t FMT6_32_UINT = 75, A6XX_TEX_BUFFER = 4;

/* Bounded writer: once it overflows every later write is dropped and ok() stays false. */
struct Writer {
    uint32_t *buf;
    size_t cap, n = 0;
    bool overflow = false;
    void w(uint32_t v) {
        if (n < cap) buf[n] = v;
        else overflow = true;
        ++n;
    }
    void reg(uint32_t r, uint32_t v) {
        w(pkt4(r, 1));
        w(v);
    }
    void reg64(uint32_t r, uint64_t v) {
        w(pkt4(r, 2));
        w(uint32_t(v));
        w(uint32_t(v >> 32));
    }
};

uint32_t const_ram_mode(uint32_t constlen) {
    return constlen > 256 ? 3 : constlen > 192 ? 2 : constlen > 128 ? 1 : 0;
}

/* CP_LOAD_STATE6 of `dwords` constants at vec4 `base`, zero-padded to whole vec4s. */
void load_consts(Writer &o, uint32_t base_vec4, const uint32_t *v, uint32_t dwords) {
    const uint32_t vec4s = (dwords + 3) / 4;
    o.w(pkt7(CP_LOAD_STATE6_FRAG, 3 + vec4s * 4));
    o.w(load_state6_0(base_vec4, ST6_CONSTANTS, SS6_DIRECT, vec4s));
    o.w(0);
    o.w(0);
    for (uint32_t i = 0; i < vec4s * 4; ++i) o.w(i < dwords ? v[i] : 0);
}

bool valid(const Program &p, const Dispatch &d) {
    if (!p.code || p.code_dwords == 0 || p.instrlen == 0 || p.instrlen * 32 > p.code_dwords + 31) return false;
    if (p.constlen == 0 || p.constlen > 512 || p.max_reg < 0 || p.max_reg > 63 || p.max_half_reg < -1 ||
        p.max_half_reg > 63)
        return false;
    if (p.pvtmem_size != 0 || p.num_uavs == 0 || p.num_uavs > kMaxUavs) return false;
    for (uint16_t l : p.local_size)
        if (l == 0 || l > 1024) return false;
    if (p.local_size[0] * p.local_size[1] * p.local_size[2] > 1024) return false;
    if (p.driver_params_size_vec4 && p.driver_params_vec4 >= p.constlen) return false;
    if (p.imm_dwords && (!p.imm || p.imm_vec4 >= p.constlen)) return false;
    if (d.shader_iova == 0 || (d.shader_iova & 127) || d.desc_iova == 0 || (d.desc_iova & 63)) return false;
    if (d.grid[0] == 0) return false;
    if (p.num_ubo_ranges > kMaxUboRanges) return false;
    for (uint32_t i = 0; i < p.num_ubo_ranges; ++i) {
        const UboRange &r = p.ubo[i];
        if (r.block >= kMaxUboRanges || ((r.offset | r.start | r.end) & 15) || r.end <= r.start) return false;
        if (d.ubo_iova[r.block] == 0 || (d.ubo_iova[r.block] & 15)) return false;
    }
    return true;
}

} // namespace

int uav_descriptor(uint32_t out[kDescDwords], uint64_t iova, uint32_t bytes) noexcept {
    if (iova == 0 || (iova & 3) || bytes < 4 || (bytes & 3)) return kInval;
    for (uint32_t i = 0; i < kDescDwords; ++i) out[i] = 0;
    const uint32_t elements = bytes / 4, texel_offset = uint32_t(iova & 0x3f) / 4;
    const uint64_t base = iova & ~0x3full;
    /* TILE6_LINEAR, swap WZYX, FMT6_32_UINT, swizzle X Y Z W */
    out[0] = FMT6_32_UINT << 22 | 0u << 4 | 1u << 7 | 2u << 10 | 3u << 13;
    out[1] = (elements & 0x7fff) | (elements >> 15) << 15;
    out[2] = 1u << 4 /* one texel per structure */ | texel_offset << 16 | A6XX_TEX_BUFFER << 29;
    out[4] = uint32_t(base);
    out[5] = uint32_t(base >> 32);
    return kOk;
}

size_t emit_dispatch(uint32_t *ib, size_t cap, const Program &p, const Dispatch &d) noexcept {
    if (!ib || !valid(p, d)) return 0;
    Writer o{ib, cap};
    const uint32_t thr = p.double_threadsize ? THREAD128 : THREAD64;
    const uint32_t mode = const_ram_mode(p.constlen);
    const uint32_t shared = p.shared_size > 1024 ? (p.shared_size - 1) / 1024 : 1;
    const uint32_t ids = (p.wg_id_regid & 0xff) | kInvalidReg << 8 | kInvalidReg << 16 | (p.local_id_regid & 0xff) << 24;

    /* restore */
    o.reg(SP_PERFCTR_SHADER_MASK, 1u << 5 /* CS */);
    o.reg(SP_NC_MODE_CNTL_2, 0);
    for (const Magic &m : kMagic) o.reg(m.reg, m.value);

    /* program */
    o.reg(SP_MODE_CNTL, 1u /* constant demotion */ | ISAMMODE_GL << 1);
    o.reg(SP_UPDATE_CNTL, 0x3fu /* vs hs ds gs fs cs state */ | 1u << 7 /* gfx uav */);
    o.reg(SP_CS_CONST_CONFIG, ((p.constlen + 3) / 4) /* CONSTLEN, shr 2 */ | 1u << 8 /* enabled */);
    o.reg(SP_CS_CONFIG, 1u << 8 /* enabled, no textures or samplers */ | p.num_uavs << 22);
    o.reg(SP_CS_INSTR_SIZE, p.instrlen);
    o.reg(SP_CS_CNTL_0, uint32_t(p.max_half_reg + 1) << 1 | uint32_t(p.max_reg + 1) << 7 |
                            branchstack_hw(p.branchstack) << 13 | thr << 20 | (p.mergedregs ? 1u << 31 : 0));
    o.reg(SP_CS_CNTL_1, shared | mode << 5);
    o.reg(HLSQ_CS_CTRL_REG1, shared | mode << 5);
    o.reg(SP_CS_CONST_CONFIG_0, ids);
    o.reg(SP_CS_WGE_CNTL, kInvalidReg | thr << 9);
    o.reg(SP_CS_WIE_CNTL_0, ids);
    o.reg(SP_CS_WIE_CNTL_1, kInvalidReg | thr << 9);
    o.reg64(SP_CS_BASE, d.shader_iova);
    o.reg(SP_CS_INSTR_SIZE, p.instrlen);

    /* shader preload */
    o.w(pkt7(CP_LOAD_STATE6_FRAG, 3));
    o.w(load_state6_0(0, ST6_SHADER, SS6_INDIRECT, p.instrlen < kInstrCacheSize ? p.instrlen : kInstrCacheSize));
    o.w(uint32_t(d.shader_iova));
    o.w(uint32_t(d.shader_iova >> 32));

    /* constants: driver parameters (ir3_driver_params_cs), then the immediates, each cut at constlen */
    const uint32_t dims = d.grid[1] == 0 ? 1 : d.grid[2] == 0 ? 2 : 3;
    const uint32_t g1 = d.grid[1] ? d.grid[1] : 1, g2 = d.grid[2] ? d.grid[2] : 1;
    if (p.driver_params_size_vec4) {
        const uint32_t sub = p.double_threadsize ? 128 : 64;
        const uint32_t dp[16] = {d.grid[0], g1, g2, dims, 0, 0, 0, sub, p.local_size[0], p.local_size[1],
                                 p.local_size[2], p.double_threadsize ? 7u : 6u, 0, 0, 0, 0};
        uint32_t n = p.driver_params_size_vec4 * 4;
        if (n > 16) n = 16;
        if (n > (p.constlen - p.driver_params_vec4) * 4) n = (p.constlen - p.driver_params_vec4) * 4;
        load_consts(o, p.driver_params_vec4, dp, n);
    }
    if (p.imm_dwords) {
        uint32_t n = p.imm_dwords;
        if (n > (p.constlen - p.imm_vec4) * 4) n = (p.constlen - p.imm_vec4) * 4;
        load_consts(o, p.imm_vec4, p.imm, n);
    }

    /* pushed constant-buffer ranges, cut at constlen (ir3_emit_user_consts) */
    for (uint32_t i = 0; i < p.num_ubo_ranges; ++i) {
        const UboRange &r = p.ubo[i];
        if (r.offset >= 16 * p.constlen) continue;
        uint32_t bytes = r.end - r.start;
        if (bytes > 16 * p.constlen - r.offset) bytes = 16 * p.constlen - r.offset;
        const uint64_t src = d.ubo_iova[r.block] + r.start;
        o.w(pkt7(CP_LOAD_STATE6_FRAG, 3));
        o.w(load_state6_0(r.offset / 16, ST6_CONSTANTS, SS6_INDIRECT, bytes / 16));
        o.w(uint32_t(src));
        o.w(uint32_t(src >> 32));
    }

    /* UAVs */
    o.w(pkt7(CP_LOAD_STATE6_FRAG, 3));
    o.w(load_state6_0(0, ST6_UAV, SS6_INDIRECT, p.num_uavs));
    o.w(uint32_t(d.desc_iova));
    o.w(uint32_t(d.desc_iova >> 32));
    o.reg64(SP_CS_UAV_BASE, d.desc_iova);
    o.reg(SP_CS_USIZE, p.num_uavs);

    o.w(pkt7(CP_SET_MARKER, 1));
    o.w(RM6_COMPUTE);

    /* grid */
    const uint16_t *l = p.local_size;
    o.reg(SP_CS_NDRANGE_0, dims | uint32_t(l[0] - 1) << 2 | uint32_t(l[1] - 1) << 12 | uint32_t(l[2] - 1) << 22);
    o.reg(SP_CS_NDRANGE_0 + 1, l[0] * d.grid[0]);
    o.reg(SP_CS_NDRANGE_0 + 2, 0);
    o.reg(SP_CS_NDRANGE_0 + 3, l[1] * g1);
    o.reg(SP_CS_NDRANGE_0 + 4, 0);
    o.reg(SP_CS_NDRANGE_0 + 5, l[2] * g2);
    o.reg(SP_CS_NDRANGE_0 + 6, 0);
    o.reg(SP_CS_KERNEL_GROUP_X, 1);
    o.reg(SP_CS_KERNEL_GROUP_X + 1, 1);
    o.reg(SP_CS_KERNEL_GROUP_X + 2, 1);

    o.w(pkt7(CP_EXEC_CS, 4));
    o.w(0);
    o.w(d.grid[0]);
    o.w(g1);
    o.w(g2);
    o.w(pkt7(CP_WAIT_FOR_IDLE, 0));
    return o.overflow ? 0 : o.n;
}

} // namespace ravyn::a690cs
