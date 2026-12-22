// SPDX-License-Identifier: MIT
#pragma once
/* One sysmem draw on the A690 as an indirect buffer: a two-vertex RECTLIST with no vertex attributes and no
 * varyings, the vertex shader writing window coordinates (viewport transform, clipping and perspective
 * division off), the fragment shader writing color 0 into a linear RGBA8 UNORM render target. The state is
 * what turnip programs on an A6XX: its one-time init (tu_cmd_buffer.cc tu_init_hw, tu6_init_static_regs), then
 * the r3d blit path (tu_clear_blit.cc r3d_setup / r3d_common / r3d_dst_buffer, tu6_sysmem_render_begin), single
 * sample, no depth, stencil, blending or LRZ. The IB ends with a CCU color flush (its timestamp lands at
 * flush_iova) and a wait for idle.
 *
 * Freestanding and KPI-free; registers, fields and packets are checked word for word against Mesa's generated
 * a6xx headers by tests/gpu_a690_draw_ref.cpp. */

#include <stddef.h>
#include <stdint.h>

namespace malum::a690draw {

inline constexpr uint32_t kInvalidReg = 0xfc;
inline constexpr uint32_t kMaxTargetDim = 16384;

/* What air2ir3 reports about a vertex or fragment shader (its .vs.json / .fs.json), plus the code. */
struct Shader {
    const uint32_t *code;
    uint32_t code_dwords; /* sizedwords */
    uint32_t instrlen;    /* INSTR_SIZE units (128 bytes) */
    uint32_t constlen;    /* vec4; 0 for a shader without constants */
    int32_t max_reg, max_half_reg;
    uint32_t branchstack;
    bool double_threadsize, mergedregs;
    uint32_t imm_vec4;
    const uint32_t *imm;
    uint32_t imm_dwords;
    uint32_t in_regid;  /* VS: the vertex id; FS: kInvalidReg (no inputs) */
    uint32_t out_regid; /* VS: the position (4 components); FS: color 0 (4 components) */
};

/* A linear RGBA8 UNORM render target. */
struct Target {
    uint64_t iova;  /* 64-byte aligned */
    uint32_t width, height;
    uint32_t pitch; /* bytes, 64-byte multiple, >= width * 4 */
};

struct Draw {
    uint64_t vs_iova, fs_iova; /* the code, 128-byte aligned */
    Target rt;
    uint64_t flush_iova;       /* the CCU flush timestamp, 8-byte aligned */
    uint32_t flush_value;
};

/* Writes the IB into ib[0..cap); returns its length in dwords, 0 on invalid input or when it does not fit. */
size_t emit_draw(uint32_t *ib, size_t cap, const Shader &vs, const Shader &fs, const Draw &d) noexcept;

} // namespace malum::a690draw
