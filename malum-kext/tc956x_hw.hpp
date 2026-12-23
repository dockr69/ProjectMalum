#pragma once
/* Toshiba TC956x (QPS615) Ethernet bridge behind MalumQ8BEthernet. No KPI calls: register access, DMA memory,
 * cache maintenance and delays come in through Env, so tests/tc956x_driver.cpp runs the code against a
 * register model. Register facts: docs/research/2026-12-18-q8b-tc956x-ethernet.md (Linux RFC v2 tc956x_pci,
 * gpio-tc956x, dwmac-tc956x; facts only). None of it is board-verified. */

#include <stdint.h>

namespace malum::tc956x {

struct Mmio {
    uint32_t (*rd)(uint32_t off) noexcept;
    void (*wr)(uint32_t off, uint32_t v) noexcept;
};

/* Physically contiguous and 4 KiB aligned; pa is the host physical address (the MAC sees pa + kAxiPcieOffset). */
struct DmaArea {
    uint8_t *va;
    uint64_t pa;
    uint32_t bytes;
};

struct Env {
    Mmio bar0, bar4;
    DmaArea dma;
    void (*sync)(void *va, uint32_t len) noexcept; /* clean+invalidate to the point of coherency */
    void (*delay_us)(uint32_t us) noexcept;
    /* optional: SerDes state after each bring-up step, for the log */
    void (*trace)(const char *step, uint32_t port, const uint32_t v[8]) noexcept = nullptr;
};

/* TAMAP slave 0 maps AXI [kAxiPcieOffset, +2^36) to PCIe 0: every DMA address the MAC sees is host PA + this. */
inline constexpr uint64_t kAxiPcieOffset = 0x10'0000'0000ULL;

/* BAR0: TAMAP, four entries */
inline constexpr uint32_t kTamap = 0x0800, kTamapStride = 0x20;
inline constexpr uint32_t kTamapSrcLo = 0x00, kTamapSrcHi = 0x04, kTamapTrslLo = 0x08, kTamapTrslHi = 0x0c,
                          kTamapTrslParam = 0x10;
inline constexpr uint32_t kTamapAtrImpl = 1u, kTamapAtrSize = 35u; /* window of 2^(size + 1) bytes, bits 6:1 */

/* BAR4 (SFR). Index [n] is function/MAC n. Clock bits: 1 = running; reset bits: 1 = held in reset. */
inline constexpr uint32_t kNcid = 0x0000; /* bits 7:0 revision */
inline constexpr uint32_t kClkCtrl[2] = {0x1004, 0x100c}, kRstCtrl[2] = {0x1008, 0x1010};
inline constexpr uint32_t kBitMcu = 0, kBitMcu1 = 1, kBitIntc = 4, kBitSram = 13, kBitUart0 = 16, kBitMsigen = 18,
                          kBitPll = 24, kBitSgmii = 25, kBitRefclko = 26;
inline constexpr uint32_t kGpioIn0 = 0x1200, kGpioEn0 = 0x1208, kGpioOut0 = 0x1210; /* EN: 1 = input */
inline constexpr uint32_t kPhyResetGpios = 0x3u; /* GPIO 0 and 1, active low (Q8B schematic) */
inline constexpr uint32_t kPhyResetAssertUs = 11000, kPhyResetDeassertUs = 70000;
inline constexpr uint32_t kEmacCtl[2] = {0x1070, 0x1074}; /* PHY interface glue: speed select, INIT_DONE */
inline constexpr uint32_t kMacBase[2] = {0x40000, 0x48000};  /* XGMAC, XPCS at +0x3a00, PMA at +0x4000 */
inline constexpr uint32_t kMsigen[2] = {0xf000, 0xf100};
inline constexpr uint32_t kMsiOutEn = 0x00, kMsiMaskClr = 0x0c, kMsiIntSts = 0x10;

struct Tamap {
    uint32_t src_lo, src_hi, trsl_lo, trsl_hi, trsl_param;
};

/* Function 0 bring-up in Linux tc956x_pci's order: MCU/INTC/UART0 held in reset and their clocks (with SRAM,
 * PLL, SGMII, REFCLKO) off, MSIGEN off; TAMAP entry 0 programmed and 1..3 cleared; MSIGEN on with every
 * output masked (the driver polls); then both PHYs through reset. False, with nothing written, when the
 * function reads back all ones. Function 1 must not start before this returned true. */
bool common_init(const Env &fn0) noexcept;
bool common_ready() noexcept;
uint32_t common_revision() noexcept;
/* TAMAP entry 0 as common_init found it, for the log: firmware that set its own window is worth knowing about. */
Tamap common_prior_tamap() noexcept;

} // namespace malum::tc956x
