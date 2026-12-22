#pragma once
/* A690 (SC8280XP) GPU register programming as data: the hw_init write sequence and the CP register protection
 * table, KPI-free so the host tests read them (tests/test_q8b_gpu.py) and a later spike only executes them.
 *
 * Ported from PureDarwin PDDRMmsm pd_msm_a6xx.c (a6xx_hw_init, sProtect, sHwcg, sAddrModeCntl, sBicubic),
 * commit 6c726b7b339d3bf6b71544f23198d8774e521647, src/Kernel/Extensions/PDDRMmsm/.
 * Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause OR MIT (used under MIT).
 * Values cross-checked against upstream Linux in docs/research/2026-12-19-pddrmmsm-a690-audit.md; no Linux
 * table is copied. X13s-observed values; not Q8B board-verified. One deviation from the source: the UCHE trap
 * base, write-through base and write range max take Linux's values (top of the TTBR1 half, which Malum's GPU
 * address layout shares with Linux), not PDDRMmsm's top-of-the-TTBR0-half ones. */

#include <stddef.h>
#include <stdint.h>

namespace malum::a690 {

enum class Win : uint8_t { Gpu, Gmu };

/* `word` is the register's dword index in GPU space; GMU registers carry their GPU-space word too (0x1a800 and
 * up), byte_offset() turns either into an offset from its own window's base. */
struct RegWrite {
    Win win;
    uint32_t word;
    uint32_t value;
};

inline constexpr uint32_t kGmuWindowWord = 0x1a800;
inline constexpr uint32_t kCpProtectCntl = 0x084f, kCpProtect0 = 0x0850, kCpProtectSlots = 48;
inline constexpr uint32_t kRbbmSecvidTrustCntl = 0xf400; /* zap-less fallback, never part of hw_init */

inline constexpr uint32_t byte_offset(const RegWrite &w) noexcept {
    return (w.win == Win::Gmu ? w.word - kGmuWindowWord : w.word) * 4u;
}

/* CP_PROTECT word: [31] no read or write (else writes only are blocked), [30:18] count of further words, [17:0]
 * the first register word: the span is base .. base + len. */
struct ProtectSpan {
    uint32_t base, len;
    bool no_read;
};
inline constexpr ProtectSpan decode_protect(uint32_t v) noexcept {
    return ProtectSpan{v & 0x3ffffu, (v >> 18) & 0x1fffu, (v >> 31) != 0};
}

/* The protect entries in table order; the last one goes to slot kCpProtectSlots - 1 and, with CNTL bit 3,
 * covers the rest of the register space. */
extern const uint32_t kProtect[35];
inline constexpr uint32_t protect_slot(size_t i) noexcept {
    return i + 1 == sizeof(kProtect) / sizeof(kProtect[0]) ? kCpProtect0 + kCpProtectSlots - 1
                                                           : kCpProtect0 + static_cast<uint32_t>(i);
}

/* The whole hw_init sequence in PDDRMmsm's order, 64-bit registers as low then high word. Returns the number of
 * writes; 0 when `cap` is too small (nothing partial is meaningful to execute). */
size_t hw_init_sequence(RegWrite *out, size_t cap) noexcept;
inline constexpr size_t kHwInitWrites = 148;

} // namespace malum::a690
