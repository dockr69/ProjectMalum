// SPDX-License-Identifier: MIT
/* gpu_a690_draw against Mesa: the reference IB is built from Mesa's generated register headers (gen_header.py
 * c-defines of the pinned Mesa), following turnip's r3d path for CHIP = A6XX (tu6_sysmem_render_begin,
 * r3d_dst_buffer, r3d_common, r3d_setup, r3d_run) with FD690's device properties, and compared word for word. */

#define FD_NO_DEPRECATED_PACK
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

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

#include "gpu_a690_draw.hpp"
#include "gpu_green_fs.inc"
#include "gpu_rect_vs.inc"
#include "gpu_ring.hpp"

using namespace ravyn;

namespace {

int fails = 0;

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
    void pkt(uint32_t op, uint32_t x) {
        w(gpu_ring::pkt7(op, 1));
        w(x);
    }
    void event(vgt_event_type e) { pkt(CP_EVENT_WRITE, CP_EVENT_WRITE_0_EVENT(e)); }
    /* tu6_emit_xs_constants on A6XX: shader preload, then the immediates at their offset */
    void xs_constants(a6xx_state_block sb, uint32_t opcode, const a690draw::Shader &s, uint64_t iova) {
        w(gpu_ring::pkt7(opcode, 3));
        w(CP_LOAD_STATE6_0_DST_OFF(0) | CP_LOAD_STATE6_0_STATE_TYPE(ST6_SHADER) |
          CP_LOAD_STATE6_0_STATE_SRC(SS6_INDIRECT) | CP_LOAD_STATE6_0_STATE_BLOCK(sb) |
          CP_LOAD_STATE6_0_NUM_UNIT(s.instrlen < 127 ? s.instrlen : 127));
        w(uint32_t(iova));
        w(uint32_t(iova >> 32));
        if (!s.imm_dwords) return;
        /* tu_xs_get_immediates_packet_size_dwords: whole vec4s, cut at constlen */
        uint32_t n = s.imm_dwords;
        if (n > (s.constlen - s.imm_vec4) * 4) n = (s.constlen - s.imm_vec4) * 4;
        const uint32_t vec4s = (n + 3) / 4;
        w(gpu_ring::pkt7(opcode, 3 + vec4s * 4));
        w(CP_LOAD_STATE6_0_DST_OFF(s.imm_vec4) | CP_LOAD_STATE6_0_STATE_TYPE(ST6_CONSTANTS) |
          CP_LOAD_STATE6_0_STATE_SRC(SS6_DIRECT) | CP_LOAD_STATE6_0_STATE_BLOCK(sb) |
          CP_LOAD_STATE6_0_NUM_UNIT(vec4s));
        w(CP_LOAD_STATE6_1_EXT_SRC_ADDR(0));
        w(CP_LOAD_STATE6_2_EXT_SRC_ADDR_HI(0));
        for (uint32_t i = 0; i < vec4s * 4; ++i) w(i < n ? s.imm[i] : 0);
    }
};

const uint32_t kMagicRef[][2] = {
    {REG_A6XX_SP_UNKNOWN_AAF2, 0x00c00000}, {REG_A6XX_PC_MODE_CNTL, 0x1f},
    {REG_A6XX_PC_POWER_CNTL, 7},            {REG_A6XX_VFD_POWER_CNTL, 7},
    {REG_A6XX_TPL1_DBG_ECO_CNTL, 0x04c00000}, {REG_A6XX_GRAS_DBG_ECO_CNTL, 0},
    {REG_A6XX_SP_CHICKEN_BITS, 0x00001400}, {REG_A6XX_SP_DBG_ECO_CNTL, 0x1200000},
    {REG_A6XX_HLSQ_DBG_ECO_CNTL, 0},        {REG_A6XX_VPC_DBG_ECO_CNTL, 0x2000400},
    {REG_A6XX_UCHE_UNKNOWN_0E12, 0x1},      {REG_A6XX_RB_RBP_CNTL, 0x0},
    {REG_A6XX_RB_DBG_ECO_CNTL, 0x100000},
};

constexpr uint32_t INV = 0xfc; /* regid(63, 0) */

uint32_t bs_hw(uint32_t b) { return ((b < 64 ? b : 64) + 1) & ~1u; }

