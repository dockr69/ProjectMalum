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

## Addendum 2026-12-19 (Linux RFC v2, lkml.rescloud.iu.edu 2606.0: 09767 tc956x_pci, 09763 gpio-tc956x,
## 09754 dwxgmac2 3.01a, 09761 dwmac-tc956x, 09755 rb3gen2 DT; riscstar tc956x/stmmac-v1 dwmac-tc956x.c)

- Function 0 init order (tc956x_pci): assert resets MCU 0, MCU1 1, INTC 4, UART0 16 (RSTCTRL0, 1 = in reset);
  disable clocks MCU 0, SRAM 13, PLL 24, SGMII 25, REFCLKO 26, INTC 4, UART0 16 (CLKCTRL0, 1 = running);
  MSIGEN reset asserted and clock off; read NCID; program the TAMAP; MSIGEN clock on, then reset released.
  Nothing in tc956x_pci enables SRAM/PLL/SGMII/REFCLKO: "the only IP block we currently use is MSIGEN".
  Read-modify-write of single bits. No delays or polls.
- TAMAP entry 0: SRC_LO = ATR_IMPL (bit 0) | ATR_SIZE 35 in bits 6:1 (= 0x47), SRC_HI = 0x10, TRSL_LO/HI = 0,
  TRSL_PARAM = 0 (TRSL_ID 0 = PCIe TX/RX). Entries 1-3 all zero.
- GPIO (offsets from BAR4 0x1200, stride 4, two banks): IN 0x1200/0x1204, EN 0x1208/0x120c (1 = input,
  0 = output), OUT 0x1210/0x1214; GPIO n = bit n % 32 of bank n / 32; 37 GPIOs; 2-3 reserved (downstream
  PCIe resets), 20-21 reserved.
- PHY reset (rb3gen2 DT, one QCA8081 at 0x1c): GPIO 1, active low, assert 11 ms, deassert 70 ms. The Q8B
  schematic routes its two PHY resets to GPIO 0 and 1.
- Per MAC (dwmac-tc956x): bring-up = clocks TX 7, RX 14, ALL 31 (+ RMII 15 for MAC1) on; EMAC_CTL speed;
  MAC reset 7 released; PMA init; XPCS reset 31 released. PMA init: PMA reset 30 asserted; PMA+0x01b8 = 0;
  for i in 0..4: PMA+0x1080+0x14i = 0, PMA+0x1090+0x14i = 0, PMA+0x1888+8i = 0x0001EF04; PMA reset released;
  poll EMAC_CTL INIT_DONE (bit 21), 50 us steps, 1 s limit. Speed changes repeat EMAC_CTL + PMA init. EMAC_CTL
  PHY_INF_SEL (5:4) = 1 (PCS clock to PHY), INV_SGM_SIG_DET (6) cleared, LPIHWCLKEN (8) set.
- XGMAC 3.01a: only difference from 2.10 is the RX ring length write: DMA_CH_RxDESC_RING_LEN (0x3134 + 0x80n)
  = RDRL (15:0) | OWRQ (25:24) = 3 (erratum: at most 3 outstanding writes). DMA width 36, PBL 32 with pblx8,
  4 RX / 4 TX queues, 32 KiB FIFOs each, MDIO CSR clock range 0, force store-and-forward.
- MSIGEN: MSI_OUT_EN cleared at init.
- MDIO (stmmac_mdio.c, XGMAC >= 2.20): ADDR 0x200, DATA 0x204, C22P 0x220. C22 on any address: C22P =
  BIT(phy), ADDR = phy << 16 | reg; C45: clear BIT(phy) in C22P, ADDR = phy << 16 | reg | dev << 21. DATA: BUSY
  22, SADDR 18 (C22 writes), CMD 17:16 (read 3, write 1), CR 21:19, data 15:0; poll BUSY 100 us / 10 ms.
- XPCS (pcs-xpcs-plat, 32-bit indirect): csr = mmd << 16 | reg; page csr[20:8] to the viewport at 0xff << 2,
  data at csr[7:0] << 2. Soft reset: VEND2 (31) BMCR = RESET, poll 50 ms / 600 ms. SGMII out of band:
  BMCR AN off; AN_CTRL 0x8001 PCS_MODE (2:1) = 2, TX_CONFIG (3) = 0 (MAC side); DIG_CTRL1 0x8000 2G5_EN (2) and
  MAC_AUTO_SW (9) cleared; AN_INTR_STS 0x8002 = 0; on link up BMCR = fixed speed/duplex. 2500BASE-X: DIG_CTRL1
  2G5_EN set, MAC_AUTO_SW cleared; BMCR AN and SPEED100 cleared, SPEED1000 set.
