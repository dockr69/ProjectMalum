#pragma once
/* A690 GMU boot as data: RSCC/PDC programming, the register writes up to the CM3 reset, the HFI messages after
 * it, and the GPU OOB bits. KPI-free; a later spike executes it (poll FW_INIT_RESULT == kFwInitDone between
 * the writes and the messages). Host tests: tests/test_q8b_gpu.py.
 *
 * Ported from PureDarwin PDDRMmsm pd_msm_a6xx_gmu.c (sRscc, gmu_rscc_init, a6xx_gmu_start, sPerfTable,
 * sBwTable, a6xx_gmu_oob_gpu), commit 6c726b7b339d3bf6b71544f23198d8774e521647,
 * src/Kernel/Extensions/PDDRMmsm/. Copyright (c) 2026 The PureDarwin Project,
 * SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause OR MIT (used under MIT).
 * X13s-observed values (audit 1.1/1.5 confirms them against upstream; PWR_COL_CP_MSG and the GBIF_SCACHE words
 * are hardcoded where upstream computes them, audit 4.3/4.8). Not board-verified. */

#include <stddef.h>
#include <stdint.h>

namespace malum::gmu {

enum class Win : uint8_t { Gpu, Gmu, Rscc, Pdc };
/* `off` is the byte offset in its window (GMU: from GPU word 0x1a800). */
struct Write {
    Win win;
    uint32_t off;
    uint32_t value;
};

/* RSCC sequencer and PDC enable; once per power-up. */
inline constexpr size_t kRsccWrites = 19;
extern const Write kRscc[kRsccWrites];

/* Interrupt masks, boot config, HFI table address, AHB fence, SFR, GBIF QSB, caches, then CM3 reset pulse. */
inline constexpr size_t kBootWrites = 25;
extern const Write kBoot[kBootWrites];
inline constexpr uint32_t kFwInitResultOff = (0x1f81c - 0x1a800) * 4, kFwInitDone = 0x100;
inline constexpr uint32_t kHfiCtrlInitOff = (0x1f986 - 0x1a800) * 4;
/* After HFI_CTRL_INIT: wait for HFI_CTRL_STATUS bit 0 (upstream: 100 us polls, 10 ms; PDDRMmsm only logs it). */
inline constexpr uint32_t kHfiCtrlStatusOff = (0x1f980 - 0x1a800) * 4;

/* Wait budgets (poll interval, total), upstream a6xx_gmu.c / a6xx_hfi.c / adreno_gpu.h [oss]. */
struct Budget {
    uint32_t poll_us, total_us;
};
inline constexpr Budget kFwInitBudget{100, 100000};     /* CM3_FW_INIT_RESULT */
inline constexpr Budget kHfiStatusBudget{100, 10000};   /* HFI_CTRL_STATUS */
inline constexpr Budget kOobBudget{100, 10000};         /* GPU OOB granted */
inline constexpr Budget kCxIdleBudget{100, 100000};     /* AO_GPU_CX_BUSY_STATUS settles */
inline constexpr Budget kGpuIdleBudget{10, 1000000};    /* ring drained / GPU idle (ADRENO_IDLE_TIMEOUT) */

/* After HFI_CTRL_INIT: perf table, bandwidth table, core firmware start, feature control; then the interrupt
 * writes in kAfterInit; then the GX vote; then kScache. */
struct Msg {
    uint32_t id;
    const uint32_t *payload;
    uint32_t n;
};
inline constexpr size_t kInitMsgs = 4;
extern const Msg kInit[kInitMsgs];
extern const Write kAfterInit[2];
extern const Msg kVote; /* ack type 1, GX level 8 (690 MHz), bandwidth 0 */
extern const Msg kVoteIdle; /* the same for level 1, 270 MHz: the lowest that keeps GX on */
extern const Write kScache[2];

/* This firmware's GPU OOB: bit 30 requests, bit 31 is granted and releases (a6xx_gmu.xml's 18/26 do not apply). */
inline constexpr uint32_t kOobGpuRequest = 1u << 30, kOobGpuGranted = 1u << 31, kOobGpuRelease = 1u << 31;

} // namespace malum::gmu
