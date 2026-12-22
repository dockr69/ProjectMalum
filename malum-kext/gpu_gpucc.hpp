#pragma once
/* SC8280XP GPU clocks (GCC GPU branches, GPUCC branches and the GMU/hub roots) and the CX GDSC, KPI-free behind
 * an MMIO Env (host tests: tests/test_q8b_gpu.py).
 *
 * Ported from PureDarwin PDDRMmsm pd_msm_gpucc8280.c (sGccClocks, sGpuccClocks, cc_enable, cc_set_rate,
 * cc_get_rate, gdsc_on), commit 6c726b7b339d3bf6b71544f23198d8774e521647, src/Kernel/Extensions/PDDRMmsm/.
 * Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause OR MIT (used under MIT).
 * Policy as the source: only 200 MHz on the two roots; the GX GDSC is the GMU's to switch. Stricter: get_rate
 * accepts only the CFG value belonging to that root (the source takes either root's). Not board-verified. */

#include <stddef.h>
#include <stdint.h>

namespace malum::gpucc {

enum : int { kOk = 0, kInval = -22, kTimeout = -60 };
enum class Block : uint8_t { Gcc, Gpucc };

struct Mmio {
    void *ctx;
    uint32_t (*rd)(void *ctx, Block b, uint32_t off);
    void (*wr)(void *ctx, Block b, uint32_t off, uint32_t v);
    void (*delay_us)(void *ctx, uint32_t us);
};

/* Clock ids as the board DTB uses them (dt-bindings), plus two roots no node names. */
enum : uint32_t {
    GCC_DDRSS_GPU_AXI = 0x25, GCC_GPU_MEMNOC_GFX = 0x4d, GCC_GPU_SNOC_DVM_GFX = 0x4e,
    GPUCC_AHB = 0x02, GPUCC_CX_GMU = 0x05, GPUCC_HUB_AON = 0x0e, GPUCC_HUB_CX_INT = 0x10,
    GPUCC_HLOS1_VOTE_SMMU = 0x13, GPUCC_GMU_CLK_SRC = 0x100, GPUCC_HUB_CLK_SRC = 0x101,
};

struct Clock {
    uint32_t id;
    Block block;
    bool rcg;      /* a root (CMD_RCGR at reg, CFG_RCGR at reg + 4), else a branch (CBCR at reg) */
    uint32_t reg;
    uint32_t root; /* the root a branch's rate comes from, 0 = none */
};
/* nullptr for an id neither table describes. */
const Clock *find(Block b, uint32_t id) noexcept;

inline constexpr uint32_t kRate200M = 200000000, kRateXo = 19200000;
inline constexpr uint32_t kHubCfg200M = 0x505, kGmuCfg200M = 0x602;

/* Branch on (CBCR bit 0, then CLK_OFF bit 31 clear within 2 ms); roots need nothing. */
int enable(const Mmio &m, const Clock &c) noexcept;
/* Branch off (CBCR bit 0 clear, then CLK_OFF within 2 ms); kOk at once when it is off already; roots: kOk.
 * Malum's, for the recovery (Linux: clk_bulk_disable_unprepare in a6xx_gmu_stop, the SMMU's runtime suspend). */
int disable(const Mmio &m, const Clock &c) noexcept;
/* Sets a branch's root to `rate` (only 200 MHz): GPLL0 vote, CFG, update, bounded wait. */
int set_rate(const Mmio &m, const Clock &c, uint32_t rate) noexcept;
/* 200 MHz, the 19.2 MHz crystal (CFG 0, the handoff state), or 0 when unknown / no root. */
uint32_t get_rate(const Mmio &m, const Clock &c) noexcept;

inline constexpr uint32_t kCxGdscr = 0x106c, kCxGdscStatus = 0x1540;
/* CX GDSC on: clear COLLAPSE, wait up to 10 ms for PWR_ON in the status word; kOk at once when already on. */
int cx_gdsc_on(const Mmio &m) noexcept;
/* CX GDSC collapse: set COLLAPSE, wait up to `total_us` for PWR_ON to clear in the status word; kOk at once when
 * it is collapse-requested and off already. The GDSC is votable (the GMU votes too), so kTimeout is possible
 * and the caller decides (Linux's recovery logs "cx gdsc didn't collapse" after 1 s and goes on). */
int cx_gdsc_off(const Mmio &m, uint32_t total_us) noexcept;

} // namespace malum::gpucc
