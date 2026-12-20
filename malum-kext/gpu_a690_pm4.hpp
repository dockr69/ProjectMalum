// SPDX-License-Identifier: MIT
#pragma once
/* Shared pieces of the A690 indirect-buffer builders (gpu_a690_cs, gpu_a690_draw): a bounded PM4 writer and
 * the FD690 raw_magic_regs every IB restores first. Freestanding and KPI-free. */

#include <stddef.h>
#include <stdint.h>

#include "gpu_ring.hpp"

namespace ravyn::a690pm4 {

/* Bounded writer: once it overflows every later write is dropped and overflow stays set. */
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
        w(gpu_ring::pkt4(r, 1));
        w(v);
    }
    void reg64(uint32_t r, uint64_t v) {
        w(gpu_ring::pkt4(r, 2));
        w(uint32_t(v));
        w(uint32_t(v >> 32));
    }
    void pkt(uint32_t opcode, uint32_t v) {
        w(gpu_ring::pkt7(opcode, 1));
        w(v);
    }
    size_t done() const { return overflow ? 0 : n; }
};

/* FD690 raw_magic_regs (Mesa freedreno_devices.py), in table order */
struct Magic {
    uint32_t reg, value;
};
inline constexpr Magic kMagic[] = {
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

inline void emit_magic(Writer &o) {
    for (const Magic &m : kMagic) o.reg(m.reg, m.value);
}

/* PM4 opcodes shared by both builders */
inline constexpr uint32_t CP_WAIT_FOR_IDLE = 0x26, CP_SET_MARKER = 0x65;
inline constexpr uint32_t SP_MODE_CNTL = 0xab00, ISAMMODE_GL = 2;
inline constexpr uint32_t kSpModeCntl = 1u /* constant demotion */ | ISAMMODE_GL << 1;

} // namespace ravyn::a690pm4
