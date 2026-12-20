// SPDX-License-Identifier: MIT
#pragma once
/* One compute dispatch on the A690 as an indirect buffer: the minimal state Mesa's computerator programs on an
 * A6XX with LPAC (a660 family), the shader, its constants (driver parameters and immediates), 32-bit buffer
 * UAVs, the grid, then CP_EXEC_CS and a wait for idle. The kernel ring's submission (gpu_ring::emit_submit)
 * runs the IB and its CACHE_FLUSH_TS fence makes the UAV writes visible.
 *
 * Freestanding and KPI-free; register offsets, fields and packet opcodes are checked word for word against
 * Mesa's generated a6xx headers by tests/gpu_a690_cs_ref.cpp. */

#include <stddef.h>
#include <stdint.h>

namespace ravyn::a690cs {

inline constexpr int kOk = 0, kInval = -22;
inline constexpr uint32_t kInvalidReg = 0xfc;
inline constexpr uint32_t kDescDwords = 16; /* one UAV descriptor */
inline constexpr uint32_t kMaxUavs = 8;
inline constexpr uint32_t kInstrCacheSize = 127; /* a6xx_gen4: instructions preloaded by CP_LOAD_STATE6 */
inline constexpr uint32_t kMaxUboRanges = 4;

/* A constant-buffer range ir3 pushed into the constant file: bytes [start, end) of UBO `block` go to constants
 * from byte `offset` (ir3_ubo_range; all three 16-byte aligned). */
struct UboRange {
    uint32_t block, offset, start, end;
};

/* What air2ir3 reports about a compute shader (its .cs.json), plus the code. */
struct Program {
    const uint32_t *code;
    uint32_t code_dwords;       /* sizedwords */
    uint32_t instrlen;          /* SP_CS_INSTR_SIZE units (128 bytes) */
    uint32_t constlen;          /* vec4 */
    int32_t max_reg, max_half_reg;
    uint32_t branchstack;       /* the compiler's value; the hardware field is derived */
    bool double_threadsize, mergedregs;
    uint32_t local_id_regid, wg_id_regid; /* kInvalidReg when unused */
    uint16_t local_size[3];
    uint32_t shared_size;       /* bytes */
    uint32_t pvtmem_size;       /* must be 0: no private memory yet */
    uint32_t driver_params_vec4, driver_params_size_vec4; /* size 0: none */
    uint32_t imm_vec4;
    const uint32_t *imm;
    uint32_t imm_dwords;
    uint32_t num_uavs;
    uint32_t num_ubo_ranges; /* pushed ranges; UBOs read through descriptors (num_ubos) are not supported */
    UboRange ubo[kMaxUboRanges];
};

struct Dispatch {
    uint64_t shader_iova; /* the code, 128-byte aligned */
    uint64_t desc_iova;   /* num_uavs descriptors from uav_descriptor(), 64-byte aligned */
    uint32_t grid[3];     /* workgroups; 0 ends the dimension count */
    uint64_t ubo_iova[kMaxUboRanges]; /* by UBO block; 16-byte aligned */
};

/* A linear R32_UINT buffer view (Mesa fdl6_buffer_view_init, struct size 1 texel, no SSBO emulation). */
int uav_descriptor(uint32_t out[kDescDwords], uint64_t iova, uint32_t bytes) noexcept;

/* Writes the IB into ib[0..cap); returns its length in dwords, 0 on invalid input or when it does not fit. */
size_t emit_dispatch(uint32_t *ib, size_t cap, const Program &p, const Dispatch &d) noexcept;

/* The hardware's branch-stack field: align(min(branchstack, 64), 2) (ir3_shader_branchstack_hw). */
inline constexpr uint32_t branchstack_hw(uint32_t b) noexcept { return ((b < 64 ? b : 64) + 1u) & ~1u; }

} // namespace ravyn::a690cs