std::vector<uint32_t> reference(const a690draw::Shader &vs, const a690draw::Shader &fs, const a690draw::Draw &d) {
    Ref o;
    /* tu_init_hw (A6XX): invalidate, every state group dirty, idle */
    o.event(CACHE_INVALIDATE);
    o.reg(REG_A6XX_SP_UPDATE_CNTL, A6XX_SP_UPDATE_CNTL_VS_STATE | A6XX_SP_UPDATE_CNTL_HS_STATE |
                                       A6XX_SP_UPDATE_CNTL_DS_STATE | A6XX_SP_UPDATE_CNTL_GS_STATE |
                                       A6XX_SP_UPDATE_CNTL_FS_STATE | A6XX_SP_UPDATE_CNTL_CS_STATE |
                                       A6XX_SP_UPDATE_CNTL_CS_UAV | A6XX_SP_UPDATE_CNTL_GFX_UAV |
                                       A6XX_SP_UPDATE_CNTL_CS_SHARED_CONST | A6XX_SP_UPDATE_CNTL_GFX_SHARED_CONST |
                                       A6XX_SP_UPDATE_CNTL_CS_BINDLESS(0x1f) | A6XX_SP_UPDATE_CNTL_GFX_BINDLESS(0x1f));
    o.w(gpu_ring::pkt7(CP_WAIT_FOR_IDLE, 0));
    /* tu6_init_static_regs (A6XX, FD690): the magic registers (FD690 has neither the linear-mipmap block
     * threshold nor EOLM, and its values carry neither bit), then the fixed state. The border-color bases are
     * left out: nothing samples. */
    for (const auto &m : kMagicRef) {
        uint32_t v = m[1];
        if (m[0] == REG_A6XX_TPL1_DBG_ECO_CNTL) v &= ~A6XX_TPL1_DBG_ECO_CNTL_LINEAR_MIPMAP_FALLBACK_IN_BLOCKS;
        if (m[0] == REG_A6XX_SP_CHICKEN_BITS) v &= ~A6XX_SP_CHICKEN_BITS_EOLM_ENABLE;
        o.reg(m[0], v);
    }
    o.reg(REG_A6XX_SP_NC_MODE_CNTL_2, 0);
    o.reg(REG_A6XX_SP_PERFCTR_SHADER_MASK, 0x3f);
    o.reg(REG_A6XX_TPL1_UNKNOWN_B605, 0x44);
    o.reg(REG_A6XX_HLSQ_UNKNOWN_BE00, 0x80);
    o.reg(REG_A6XX_HLSQ_UNKNOWN_BE01, 0);
    o.reg(REG_A6XX_SP_GFX_USIZE, 0);
    o.reg(REG_A6XX_TPL1_PS_ROTATION_CNTL, 0);
    o.reg(REG_A6XX_HLSQ_SHARED_CONSTS, 0);
    o.reg(REG_A6XX_SP_UNKNOWN_A9A8, 0);
    o.reg(REG_A6XX_SP_MODE_CNTL, A6XX_SP_MODE_CNTL_CONSTANT_DEMOTION_ENABLE | A6XX_SP_MODE_CNTL_ISAMMODE(ISAMMODE_GL));
    o.reg(REG_A6XX_VFD_MODE_CNTL, A6XX_VFD_MODE_CNTL_VERTEX | A6XX_VFD_MODE_CNTL_INSTANCE);
    o.reg(REG_A6XX_RB_MODE_CNTL, 0x00000010);
    o.reg(REG_A6XX_GRAS_MODE_CNTL, 0x2);
    for (uint32_t r : {REG_A6XX_RB_UNKNOWN_8818, REG_A6XX_RB_UNKNOWN_8819, REG_A6XX_RB_UNKNOWN_881A,
                       REG_A6XX_RB_UNKNOWN_881B, REG_A6XX_RB_UNKNOWN_881C, REG_A6XX_RB_UNKNOWN_881D,
                       REG_A6XX_RB_UNKNOWN_881E, REG_A6XX_RB_UNKNOWN_88F0})
        o.reg(r, 0);
    o.reg(REG_A6XX_VPC_REPLACE_MODE_CNTL, 0);
    o.reg(REG_A6XX_VPC_ROTATION_CNTL, 0);
    o.reg(REG_A6XX_VPC_SO_OVERRIDE, A6XX_VPC_SO_OVERRIDE_DISABLE);
    o.reg(REG_A6XX_TPL1_PS_SWIZZLE_CNTL, 0);
    o.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR_CNTL, 0);
    o.reg(REG_A6XX_GRAS_SU_CONSERVATIVE_RAS_CNTL, 0);
    o.reg(REG_A6XX_PC_DGEN_SU_CONSERVATIVE_RAS_CNTL, 0);
    o.reg(REG_A6XX_VPC_UNKNOWN_9210, 0);
    o.reg(REG_A6XX_VPC_UNKNOWN_9211, 0);
    o.reg(REG_A6XX_VPC_LB_MODE_CNTL, 0);
    o.reg(REG_A6XX_PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE, 0);
    o.reg(REG_A6XX_TPL1_MODE_CNTL, A6XX_TPL1_MODE_CNTL_ISAMMODE(ISAMMODE_GL) |
                                       A6XX_TPL1_MODE_CNTL_TEXCOORDROUNDMODE(COORD_TRUNCATE) |
                                       A6XX_TPL1_MODE_CNTL_NEARESTMIPSNAP(CLAMP_ROUND_TRUNCATE) |
                                       A6XX_TPL1_MODE_CNTL_DESTDATATYPEOVERRIDE);
    o.reg(REG_A6XX_SP_REG_PROG_ID_3, 0xfc);
    o.reg(REG_A6XX_VFD_RENDER_MODE, 0);
    o.reg(REG_A6XX_RB_ALPHA_TEST_CNTL, 0);

    /* tu_emit_cache_flush_ccu(SYSMEM) from an unknown CCU state: invalidate both, WFI, then RB_CCU_CNTL with
     * FD690's sysmem layout (8 CCUs x 64 KiB depth at 0, color after it, full caches) */
    o.event(PC_CCU_INVALIDATE_COLOR);
    o.event(PC_CCU_INVALIDATE_DEPTH);
    o.w(gpu_ring::pkt7(CP_WAIT_FOR_IDLE, 0));
    const uint32_t color_ccu = 8 * 64 * 1024;
    o.reg(REG_A6XX_RB_CCU_CNTL, A6XX_RB_CCU_CNTL_DEPTH_OFFSET_HI(0) | A6XX_RB_CCU_CNTL_COLOR_OFFSET_HI(color_ccu >> 21) |
                                    A6XX_RB_CCU_CNTL_DEPTH_CACHE_SIZE(CCU_CACHE_SIZE_FULL) |
                                    A6XX_RB_CCU_CNTL_DEPTH_OFFSET(0) |
                                    A6XX_RB_CCU_CNTL_COLOR_CACHE_SIZE(CCU_CACHE_SIZE_FULL) |
                                    A6XX_RB_CCU_CNTL_COLOR_OFFSET(color_ccu & 0x1fffff));

    /* tu6_sysmem_render_begin */
    o.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_TL, A6XX_GRAS_SC_WINDOW_SCISSOR_TL_X(0) | A6XX_GRAS_SC_WINDOW_SCISSOR_TL_Y(0));
    o.reg(REG_A6XX_GRAS_SC_WINDOW_SCISSOR_BR,
          A6XX_GRAS_SC_WINDOW_SCISSOR_BR_X(d.rt.width - 1) | A6XX_GRAS_SC_WINDOW_SCISSOR_BR_Y(d.rt.height - 1));
    o.reg(REG_A6XX_GRAS_A2D_SCISSOR_TL, A6XX_GRAS_A2D_SCISSOR_TL_X(0) | A6XX_GRAS_A2D_SCISSOR_TL_Y(0));
    o.reg(REG_A6XX_GRAS_A2D_SCISSOR_BR,
          A6XX_GRAS_A2D_SCISSOR_BR_X(d.rt.width - 1) | A6XX_GRAS_A2D_SCISSOR_BR_Y(d.rt.height - 1));
    o.reg(REG_A6XX_RB_WINDOW_OFFSET, 0);
    o.reg(REG_A6XX_RB_RESOLVE_WINDOW_OFFSET, 0);
    o.reg(REG_A6XX_SP_WINDOW_OFFSET, 0);
    o.reg(REG_A6XX_TPL1_WINDOW_OFFSET, 0);
    o.reg(REG_A6XX_GRAS_SC_BIN_CNTL, A6XX_GRAS_SC_BIN_CNTL_RENDER_MODE(RENDERING_PASS) |
                                         A6XX_GRAS_SC_BIN_CNTL_BUFFERS_LOCATION(BUFFERS_IN_SYSMEM) |
                                         A6XX_GRAS_SC_BIN_CNTL_LRZ_FEEDBACK_ZMODE_MASK(LRZ_FEEDBACK_EARLY_Z_OR_EARLY_Z_LATE_Z));
    o.reg(REG_A6XX_RB_CNTL, A6XX_RB_CNTL_RENDER_MODE(RENDERING_PASS) | A6XX_RB_CNTL_BUFFERS_LOCATION(BUFFERS_IN_SYSMEM) |
                                A6XX_RB_CNTL_LRZ_FEEDBACK_ZMODE_MASK(LRZ_FEEDBACK_EARLY_Z_OR_EARLY_Z_LATE_Z));
    o.pkt(CP_SET_MARKER, A6XX_CP_SET_MARKER_0_MODE(RM6_DIRECT_RENDER));
    o.pkt(CP_SKIP_IB2_ENABLE_GLOBAL, 0);
    o.pkt(CP_SET_VISIBILITY_OVERRIDE, 1);
    o.pkt(CP_SET_MODE, 0);

    /* r3d_dst_buffer, plus "no depth buffer" (tu6_emit_zs without an attachment) */
    o.reg(REG_A6XX_RB_MRT(0) + 2 /* RB_MRT_BUF_INFO, a chip variant without an array define */, A6XX_RB_MRT_BUF_INFO_COLOR_FORMAT(FMT6_8_8_8_8_UNORM) |
                                           A6XX_RB_MRT_BUF_INFO_COLOR_TILE_MODE(TILE6_LINEAR) |
                                           A6XX_RB_MRT_BUF_INFO_COLOR_SWAP(WZYX));
    o.reg(REG_A6XX_RB_MRT_PITCH(0), A6XX_RB_MRT_PITCH(d.rt.pitch));
    o.reg(REG_A6XX_RB_MRT_ARRAY_PITCH(0), A6XX_RB_MRT_ARRAY_PITCH(0));
    o.reg64(REG_A6XX_RB_MRT_BASE(0), d.rt.iova);
    o.reg(REG_A6XX_RB_MRT_BASE_GMEM(0), 0);
    o.reg(REG_A6XX_RB_RENDER_CNTL, 0);
    o.reg(REG_A6XX_RB_DEPTH_BUFFER_INFO, A6XX_RB_DEPTH_BUFFER_INFO_DEPTH_FORMAT(DEPTH6_NONE));
    o.reg(REG_A6XX_GRAS_SU_DEPTH_BUFFER_INFO, A6XX_GRAS_SU_DEPTH_BUFFER_INFO_DEPTH_FORMAT(DEPTH6_NONE));

    /* r3d_common: program */
    o.reg(REG_A6XX_SP_UPDATE_CNTL, A6XX_SP_UPDATE_CNTL_VS_STATE | A6XX_SP_UPDATE_CNTL_HS_STATE |
                                       A6XX_SP_UPDATE_CNTL_DS_STATE | A6XX_SP_UPDATE_CNTL_GS_STATE |
                                       A6XX_SP_UPDATE_CNTL_FS_STATE | A6XX_SP_UPDATE_CNTL_GFX_UAV |
                                       A6XX_SP_UPDATE_CNTL_GFX_SHARED_CONST | A6XX_SP_UPDATE_CNTL_CS_BINDLESS(0x1f) |
                                       A6XX_SP_UPDATE_CNTL_GFX_BINDLESS(0x1f));
    o.reg(REG_A6XX_SP_VS_CONST_CONFIG,
          A6XX_SP_VS_CONST_CONFIG_CONSTLEN((vs.constlen + 3) & ~3u) | A6XX_SP_VS_CONST_CONFIG_ENABLED);
    o.reg(REG_A6XX_SP_HS_CONST_CONFIG, 0);
    o.reg(REG_A6XX_SP_DS_CONST_CONFIG, 0);
    o.reg(REG_A6XX_SP_GS_CONST_CONFIG, 0);
    o.reg(REG_A6XX_SP_PS_CONST_CONFIG,
          A6XX_SP_PS_CONST_CONFIG_CONSTLEN((fs.constlen + 3) & ~3u) | A6XX_SP_PS_CONST_CONFIG_ENABLED);
    o.reg(REG_A6XX_SP_VS_CONFIG, A6XX_SP_VS_CONFIG_ENABLED);
    o.reg(REG_A6XX_SP_HS_CONFIG, 0);
    o.reg(REG_A6XX_SP_DS_CONFIG, 0);
    o.reg(REG_A6XX_SP_GS_CONFIG, 0);
    o.reg(REG_A6XX_SP_PS_CONFIG, A6XX_SP_PS_CONFIG_ENABLED);

    o.reg(REG_A6XX_SP_VS_CNTL_0, A6XX_SP_VS_CNTL_0_HALFREGFOOTPRINT(vs.max_half_reg + 1) |
                                     A6XX_SP_VS_CNTL_0_FULLREGFOOTPRINT(vs.max_reg + 1) |
                                     A6XX_SP_VS_CNTL_0_BRANCHSTACK(bs_hw(vs.branchstack)) |
                                     (vs.mergedregs ? A6XX_SP_VS_CNTL_0_MERGEDREGS : 0));
    o.reg(REG_A6XX_SP_VS_INSTR_SIZE, vs.instrlen);
    o.reg(REG_A6XX_SP_VS_PROGRAM_COUNTER_OFFSET, 0);
    o.reg64(REG_A6XX_SP_VS_BASE, d.vs_iova);
    o.reg(REG_A6XX_SP_VS_PVT_MEM_PARAM, 0);
    o.reg64(REG_A6XX_SP_VS_PVT_MEM_BASE, 0);
    o.reg(REG_A6XX_SP_VS_PVT_MEM_SIZE, 0);
    o.reg(REG_A6XX_SP_VS_PVT_MEM_STACK_OFFSET, 0);
    o.reg(REG_A6XX_SP_PS_CNTL_0, A6XX_SP_PS_CNTL_0_HALFREGFOOTPRINT(fs.max_half_reg + 1) |
                                     A6XX_SP_PS_CNTL_0_FULLREGFOOTPRINT(fs.max_reg + 1) |
                                     A6XX_SP_PS_CNTL_0_BRANCHSTACK(bs_hw(fs.branchstack)) |
                                     A6XX_SP_PS_CNTL_0_THREADSIZE(fs.double_threadsize ? THREAD128 : THREAD64) |
                                     A6XX_SP_PS_CNTL_0_INOUTREGOVERLAP |
                                     (fs.mergedregs ? A6XX_SP_PS_CNTL_0_MERGEDREGS : 0));
    o.reg(REG_A6XX_SP_PS_INSTR_SIZE, fs.instrlen);
    o.reg(REG_A6XX_SP_PS_PROGRAM_COUNTER_OFFSET, 0);
    o.reg64(REG_A6XX_SP_PS_BASE, d.fs_iova);
    o.reg(REG_A6XX_SP_PS_PVT_MEM_PARAM, 0);
    o.reg64(REG_A6XX_SP_PS_PVT_MEM_BASE, 0);
    o.reg(REG_A6XX_SP_PS_PVT_MEM_SIZE, 0);
    o.reg(REG_A6XX_SP_PS_PVT_MEM_STACK_OFFSET, 0);
    o.xs_constants(SB6_VS_SHADER, CP_LOAD_STATE6_GEOM, vs, d.vs_iova);
    o.xs_constants(SB6_FS_SHADER, CP_LOAD_STATE6_FRAG, fs, d.fs_iova);
    o.reg(REG_A6XX_PC_CNTL, 0);

    /* tu6_emit_vpc: no stream out, then the position as the only output (loc 0, 4 components) */
    o.reg(REG_A6XX_VPC_SO_MAPPING_WPTR, 0);
    o.reg(REG_A6XX_VPC_SO_CNTL, 0);
    o.reg(REG_A6XX_PC_DGEN_SO_CNTL, 0);
    o.reg(REG_A6XX_SP_VS_OUTPUT_REG(0), A6XX_SP_VS_OUTPUT_REG_A_REGID(vs.out_regid) | A6XX_SP_VS_OUTPUT_REG_A_COMPMASK(0xf));
    o.reg(REG_A6XX_SP_VS_VPC_DEST_REG(0), A6XX_SP_VS_VPC_DEST_REG_OUTLOC0(0));
    o.reg(REG_A6XX_VPC_VS_CNTL, A6XX_VPC_VS_CNTL_STRIDE_IN_VPC(4) | A6XX_VPC_VS_CNTL_POSITIONLOC(0) |
                                    A6XX_VPC_VS_CNTL_PSIZELOC(0xff) | A6XX_VPC_VS_CNTL_EXTRAPOS(0));
    o.reg(REG_A6XX_VPC_VS_CLIP_CULL_CNTL, A6XX_VPC_VS_CLIP_CULL_CNTL_CLIP_DIST_03_LOC(0xff) |
                                              A6XX_VPC_VS_CLIP_CULL_CNTL_CLIP_DIST_47_LOC(0xff));
    o.reg(REG_A6XX_VPC_VS_CLIP_CULL_CNTL_V2, A6XX_VPC_VS_CLIP_CULL_CNTL_V2_CLIP_DIST_03_LOC(0xff) |
                                                 A6XX_VPC_VS_CLIP_CULL_CNTL_V2_CLIP_DIST_47_LOC(0xff));
    o.reg(REG_A6XX_GRAS_CL_VS_CLIP_CULL_DISTANCE, 0);
    o.reg(REG_A6XX_PC_VS_CNTL, A6XX_PC_VS_CNTL_STRIDE_IN_VPC(4));
    o.reg(REG_A6XX_SP_VS_OUTPUT_CNTL, A6XX_SP_VS_OUTPUT_CNTL_OUT(1));
    o.reg(REG_A6XX_VPC_VS_SIV_CNTL, A6XX_VPC_VS_SIV_CNTL_LAYERLOC(0xff) | A6XX_VPC_VS_SIV_CNTL_VIEWLOC(0xff) |
                                        A6XX_VPC_VS_SIV_CNTL_SHADINGRATELOC(0xff));
    o.reg(REG_A6XX_VPC_VS_SIV_CNTL_V2, A6XX_VPC_VS_SIV_CNTL_V2_LAYERLOC(0xff) | A6XX_VPC_VS_SIV_CNTL_V2_VIEWLOC(0xff) |
                                           A6XX_VPC_VS_SIV_CNTL_V2_SHADINGRATELOC(0xff));
    o.reg(REG_A6XX_GRAS_SU_VS_SIV_CNTL, 0);
    /* REPL_MODE for varyings with RECTLIST */
    o.reg(REG_A6XX_VPC_VARYING_INTERP_MODE(0), 0);
    o.reg(REG_A6XX_VPC_VARYING_REPLACE_MODE(0), 2 << 2 | 1 << 0);

    /* tu6_emit_vs (no multiview, no attributes), tu6_emit_hs/ds/gs without shaders */
    o.reg(REG_A6XX_PC_STEREO_RENDERING_CNTL,
          A6XX_PC_STEREO_RENDERING_CNTL_DISABLEMULTIPOS | A6XX_PC_STEREO_RENDERING_CNTL_VIEWS(1));
    o.reg(REG_A6XX_VFD_STEREO_RENDERING_CNTL,
          A6XX_VFD_STEREO_RENDERING_CNTL_DISABLEMULTIPOS | A6XX_VFD_STEREO_RENDERING_CNTL_VIEWS(1));
    o.reg(REG_A6XX_VFD_CNTL_0, A6XX_VFD_CNTL_0_FETCH_CNT(0) | A6XX_VFD_CNTL_0_DECODE_CNT(0));
    o.reg(REG_A6XX_VFD_CNTL_1, A6XX_VFD_CNTL_1_REGID4VTX(vs.in_regid) | A6XX_VFD_CNTL_1_REGID4INST(INV) |
                                   A6XX_VFD_CNTL_1_REGID4PRIMID(INV) | A6XX_VFD_CNTL_1_REGID4VIEWID(INV));
    o.reg(REG_A6XX_VFD_CNTL_2, A6XX_VFD_CNTL_2_REGID_HSRELPATCHID(INV) | A6XX_VFD_CNTL_2_REGID_INVOCATIONID(INV));
    o.w(gpu_ring::pkt4(REG_A6XX_VFD_CNTL_3, 2));
    o.w(A6XX_VFD_CNTL_3_REGID_DSRELPATCHID(INV) | A6XX_VFD_CNTL_3_REGID_TESSX(INV) | A6XX_VFD_CNTL_3_REGID_TESSY(INV) |
        A6XX_VFD_CNTL_3_REGID_DSPRIMID(INV));
    o.w(A6XX_VFD_CNTL_4_REGID_DSVIEWID(INV));
    o.reg(REG_A6XX_VFD_CNTL_5, A6XX_VFD_CNTL_5_REGID_GSHEADER(INV) | A6XX_VFD_CNTL_5_REGID_GSVIEWID(INV));

    /* tu6_emit_fs: no inputs, no system values, color 0 only */
    o.reg(REG_A6XX_VFD_CNTL_6, 0);
    o.reg(REG_A6XX_PC_PS_CNTL, 0);
    o.reg(REG_A6XX_SP_PS_INITIAL_TEX_LOAD_CNTL,
          A6XX_SP_PS_INITIAL_TEX_LOAD_CNTL_COUNT(0) | A6XX_SP_PS_INITIAL_TEX_LOAD_CNTL_IJ_WRITE_DISABLE);
    o.reg(REG_A6XX_SP_LB_PARAM_LIMIT, A6XX_SP_LB_PARAM_LIMIT_PRIMALLOCTHRESHOLD(7));
    o.reg(REG_A6XX_SP_REG_PROG_ID_0, A6XX_SP_REG_PROG_ID_0_FACEREGID(INV) | A6XX_SP_REG_PROG_ID_0_SAMPLEID(INV) |
                                         A6XX_SP_REG_PROG_ID_0_SAMPLEMASK(INV) | A6XX_SP_REG_PROG_ID_0_CENTERRHW(INV));
    o.reg(REG_A6XX_SP_REG_PROG_ID_1, A6XX_SP_REG_PROG_ID_1_IJ_PERSP_PIXEL(INV) |
                                         A6XX_SP_REG_PROG_ID_1_IJ_LINEAR_PIXEL(INV) |
                                         A6XX_SP_REG_PROG_ID_1_IJ_PERSP_CENTROID(INV) |
                                         A6XX_SP_REG_PROG_ID_1_IJ_LINEAR_CENTROID(INV));
    o.reg(REG_A6XX_SP_REG_PROG_ID_2, A6XX_SP_REG_PROG_ID_2_IJ_PERSP_SAMPLE(INV) |
                                         A6XX_SP_REG_PROG_ID_2_IJ_LINEAR_SAMPLE(INV) |
                                         A6XX_SP_REG_PROG_ID_2_XYCOORDREGID(INV) | A6XX_SP_REG_PROG_ID_2_ZWCOORDREGID(INV));
    o.reg(REG_A6XX_SP_REG_PROG_ID_3,
          A6XX_SP_REG_PROG_ID_3_LINELENGTHREGID(INV) | A6XX_SP_REG_PROG_ID_3_FOVEATIONQUALITYREGID(INV));
    o.reg(REG_A6XX_SP_PS_WAVE_CNTL, A6XX_SP_PS_WAVE_CNTL_THREADSIZE(fs.double_threadsize ? THREAD128 : THREAD64));
    o.reg(REG_A6XX_GRAS_CL_INTERP_CNTL, 0);
    o.reg(REG_A6XX_RB_INTERP_CNTL, 0);
    o.reg(REG_A6XX_RB_PS_INPUT_CNTL, A6XX_RB_PS_INPUT_CNTL_FRAGCOORDSAMPLEMODE(FRAGCOORD_CENTER));
    o.reg(REG_A6XX_RB_PS_SAMPLEFREQ_CNTL, 0);
    o.reg(REG_A6XX_GRAS_LRZ_PS_INPUT_CNTL, A6XX_GRAS_LRZ_PS_INPUT_CNTL_FRAGCOORDSAMPLEMODE(FRAGCOORD_CENTER));
    o.reg(REG_A6XX_GRAS_LRZ_PS_SAMPLEFREQ_CNTL, 0);
    for (uint32_t i = 0; i < 4; ++i) o.reg(REG_A6XX_VPC_VARYING_LM_TRANSFER_CNTL(i), ~0u);
    o.reg(REG_A6XX_VPC_PS_CNTL, A6XX_VPC_PS_CNTL_NUMNONPOSVAR(0) | A6XX_VPC_PS_CNTL_PRIMIDLOC(0xff) |
                                    A6XX_VPC_PS_CNTL_VIEWIDLOC(0xff));
    o.reg(REG_A6XX_SP_PS_OUTPUT_CNTL, A6XX_SP_PS_OUTPUT_CNTL_DEPTH_REGID(INV) |
                                          A6XX_SP_PS_OUTPUT_CNTL_SAMPMASK_REGID(INV) |
                                          A6XX_SP_PS_OUTPUT_CNTL_STENCILREF_REGID(INV));
    o.reg(REG_A6XX_SP_PS_OUTPUT_REG(0), A6XX_SP_PS_OUTPUT_REG_REGID(fs.out_regid));
    o.reg(REG_A6XX_SP_PS_OUTPUT_MASK, 0xf);
    o.reg(REG_A6XX_RB_PS_OUTPUT_CNTL, 0);
    o.reg(REG_A6XX_RB_PS_OUTPUT_MASK, 0xf);

    /* r3d_common: raster state */
    o.reg(REG_A6XX_GRAS_CL_CNTL, A6XX_GRAS_CL_CNTL_CLIP_DISABLE | A6XX_GRAS_CL_CNTL_VP_CLIP_CODE_IGNORE |
                                     A6XX_GRAS_CL_CNTL_VP_XFORM_DISABLE | A6XX_GRAS_CL_CNTL_PERSP_DIVISION_DISABLE);
    o.reg(REG_A6XX_GRAS_SU_CNTL, 0);
    o.reg(REG_A6XX_VPC_RAST_CNTL, A6XX_VPC_RAST_CNTL_MODE(POLYMODE6_TRIANGLES));
    o.reg(REG_A6XX_PC_DGEN_RAST_CNTL, A6XX_PC_DGEN_RAST_CNTL_MODE(POLYMODE6_TRIANGLES));
    o.reg(REG_A6XX_VPC_RAST_STREAM_CNTL, 0);
    o.reg(REG_A6XX_PC_RAST_STREAM_CNTL, 0);
    o.reg(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR(0), 0);
    o.reg(REG_A6XX_GRAS_SC_VIEWPORT_SCISSOR(0) + 1,
          A6XX_GRAS_SC_VIEWPORT_SCISSOR_BR_X(0x7fff) | A6XX_GRAS_SC_VIEWPORT_SCISSOR_BR_Y(0x7fff));
    o.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR(0), 0);
    o.reg(REG_A6XX_GRAS_SC_SCREEN_SCISSOR(0) + 1,
          A6XX_GRAS_SC_SCREEN_SCISSOR_BR_X(0x7fff) | A6XX_GRAS_SC_SCREEN_SCISSOR_BR_Y(0x7fff));
    o.reg(REG_A6XX_VFD_INDEX_OFFSET, 0);
    o.reg(REG_A6XX_VFD_INSTANCE_START_OFFSET, 0);
    /* tu6_emit_msaa: one sample */
    o.reg(REG_A6XX_TPL1_RAS_MSAA_CNTL, A6XX_TPL1_RAS_MSAA_CNTL_SAMPLES(MSAA_ONE));
    o.reg(REG_A6XX_TPL1_DEST_MSAA_CNTL, A6XX_TPL1_DEST_MSAA_CNTL_SAMPLES(MSAA_ONE) | A6XX_TPL1_DEST_MSAA_CNTL_MSAA_DISABLE);
    o.reg(REG_A6XX_GRAS_SC_RAS_MSAA_CNTL, A6XX_GRAS_SC_RAS_MSAA_CNTL_SAMPLES(MSAA_ONE));
    o.reg(REG_A6XX_GRAS_SC_DEST_MSAA_CNTL,
          A6XX_GRAS_SC_DEST_MSAA_CNTL_SAMPLES(MSAA_ONE) | A6XX_GRAS_SC_DEST_MSAA_CNTL_MSAA_DISABLE);
    o.reg(REG_A6XX_RB_RAS_MSAA_CNTL, A6XX_RB_RAS_MSAA_CNTL_SAMPLES(MSAA_ONE));
    o.reg(REG_A6XX_RB_DEST_MSAA_CNTL, A6XX_RB_DEST_MSAA_CNTL_SAMPLES(MSAA_ONE) | A6XX_RB_DEST_MSAA_CNTL_MSAA_DISABLE);

    /* r3d_setup: output, no blending, depth, stencil or LRZ */
    o.reg(REG_A6XX_SP_PS_MRT_CNTL, A6XX_SP_PS_MRT_CNTL_MRT(1));
    o.reg(REG_A6XX_RB_PS_MRT_CNTL, A6XX_RB_PS_MRT_CNTL_MRT(1));
    o.reg(REG_A6XX_SP_BLEND_CNTL, 0);
    o.reg(REG_A6XX_RB_BLEND_CNTL, A6XX_RB_BLEND_CNTL_SAMPLE_MASK(0xffff));
    o.reg(REG_A6XX_RB_DEPTH_PLANE_CNTL, 0);
    o.reg(REG_A6XX_RB_DEPTH_CNTL, 0);
    o.reg(REG_A6XX_GRAS_SU_DEPTH_CNTL, 0);
    o.reg(REG_A6XX_GRAS_SU_DEPTH_PLANE_CNTL, 0);
    o.reg(REG_A6XX_RB_STENCIL_CNTL, 0);
    o.reg(REG_A6XX_GRAS_SU_STENCIL_CNTL, 0);
    o.reg(REG_A6XX_RB_STENCIL_MASK, 0);
    o.reg(REG_A6XX_RB_STENCIL_WRITE_MASK, 0);
    o.reg(REG_A6XX_RB_STENCIL_REF_CNTL, 0);
    o.reg(REG_A6XX_SP_PS_MRT_REG(0), A6XX_SP_PS_MRT_REG_COLOR_FORMAT(FMT6_8_8_8_8_UNORM));
    o.reg(REG_A6XX_RB_MRT_CONTROL(0), A6XX_RB_MRT_CONTROL_COMPONENT_ENABLE(0xf));
    o.reg(REG_A6XX_RB_SRGB_CNTL, 0);
    o.reg(REG_A6XX_SP_SRGB_CNTL, 0);
    o.reg(REG_A6XX_GRAS_LRZ_CNTL, 0);
    o.reg(REG_A6XX_RB_LRZ_CNTL, 0);
    o.reg(REG_A6XX_GRAS_SC_CNTL, A6XX_GRAS_SC_CNTL_SINGLE_PRIM_MODE(NO_FLUSH) | A6XX_GRAS_SC_CNTL_CCUSINGLECACHELINESIZE(2));
    o.reg(REG_A6XX_RB_SAMPLE_COUNTER_CNTL, A6XX_RB_SAMPLE_COUNTER_CNTL_DISABLE);
    o.reg(REG_A6XX_RB_DITHER_CNTL, 0);

    /* r3d_run */
    o.w(gpu_ring::pkt7(CP_DRAW_INDX_OFFSET, 3));
    o.w(CP_DRAW_INDX_OFFSET_0_PRIM_TYPE(DI_PT_RECTLIST) | CP_DRAW_INDX_OFFSET_0_SOURCE_SELECT(DI_SRC_SEL_AUTO_INDEX) |
        CP_DRAW_INDX_OFFSET_0_VIS_CULL(IGNORE_VISIBILITY));
    o.w(1);
    o.w(2);

    /* FD_CCU_CLEAN_COLOR on A6XX (PC_CCU_FLUSH_COLOR_TS with a timestamp), then idle */
    o.w(gpu_ring::pkt7(CP_EVENT_WRITE, 4));
    o.w(CP_EVENT_WRITE_0_EVENT(PC_CCU_FLUSH_COLOR_TS));
    o.w(uint32_t(d.flush_iova));
    o.w(uint32_t(d.flush_iova >> 32));
    o.w(d.flush_value);
    o.w(gpu_ring::pkt7(CP_WAIT_FOR_IDLE, 0));
    return o.v;
}

