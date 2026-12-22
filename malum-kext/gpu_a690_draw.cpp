// SPDX-License-Identifier: MIT
/* A690 sysmem draw IB. The sequence follows turnip's r3d blit path for CHIP = A6XX (Mesa 8deb2050a62:
 * tu_emit_cache_flush_ccu, tu6_sysmem_render_begin, r3d_dst_buffer, r3d_common, r3d_setup, r3d_run) with FD690's
 * device properties (a6xx_gen4: no CP_REG_WRITE, LRZ feedback, PC_DGEN_SO_CNTL; 8 CCUs). Values from a6xx.xml /
 * adreno_pm4.xml (A6XX variants). */

#include "gpu_a690_draw.hpp"

#include "gpu_a690_pm4.hpp"
#include "gpu_ring.hpp"

namespace malum::a690draw {

namespace {

using a690pm4::Writer;
using gpu_ring::pkt4;
using gpu_ring::pkt7;

/* PM4 */
constexpr uint32_t CP_SKIP_IB2_ENABLE_GLOBAL = 29, CP_LOAD_STATE6_GEOM = 50, CP_LOAD_STATE6_FRAG = 52,
                   CP_DRAW_INDX_OFFSET = 56, CP_EVENT_WRITE = 70, CP_SET_MODE = 99, CP_SET_VISIBILITY_OVERRIDE = 100;
constexpr uint32_t PC_CCU_INVALIDATE_DEPTH = 24, PC_CCU_INVALIDATE_COLOR = 25, PC_CCU_FLUSH_COLOR_TS = 29,
                   CACHE_INVALIDATE = 49;
constexpr uint32_t RM6_DIRECT_RENDER = 1;
constexpr uint32_t ST6_SHADER = 0, ST6_CONSTANTS = 1, SS6_DIRECT = 0, SS6_INDIRECT = 2, SB6_VS_SHADER = 8,
                   SB6_FS_SHADER = 12;
constexpr uint32_t DI_PT_RECTLIST = 8, DI_SRC_SEL_AUTO_INDEX = 2;

/* Enums */
constexpr uint32_t FMT6_8_8_8_8_UNORM = 48, POLYMODE6_TRIANGLES = 3, BUFFERS_IN_SYSMEM = 3,
                   LRZ_FEEDBACK_EARLY_Z_OR_EARLY_Z_LATE_Z = 3, THREAD128 = 1;
constexpr uint32_t kInstrCacheSize = 127;
constexpr uint32_t kColorCcuOffset = 8 * 64 * 1024; /* sysmem: 8 CCUs x 64 KiB of depth cache first */

/* Registers (dword offsets, A6XX variants) */
constexpr uint32_t RB_CCU_CNTL = 0x8e07, GRAS_SC_WINDOW_SCISSOR_TL = 0x80f0, GRAS_A2D_SCISSOR_TL = 0x840a,
                   RB_WINDOW_OFFSET = 0x8890, RB_RESOLVE_WINDOW_OFFSET = 0x88d4, SP_WINDOW_OFFSET = 0xb4d1,
                   TPL1_WINDOW_OFFSET = 0xb307, GRAS_SC_BIN_CNTL = 0x80a1, RB_CNTL = 0x8800;
constexpr uint32_t RB_MRT_CONTROL = 0x8820, RB_MRT_BUF_INFO = 0x8822, RB_MRT_PITCH = 0x8823,
                   RB_MRT_ARRAY_PITCH = 0x8824, RB_MRT_BASE = 0x8825, RB_MRT_BASE_GMEM = 0x8827,
                   RB_RENDER_CNTL = 0x8801, RB_DEPTH_BUFFER_INFO = 0x8872, GRAS_SU_DEPTH_BUFFER_INFO = 0x8098;
constexpr uint32_t SP_UPDATE_CNTL = 0xbb08, SP_VS_CONST_CONFIG = 0xb800, SP_HS_CONST_CONFIG = 0xb801,
                   SP_DS_CONST_CONFIG = 0xb802, SP_GS_CONST_CONFIG = 0xb803, SP_PS_CONST_CONFIG = 0xbb10,
                   SP_VS_CONFIG = 0xa823, SP_HS_CONFIG = 0xa83b, SP_DS_CONFIG = 0xa863, SP_GS_CONFIG = 0xa894,
                   SP_PS_CONFIG = 0xab04;
constexpr uint32_t SP_VS_CNTL_0 = 0xa800, SP_VS_INSTR_SIZE = 0xa824, SP_VS_PROGRAM_COUNTER_OFFSET = 0xa81b,
                   SP_VS_BASE = 0xa81c, SP_VS_PVT_MEM_PARAM = 0xa81e, SP_VS_PVT_MEM_BASE = 0xa81f,
                   SP_VS_PVT_MEM_SIZE = 0xa821, SP_VS_PVT_MEM_STACK_OFFSET = 0xa825;
constexpr uint32_t SP_PS_CNTL_0 = 0xa980, SP_PS_INSTR_SIZE = 0xab05, SP_PS_PROGRAM_COUNTER_OFFSET = 0xa982,
                   SP_PS_BASE = 0xa983, SP_PS_PVT_MEM_PARAM = 0xa985, SP_PS_PVT_MEM_BASE = 0xa986,
                   SP_PS_PVT_MEM_SIZE = 0xa988, SP_PS_PVT_MEM_STACK_OFFSET = 0xa9a9;
constexpr uint32_t PC_CNTL = 0x9b00, VPC_SO_MAPPING_WPTR = 0x9216, VPC_SO_CNTL = 0x9305, PC_DGEN_SO_CNTL = 0x9808,
                   SP_VS_OUTPUT_REG0 = 0xa803, SP_VS_VPC_DEST_REG0 = 0xa813, VPC_VS_CNTL = 0x9301,
                   VPC_VS_CLIP_CULL_CNTL = 0x9101, VPC_VS_CLIP_CULL_CNTL_V2 = 0x9311,
                   GRAS_CL_VS_CLIP_CULL_DISTANCE = 0x8001, PC_VS_CNTL = 0x9b01, SP_VS_OUTPUT_CNTL = 0xa802,
                   VPC_VS_SIV_CNTL = 0x9104, VPC_VS_SIV_CNTL_V2 = 0x9314, GRAS_SU_VS_SIV_CNTL = 0x809b,
                   VPC_VARYING_INTERP_MODE0 = 0x9200, VPC_VARYING_REPLACE_MODE0 = 0x9208;
constexpr uint32_t PC_STEREO_RENDERING_CNTL = 0x9b07, VFD_STEREO_RENDERING_CNTL = 0xa008, VFD_CNTL_0 = 0xa000;
constexpr uint32_t PC_PS_CNTL = 0x9806, SP_PS_INITIAL_TEX_LOAD_CNTL = 0xa99e, SP_LB_PARAM_LIMIT = 0xb982,
                   SP_REG_PROG_ID_0 = 0xb983, SP_PS_WAVE_CNTL = 0xb980, GRAS_CL_INTERP_CNTL = 0x8005,
                   RB_INTERP_CNTL = 0x8809, RB_PS_INPUT_CNTL = 0x880a, RB_PS_SAMPLEFREQ_CNTL = 0x8810,
                   GRAS_LRZ_PS_INPUT_CNTL = 0x8101, GRAS_LRZ_PS_SAMPLEFREQ_CNTL = 0x8109,
                   VPC_VARYING_LM_TRANSFER_CNTL0 = 0x9212, VPC_PS_CNTL = 0x9304, SP_PS_OUTPUT_CNTL = 0xa98c,
                   SP_PS_OUTPUT_REG0 = 0xa98e, SP_PS_OUTPUT_MASK = 0xa98b, RB_PS_OUTPUT_CNTL = 0x880b,
                   RB_PS_OUTPUT_MASK = 0x880d;
constexpr uint32_t GRAS_CL_CNTL = 0x8000, GRAS_SU_CNTL = 0x8090, VPC_RAST_CNTL = 0x9108,
                   PC_DGEN_RAST_CNTL = 0x9981, VPC_RAST_STREAM_CNTL = 0x9107, PC_RAST_STREAM_CNTL = 0x9980,
                   GRAS_SC_VIEWPORT_SCISSOR_TL = 0x80d0, GRAS_SC_SCREEN_SCISSOR_TL = 0x80b0,
                   VFD_INDEX_OFFSET = 0xa00e, VFD_INSTANCE_START_OFFSET = 0xa00f;
constexpr uint32_t TPL1_RAS_MSAA_CNTL = 0xb300, TPL1_DEST_MSAA_CNTL = 0xb301, GRAS_SC_RAS_MSAA_CNTL = 0x80a2,
                   GRAS_SC_DEST_MSAA_CNTL = 0x80a3, RB_RAS_MSAA_CNTL = 0x8802, RB_DEST_MSAA_CNTL = 0x8803;
constexpr uint32_t SP_PS_MRT_CNTL = 0xa98d, RB_PS_MRT_CNTL = 0x880c, SP_BLEND_CNTL = 0xa989, RB_BLEND_CNTL = 0x8865,
                   RB_DEPTH_PLANE_CNTL = 0x8870, RB_DEPTH_CNTL = 0x8871, GRAS_SU_DEPTH_CNTL = 0x8114,
                   GRAS_SU_DEPTH_PLANE_CNTL = 0x8094, RB_STENCIL_CNTL = 0x8880, GRAS_SU_STENCIL_CNTL = 0x8115,
                   RB_STENCIL_MASK = 0x8888, RB_STENCIL_WRITE_MASK = 0x8889, RB_STENCIL_REF_CNTL = 0x8887,
                   SP_PS_MRT_REG0 = 0xa996, RB_SRGB_CNTL = 0x880f, SP_SRGB_CNTL = 0xa98a, GRAS_LRZ_CNTL = 0x8100,
                   RB_LRZ_CNTL = 0x8898, GRAS_SC_CNTL = 0x80a0, RB_SAMPLE_COUNTER_CNTL = 0x8891,
                   RB_DITHER_CNTL = 0x880e;

/* tu6_init_static_regs (A6XX, FD690) after the magic registers: register, value */
struct Fixed {
    uint32_t reg, value;
};
constexpr Fixed kStatic[] = {
    {0xae04, 0},          /* SP_NC_MODE_CNTL_2 */
    {0xae0f, 0x3f},       /* SP_PERFCTR_SHADER_MASK */
    {0xb605, 0x44},       /* TPL1_UNKNOWN_B605 */
    {0xbe00, 0x80},       /* HLSQ_UNKNOWN_BE00 */
    {0xbe01, 0},          /* HLSQ_UNKNOWN_BE01 */
    {0xab20, 0},          /* SP_GFX_USIZE */
    {0xb182, 0},          /* TPL1_PS_ROTATION_CNTL */
    {0xbb11, 0},          /* HLSQ_SHARED_CONSTS: off */
    {0xa9a8, 0},          /* SP_UNKNOWN_A9A8 */
    {a690pm4::SP_MODE_CNTL, a690pm4::kSpModeCntl},
    {0xa009, 3},          /* VFD_MODE_CNTL: vertex, instance */
    {0x8811, 0x10},       /* RB_MODE_CNTL */
    {0x8110, 0x2},        /* GRAS_MODE_CNTL */
    {0x8818, 0}, {0x8819, 0}, {0x881a, 0}, {0x881b, 0}, {0x881c, 0}, {0x881d, 0}, {0x881e, 0}, /* RB_UNKNOWN_88xx */
    {0x88f0, 0},          /* RB_UNKNOWN_88F0 */
    {0x9236, 0},          /* VPC_REPLACE_MODE_CNTL */
    {0x9300, 0},          /* VPC_ROTATION_CNTL */
    {0x9306, 1},          /* VPC_SO_OVERRIDE: disable */
    {0xb183, 0},          /* TPL1_PS_SWIZZLE_CNTL */
    {0x80af, 0},          /* GRAS_SC_SCREEN_SCISSOR_CNTL */
    {0x8099, 0},          /* GRAS_SU_CONSERVATIVE_RAS_CNTL */
    {0x980a, 0},          /* PC_DGEN_SU_CONSERVATIVE_RAS_CNTL */
    {0x9210, 0},          /* VPC_UNKNOWN_9210 */
    {0x9211, 0},          /* VPC_UNKNOWN_9211 */
    {0x9602, 0},          /* VPC_LB_MODE_CNTL */
    {0x9e72, 0},          /* PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE */
    {0xb309, 0xa2},       /* TPL1_MODE_CNTL: ISAMMODE_GL, truncate, CLAMP_ROUND_TRUNCATE, dest type override */
    {0xb986, 0xfc},       /* SP_REG_PROG_ID_3 */
    {0xa007, 0},          /* VFD_RENDER_MODE */
    {0x8864, 0},          /* RB_ALPHA_TEST_CNTL: off */
};

constexpr uint32_t kInv = kInvalidReg;
constexpr uint32_t kInv4 = kInv | kInv << 8 | kInv << 16 | kInv << 24;

constexpr uint32_t branchstack_hw(uint32_t b) { return ((b < 64 ? b : 64) + 1u) & ~1u; }
constexpr uint32_t xy(uint32_t x, uint32_t y) { return (x & 0xffff) | y << 16; }

uint32_t load_state6_0(uint32_t dst_off, uint32_t type, uint32_t src, uint32_t block, uint32_t units) {
    return dst_off | type << 14 | src << 16 | block << 18 | units << 22;
}

/* tu6_emit_xs_constants on A6XX: shader preload, then the immediates (whole vec4s, cut at constlen). */
void xs_constants(Writer &o, uint32_t opcode, uint32_t block, const Shader &s, uint64_t iova) {
    o.w(pkt7(opcode, 3));
    o.w(load_state6_0(0, ST6_SHADER, SS6_INDIRECT, block, s.instrlen < kInstrCacheSize ? s.instrlen : kInstrCacheSize));
    o.w(uint32_t(iova));
    o.w(uint32_t(iova >> 32));
    if (!s.imm_dwords) return;
    uint32_t n = s.imm_dwords;
    if (n > (s.constlen - s.imm_vec4) * 4) n = (s.constlen - s.imm_vec4) * 4;
    const uint32_t vec4s = (n + 3) / 4;
    o.w(pkt7(opcode, 3 + vec4s * 4));
    o.w(load_state6_0(s.imm_vec4, ST6_CONSTANTS, SS6_DIRECT, block, vec4s));
    o.w(0);
    o.w(0);
    for (uint32_t i = 0; i < vec4s * 4; ++i) o.w(i < n ? s.imm[i] : 0);
}

bool valid_shader(const Shader &s) {
    if (!s.code || s.code_dwords == 0 || s.instrlen == 0 || s.instrlen * 32 > s.code_dwords + 31) return false;
    if (s.constlen > 512 || s.max_reg < -1 || s.max_reg > 63 || s.max_half_reg < -1 || s.max_half_reg > 63)
        return false;
    if (s.imm_dwords && (!s.imm || s.imm_vec4 >= s.constlen)) return false;
    return s.out_regid < kInvalidReg;
}

bool valid(const Shader &vs, const Shader &fs, const Draw &d) {
    if (!valid_shader(vs) || !valid_shader(fs) || vs.constlen == 0) return false;
    if (vs.in_regid >= kInvalidReg || fs.in_regid != kInvalidReg) return false;
    if (d.vs_iova == 0 || (d.vs_iova & 127) || d.fs_iova == 0 || (d.fs_iova & 127)) return false;
    const Target &t = d.rt;
    if (t.iova == 0 || (t.iova & 63) || t.width == 0 || t.height == 0 || t.width > kMaxTargetDim ||
        t.height > kMaxTargetDim || (t.pitch & 63) || t.pitch < t.width * 4)
        return false;
    return d.flush_iova != 0 && (d.flush_iova & 7) == 0;
}

} // namespace

size_t emit_draw(uint32_t *ib, size_t cap, const Shader &vs, const Shader &fs, const Draw &d) noexcept {
    if (!ib || !valid(vs, fs, d)) return 0;
    Writer o{ib, cap};
    const Target &t = d.rt;
    const uint32_t fs_thr = fs.double_threadsize ? THREAD128 : 0;

    /* tu_init_hw: invalidate, every state group dirty, idle, then the static registers (FD690's magic values
     * carry neither the linear-mipmap block-threshold bit nor EOLM, so they go out unchanged); no border colors:
     * nothing samples */
    o.pkt(CP_EVENT_WRITE, CACHE_INVALIDATE);
    o.reg(SP_UPDATE_CNTL, 0x3fu /* vs hs ds gs fs cs state */ | 1u << 6 /* cs uav */ | 1u << 7 /* gfx uav */ |
                              1u << 19 /* cs shared const */ | 1u << 8 /* gfx shared const */ |
                              0x1fu << 9 /* cs bindless */ | 0x1fu << 14 /* gfx bindless */);
    o.w(pkt7(a690pm4::CP_WAIT_FOR_IDLE, 0));
    a690pm4::emit_magic(o);
    for (const Fixed &f : kStatic) o.reg(f.reg, f.value);

    /* CCU into sysmem mode: invalidate, idle, then the layout (depth at 0, color after it, full caches) */
    o.pkt(CP_EVENT_WRITE, PC_CCU_INVALIDATE_COLOR);
    o.pkt(CP_EVENT_WRITE, PC_CCU_INVALIDATE_DEPTH);
    o.w(pkt7(a690pm4::CP_WAIT_FOR_IDLE, 0));
    o.reg(RB_CCU_CNTL, (kColorCcuOffset >> 21) << 9 | ((kColorCcuOffset & 0x1fffff) >> 12) << 23);

    /* render pass in sysmem */
    o.reg(GRAS_SC_WINDOW_SCISSOR_TL, 0);
    o.reg(GRAS_SC_WINDOW_SCISSOR_TL + 1, xy(t.width - 1, t.height - 1));
    o.reg(GRAS_A2D_SCISSOR_TL, 0);
    o.reg(GRAS_A2D_SCISSOR_TL + 1, xy(t.width - 1, t.height - 1));
    o.reg(RB_WINDOW_OFFSET, 0);
    o.reg(RB_RESOLVE_WINDOW_OFFSET, 0);
    o.reg(SP_WINDOW_OFFSET, 0);
    o.reg(TPL1_WINDOW_OFFSET, 0);
    const uint32_t bin = BUFFERS_IN_SYSMEM << 22 | LRZ_FEEDBACK_EARLY_Z_OR_EARLY_Z_LATE_Z << 24; /* RENDERING_PASS */
    o.reg(GRAS_SC_BIN_CNTL, bin);
    o.reg(RB_CNTL, bin);
    o.pkt(a690pm4::CP_SET_MARKER, RM6_DIRECT_RENDER);
    o.pkt(CP_SKIP_IB2_ENABLE_GLOBAL, 0);
    o.pkt(CP_SET_VISIBILITY_OVERRIDE, 1);
    o.pkt(CP_SET_MODE, 0);

    /* render target: linear, WZYX; no depth buffer */
    o.reg(RB_MRT_BUF_INFO, FMT6_8_8_8_8_UNORM);
    o.reg(RB_MRT_PITCH, t.pitch >> 6);
    o.reg(RB_MRT_ARRAY_PITCH, 0);
    o.reg64(RB_MRT_BASE, t.iova);
    o.reg(RB_MRT_BASE_GMEM, 0);
    o.reg(RB_RENDER_CNTL, 0);
    o.reg(RB_DEPTH_BUFFER_INFO, 0);
    o.reg(GRAS_SU_DEPTH_BUFFER_INFO, 0);

    /* program: VS and FS, no tessellation or geometry */
    o.reg(SP_UPDATE_CNTL, 0x1fu /* vs hs ds gs fs state */ | 1u << 7 /* gfx uav */ | 1u << 8 /* gfx shared const */ |
                              0x1fu << 9 /* cs bindless */ | 0x1fu << 14 /* gfx bindless */);
    o.reg(SP_VS_CONST_CONFIG, (vs.constlen + 3) / 4 | 1u << 8);
    o.reg(SP_HS_CONST_CONFIG, 0);
    o.reg(SP_DS_CONST_CONFIG, 0);
    o.reg(SP_GS_CONST_CONFIG, 0);
    o.reg(SP_PS_CONST_CONFIG, (fs.constlen + 3) / 4 | 1u << 8);
    o.reg(SP_VS_CONFIG, 1u << 8);
    o.reg(SP_HS_CONFIG, 0);
    o.reg(SP_DS_CONFIG, 0);
    o.reg(SP_GS_CONFIG, 0);
    o.reg(SP_PS_CONFIG, 1u << 8);

    o.reg(SP_VS_CNTL_0, uint32_t(vs.max_half_reg + 1) << 1 | uint32_t(vs.max_reg + 1) << 7 |
                            branchstack_hw(vs.branchstack) << 13 | (vs.mergedregs ? 1u << 20 : 0));
    o.reg(SP_VS_INSTR_SIZE, vs.instrlen);
    o.reg(SP_VS_PROGRAM_COUNTER_OFFSET, 0);
    o.reg64(SP_VS_BASE, d.vs_iova);
    o.reg(SP_VS_PVT_MEM_PARAM, 0);
    o.reg64(SP_VS_PVT_MEM_BASE, 0);
    o.reg(SP_VS_PVT_MEM_SIZE, 0);
    o.reg(SP_VS_PVT_MEM_STACK_OFFSET, 0);
    o.reg(SP_PS_CNTL_0, uint32_t(fs.max_half_reg + 1) << 1 | uint32_t(fs.max_reg + 1) << 7 |
                            branchstack_hw(fs.branchstack) << 13 | fs_thr << 20 | 1u << 24 /* inoutregoverlap */ |
                            (fs.mergedregs ? 1u << 31 : 0));
    o.reg(SP_PS_INSTR_SIZE, fs.instrlen);
    o.reg(SP_PS_PROGRAM_COUNTER_OFFSET, 0);
    o.reg64(SP_PS_BASE, d.fs_iova);
    o.reg(SP_PS_PVT_MEM_PARAM, 0);
    o.reg64(SP_PS_PVT_MEM_BASE, 0);
    o.reg(SP_PS_PVT_MEM_SIZE, 0);
    o.reg(SP_PS_PVT_MEM_STACK_OFFSET, 0);
    xs_constants(o, CP_LOAD_STATE6_GEOM, SB6_VS_SHADER, vs, d.vs_iova);
    xs_constants(o, CP_LOAD_STATE6_FRAG, SB6_FS_SHADER, fs, d.fs_iova);
    o.reg(PC_CNTL, 0);

    /* linkage: no stream out; the position is the only VS output, at loc 0 */
    o.reg(VPC_SO_MAPPING_WPTR, 0);
    o.reg(VPC_SO_CNTL, 0);
    o.reg(PC_DGEN_SO_CNTL, 0);
    o.reg(SP_VS_OUTPUT_REG0, vs.out_regid | 0xfu << 8);
    o.reg(SP_VS_VPC_DEST_REG0, 0);
    o.reg(VPC_VS_CNTL, 4u /* stride */ | 0u << 8 /* position loc */ | 0xffu << 16 /* no point size */);
    o.reg(VPC_VS_CLIP_CULL_CNTL, 0xffu << 8 | 0xffu << 16);
    o.reg(VPC_VS_CLIP_CULL_CNTL_V2, 0xffu << 8 | 0xffu << 16);
    o.reg(GRAS_CL_VS_CLIP_CULL_DISTANCE, 0);
    o.reg(PC_VS_CNTL, 4);
    o.reg(SP_VS_OUTPUT_CNTL, 1);
    o.reg(VPC_VS_SIV_CNTL, 0xffffffu);
    o.reg(VPC_VS_SIV_CNTL_V2, 0xffffffu);
    o.reg(GRAS_SU_VS_SIV_CNTL, 0);
    o.reg(VPC_VARYING_INTERP_MODE0, 0);
    o.reg(VPC_VARYING_REPLACE_MODE0, 2u << 2 | 1u);

    /* vertex fetch: no attributes, no multiview, the vertex id into vs.in_regid */
    o.reg(PC_STEREO_RENDERING_CNTL, 1u << 1 /* disable multipos */ | 1u << 2 /* one view */);
    o.reg(VFD_STEREO_RENDERING_CNTL, 1u << 1 | 1u << 2);
    o.reg(VFD_CNTL_0, 0);
    o.reg(VFD_CNTL_0 + 1, vs.in_regid | kInv << 8 | kInv << 16 | kInv << 24);
    o.reg(VFD_CNTL_0 + 2, kInv | kInv << 8);
    o.w(pkt4(VFD_CNTL_0 + 3, 2));
    o.w(kInv4);
    o.w(kInv);
    o.reg(VFD_CNTL_0 + 5, kInv | kInv << 8);

    /* fragment inputs (none) and outputs (color 0) */
    o.reg(VFD_CNTL_0 + 6, 0);
    o.reg(PC_PS_CNTL, 0);
    o.reg(SP_PS_INITIAL_TEX_LOAD_CNTL, 1u << 3 /* ij write disable */);
    o.reg(SP_LB_PARAM_LIMIT, 7 /* prim_alloc_threshold */);
    for (uint32_t i = 0; i < 3; ++i) o.reg(SP_REG_PROG_ID_0 + i, kInv4);
    o.reg(SP_REG_PROG_ID_0 + 3, kInv | kInv << 8);
    o.reg(SP_PS_WAVE_CNTL, fs_thr);
    o.reg(GRAS_CL_INTERP_CNTL, 0);
    o.reg(RB_INTERP_CNTL, 0);
    o.reg(RB_PS_INPUT_CNTL, 0);
    o.reg(RB_PS_SAMPLEFREQ_CNTL, 0);
    o.reg(GRAS_LRZ_PS_INPUT_CNTL, 0);
    o.reg(GRAS_LRZ_PS_SAMPLEFREQ_CNTL, 0);
    for (uint32_t i = 0; i < 4; ++i) o.reg(VPC_VARYING_LM_TRANSFER_CNTL0 + i, ~0u);
    o.reg(VPC_PS_CNTL, 0xffu << 8 | 0xffu << 24);
    o.reg(SP_PS_OUTPUT_CNTL, kInv << 8 | kInv << 16 | kInv << 24);
    o.reg(SP_PS_OUTPUT_REG0, fs.out_regid);
    o.reg(SP_PS_OUTPUT_MASK, 0xf);
    o.reg(RB_PS_OUTPUT_CNTL, 0);
    o.reg(RB_PS_OUTPUT_MASK, 0xf);

    /* raster: window coordinates straight from the VS, one sample */
    o.reg(GRAS_CL_CNTL, 1u << 0 | 1u << 7 | 1u << 8 | 1u << 9);
    o.reg(GRAS_SU_CNTL, 0);
    o.reg(VPC_RAST_CNTL, POLYMODE6_TRIANGLES);
    o.reg(PC_DGEN_RAST_CNTL, POLYMODE6_TRIANGLES);
    o.reg(VPC_RAST_STREAM_CNTL, 0);
    o.reg(PC_RAST_STREAM_CNTL, 0);
    o.reg(GRAS_SC_VIEWPORT_SCISSOR_TL, 0);
    o.reg(GRAS_SC_VIEWPORT_SCISSOR_TL + 1, xy(0x7fff, 0x7fff));
    o.reg(GRAS_SC_SCREEN_SCISSOR_TL, 0);
    o.reg(GRAS_SC_SCREEN_SCISSOR_TL + 1, xy(0x7fff, 0x7fff));
    o.reg(VFD_INDEX_OFFSET, 0);
    o.reg(VFD_INSTANCE_START_OFFSET, 0);
    o.reg(TPL1_RAS_MSAA_CNTL, 0);
    o.reg(TPL1_DEST_MSAA_CNTL, 1u << 2 /* msaa disable */);
    o.reg(GRAS_SC_RAS_MSAA_CNTL, 0);
    o.reg(GRAS_SC_DEST_MSAA_CNTL, 1u << 2);
    o.reg(RB_RAS_MSAA_CNTL, 0);
    o.reg(RB_DEST_MSAA_CNTL, 1u << 2);

    /* output merger: one RT, no blending, depth, stencil, sRGB or LRZ */
    o.reg(SP_PS_MRT_CNTL, 1);
    o.reg(RB_PS_MRT_CNTL, 1);
    o.reg(SP_BLEND_CNTL, 0);
    o.reg(RB_BLEND_CNTL, 0xffffu << 16 /* sample mask */);
    o.reg(RB_DEPTH_PLANE_CNTL, 0);
    o.reg(RB_DEPTH_CNTL, 0);
    o.reg(GRAS_SU_DEPTH_CNTL, 0);
    o.reg(GRAS_SU_DEPTH_PLANE_CNTL, 0);
    o.reg(RB_STENCIL_CNTL, 0);
    o.reg(GRAS_SU_STENCIL_CNTL, 0);
    o.reg(RB_STENCIL_MASK, 0);
    o.reg(RB_STENCIL_WRITE_MASK, 0);
    o.reg(RB_STENCIL_REF_CNTL, 0);
    o.reg(SP_PS_MRT_REG0, FMT6_8_8_8_8_UNORM);
    o.reg(RB_MRT_CONTROL, 0xfu << 7 /* component enable */);
    o.reg(RB_SRGB_CNTL, 0);
    o.reg(SP_SRGB_CNTL, 0);
    o.reg(GRAS_LRZ_CNTL, 0);
    o.reg(RB_LRZ_CNTL, 0);
    o.reg(GRAS_SC_CNTL, 2 /* ccu single cache line size */);
    o.reg(RB_SAMPLE_COUNTER_CNTL, 1 /* disable */);
    o.reg(RB_DITHER_CNTL, 0);

    /* two RECTLIST vertices, auto index */
    o.w(pkt7(CP_DRAW_INDX_OFFSET, 3));
    o.w(DI_PT_RECTLIST | DI_SRC_SEL_AUTO_INDEX << 6);
    o.w(1);
    o.w(2);

    /* clean the color CCU to memory, then idle */
    o.w(pkt7(CP_EVENT_WRITE, 4));
    o.w(PC_CCU_FLUSH_COLOR_TS);
    o.w(uint32_t(d.flush_iova));
    o.w(uint32_t(d.flush_iova >> 32));
    o.w(d.flush_value);
    o.w(pkt7(a690pm4::CP_WAIT_FOR_IDLE, 0));
    return o.done();
}

} // namespace malum::a690draw