- XGMAC core/DMA (dwxgmac2.h): TX_CONFIG 0x0 (TE 0, SS 31:29: 2500 GMII 2, 1000 3, 100 4, 10 7), RX_CONFIG 0x4
  (RE 0, ACS 1, CST 2), PACKET_FILTER 0x8 (PR 0, PM 4, HPF 10), RXQ_CTRL0 0xa0, ADDR0 0x300/0x304 (AE 31),
  MTL TXQ0/RXQ0 OPMODE 0x1100/0x1140, DMA_MODE 0x3000 (SWR, 100 ms), SYSBUS 0x3004 (EAME 11, OSR limits 29:24 and
  21:16, UNDEF 0), channel 0 at 0x3100 (stride 0x80): CONTROL (PBLx8 16), TX/RX_CONTROL (PBL 21:16, RBSZ 14:1,
  start 0), ring base 0x3110-0x311c, tails 0x3124/0x312c, ring lengths 0x3130/0x3134 (count - 1). Descriptors
  16 bytes: TX des2 length 13:0, des3 OWN 31 FD 29 LD 28 FL 14:0; RX des3 OWN 31 CTXT 30 FD 29 LD 28 ES 15 PL 13:0.
- QCA8081 (Linux qca808x.c / qcom.h): ID 0x004dd101 exact. 2.5G advertised in MMD 7 reg 32 bit 0x0080, partner
  2.5G in MMD 7 reg 33 bit 0x0020; 1000/100/10 through clause 22 regs 4/5/9/10. Host interface 2500BASE-X at
  2500, SGMII below. On link change, SerDes FIFO (MMD 1 reg 0x9072 bit 11 at PHY address + 1) set on up,
  cleared on down. config_init also writes 802.3az AFE (MMD 3 0x8007/0x8008), fast-retrain MSE thresholds and
  a seed (2.5G only) and an ADC threshold (debug 0x2c80); Linux states their purpose, not that link needs them.
  Vendor status reg 0x11: speed 9:7, only 2500 = 4 is defined in qcom.h.

## Open

- BAR sizes; whether UEFI leaves the switch powered and enumerated (gate G10 lists class-02 functions).
- MAC address source (Armbian 0031 reads it from firmware/EEPROM).
- The 1G link fix Armbian carries for this board (0035 "select MAC speed before the first ...").

## Addendum 2026-12-23: first board runs, link up at 2500 Mb/s but no traffic

- Observed (eMAC1, 11 minutes up): Opkts stays at 63 whatever is sent, the interface's queue backs up (over 100
  packets), Ipkts 0. Opkts counts frames handed to the ring, not completed ones, and 63 is the ring's capacity:
  no TX descriptor was ever seen completed. The first suspects are therefore the paths both rings share (the
  chip's access to host memory, MAC clocks), not only the cable side.
- Compared with Linux RFC v2 and mainline stmmac: clocks, resets, TAMAP, PMA, XPCS, ring registers and descriptors
  match. Differences: Linux writes DMA_SYSBUS_MODE (0x3004) BLEN 7:1 (all burst lengths) and EN_LPI 15, we left the
  reset value; Linux turns on bus mastering in every bridge above the function, the loader only asked UEFI for it
  on the functions. Both are done now. Neither is proven to be the cause.
- The driver logs a snapshot about 5 s and 35 s after link up (`eMACn diag`, malum-kext/tc956x_diag.*), the loader
  `G10 path` lines with each bridge's command register and Device Control/Status before XNU starts.
- Debug registers used: DMA_DEBUG_STATUS0 0x3020, channel 0 current TX/RX descriptor 0x3144/0x314c, current buffers
  0x3150-0x315c, status 0x3160 (FBE 12); MTL TXQ0/RXQ0 debug 0x1108/0x1148 (TXQ not empty 4; RXQ packets 29:16);
  MMC at 0x800 (tx all 0x1c, tx good 0x8c, rx all 0x100, rx broadcast 0x118, rx CRC 0x128, rx FIFO overflow 0x190).

## Addendum 2026-12-23, evening: bus mastering found, XPCS next

- Proven on the board: the firmware clears bus mastering in its bridges at ExitBootServices. The root port, the
  switch's upstream port (01:00.0) and downstream port (02:03.0) all read command 0x0003 in macOS. With only the root
  port fixed the MAC still got `DMA BUS ERROR`; with all three fixed the bus error is gone and the DMA fetches frames
  from host memory. Config space of these functions through the ECAM window is safe to read.
- Then frames stay in the MAC's FIFO (MTL TXQ debug 0x12, MMC counts 0), and every XPCS register reads 0, also bits
  the driver has just set. Register addresses and the viewport match Linux and the vendor's driver.
- Never access the XPCS while its reset (RSTCTRLn bit 31) is asserted: the function reads all ones from then on, and
  the next accesses end in an SError panic (esr 0xbe000011).
- At 1000 Mb/s and below this XPCS sends nothing unless BMCR AN stays enabled at a fixed speed (Armbian's Q8B patch
  0131, from Linux work on the TC9564).