void compare(const char *name, const a690draw::Shader &vs, const a690draw::Shader &fs, const a690draw::Draw &d) {
    const std::vector<uint32_t> ref = reference(vs, fs, d);
    std::vector<uint32_t> got(ref.size() + 64, 0xdeadbeef);
    const size_t n = a690draw::emit_draw(got.data(), got.size(), vs, fs, d);
    bool ok = n == ref.size();
    for (size_t i = 0; ok && i < n; ++i)
        if (got[i] != ref[i]) {
            std::printf("FAIL %s: word %zu is 0x%08x, Mesa 0x%08x\n", name, i, got[i], ref[i]);
            ok = false;
        }
    if (n != ref.size()) std::printf("FAIL %s: %zu dwords, Mesa %zu\n", name, n, ref.size());
    if (!ok) ++fails;
    else std::printf("PASS %s (%zu dwords)\n", name, n);
}

} // namespace

int main() {
    a690draw::Draw d{};
    d.vs_iova = 0x0000008010500000ull;
    d.fs_iova = 0x0000008010510000ull;
    d.rt = {0x0000008010540000ull, 32, 32, 128};
    d.flush_iova = 0x0000008010541000ull;
    d.flush_value = 4;
    compare("rect_green", gpu_rect_vs::kShader, gpu_green_fs::kShader, d);

    /* every field away from its fixture value: wider shaders, single threadsize, a larger odd target */
    static const uint32_t imm[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    a690draw::Shader vs = gpu_rect_vs::kShader, fs = gpu_green_fs::kShader;
    vs.instrlen = 1;
    vs.constlen = 6;
    vs.max_reg = 20;
    vs.max_half_reg = 3;
    vs.branchstack = 5;
    vs.mergedregs = false;
    vs.imm_vec4 = 4;
    vs.imm = imm;
    vs.imm_dwords = 9; /* cut at constlen: 2 of 3 vec4s fit */
    vs.in_regid = 0x05;
    vs.out_regid = 0x08;
    fs.constlen = 4;
    fs.max_reg = 7;
    fs.max_half_reg = 2;
    fs.branchstack = 70;
    fs.double_threadsize = false;
    fs.imm_vec4 = 1;
    fs.imm = imm;
    fs.imm_dwords = 2;
    fs.out_regid = 0x04;
    d.rt = {0x0000008010600000ull, 1920, 1080, 7680};
    d.flush_iova = 0x00000080ffff0008ull;
    d.flush_value = 0x12345678;
    compare("wide_program", vs, fs, d);

    if (fails) return 1;
    std::printf("PASS gpu_a690_draw_ref\n");
    return 0;
}
