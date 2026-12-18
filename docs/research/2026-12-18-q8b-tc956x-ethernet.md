# Q8B Ethernet: TC956x / QPS615 facts for a Malum driver

Research note (2026-12-18). Facts only, from public Linux patch postings and the Radxa schematic; no code taken.
None of this is board-verified yet. The Linux series is an RFC (v2), not merged.

Sources: [PATCH net-next 11/12] misc: tc956x_pci (lkml.iu.edu/2605.0/00607.html), v2 11/14
(lkml.rescloud.iu.edu/hypermail/linux/kernel/2606.0/09767.html), cover letter
(lists.infradead.org/pipermail/linux-arm-kernel/2026-May/1130012.html), riscstar/linux tc956x/stmmac-v1
dwmac-tc956x.c, Armbian sc8280xp-edge patches 0020-0035/0080, Radxa Dragon Q8B schematic v1.30 (pages 45-48).

## Board

- QPS615 (Toshiba TC956x, switch PCI `1179:0623`) on `pcie3a` (x2), I2C `i2c21` 0x77, RESX GPIO 108.
- Two internal MAC functions `1179:0220` (function 0 = eMAC0 + common resources, function 1 = eMAC1).
- PHYs: Qualcomm QEP8121 (QCA8081-compatible, `ethernet-phy-id004d.d101`, MDIO address 0x1c), SGMII, resets on
  TC956x GPIO 0/1 (assert 11 ms, deassert 70 ms), power `vcc_1v05` (pmc8280c GPIO 4). Not RTL8261.

## Function 0 (common)

- BAR0: bridge config with the TAMAP (AXI-to-PCIe address translation). BAR4: SFR space (everything else).
- TAMAP slave 0 at BAR0 + 0x0800, stride 0x20, 4 entries: SRC_LO +0x00, SRC_HI +0x04, TRSL_LO +0x08,
  TRSL_HI +0x0c, TRSL_PARAM +0x10. ATR size field 35 (2^36). AXI 0x10_0000_0000 maps to PCIe 0x0: every DMA and
  descriptor address the MAC sees is host PA + 0x10_0000_0000 (`TC956X_SLV00_SRC_ADDR`), DMA width 36 bits.
- Clock/reset (regmap base 0x1000 in BAR4): CLKCTRL0 +0x04, RSTCTRL0 +0x08, CLKCTRL1 +0x0c, RSTCTRL1 +0x10.
  Common bits: MCU 0, MCU1 1, INTC 4, SRAM clk 13, UART0 16, MSIGEN 18, PLL clk 24, SGMII clk 25, REFCLKO 26.
  MCU, INTC, UART0 stay in reset (Cortex-M3 unused, no firmware).
- GPIO block BAR4 0x1200-0x1214 (PHY resets).
- NCID at 0x0000 (revision bits 7:0).

## Per MAC

- XGMAC 3.01 (close to dwxgmac2 2.20) at BAR4 + 0x40000 (MAC0) / 0x48000 (MAC1).
- EMAC_CTL BAR4 0x1070 / 0x1074: speed select bits 3:0 (SGMII 2500M 4, 1000M 5, 100M 6, 10M 7), PHY interface
  bits 5:4, INV_SGM_SIG_DET bit 6, LPIHWCLKEN bit 8, INIT_DONE bit 21.
- Per-MAC reset bits (RSTCTRL0 for MAC0, RSTCTRL1 for MAC1): MAC 7, PMA 30, XPCS 31. Clocks: TX 7, RX 14,
  125M 29, 312.5M 30, ALL 31, RMII 15 (eMAC1 only).
- XPCS at MAC base + 0x3a00, indirect through DW_VR_CSR_VIEWPORT (register shift 2). PMA at MAC base + 0x4000
  (CML_GL_PM_CFG0 0x01b8, HWT_REFCK_R_EN 0x1080, HWT_REFCK_TERM_EN 0x1090, COMM_CFG_0_1 0x1888; init moves the
  reference clock from C0_REFCK to CLK_REF_I). Speed changes re-run the PMA init.
- MDIO through the MAC (`snps,dwmac-mdio`), CSR clock range 0 (MDC = 125 MHz / 62).
- Queues: 8 RX / 8 TX in hardware; Linux uses 4 each (only 0-3 carry ordinary traffic). PBL 32 with pblx8,
  46 KB RX and TX FIFOs. Known XGMAC 3.01 erratum on the RX ring length.
- Interrupts: one MSI per function, demultiplexed by MSIGEN at BAR4 0xf000 (MAC0) / 0xf100 (MAC1):
  MSI_OUT_EN +0x00, MSI_MASK_CLR +0x0c, MSI_INT_STS +0x10. Sources: LPI 0, PMT 1, EVENT 2, TX0 3 (TX n = 3+n),
  RX0 11 (RX n = 11+n), XPCS 19, PHY 20, PF mailbox 21, MSIREQ pulse 24.

## Open

- BAR sizes; whether UEFI leaves the switch powered and enumerated (gate G10 lists class-02 functions).
- MAC address source (Armbian 0031 reads it from firmware/EEPROM).
- The 1G link fix Armbian carries for this board (0035 "select MAC speed before the first ...").
