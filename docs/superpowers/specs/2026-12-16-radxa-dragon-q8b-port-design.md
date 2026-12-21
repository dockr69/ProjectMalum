# Radxa Dragon Q8B (SC8280XP) port: platform split and staged bring-up

Date: 2026-12-16. Status: Stage 1a implemented and passing under QEMU (see below). Nothing has run on a Q8B yet.

## Why

Malum boots the stock `vma2` kernelcache on BCM2712. The Q8B (Snapdragon 8cx Gen 3, SC8280XP,
4× Cortex-X1C + 4× Cortex-A78C, Adreno 690) is a faster ARM64 board with UEFI, PCIe/NVMe, UFS and
USB 3. This document records which Malum code is BCM2712-specific, what SC8280XP needs instead, and
the order of a bring-up that can be verified one stage at a time.

## Sources

- Linux `arch/arm64/boot/dts/qcom/sc8280xp.dtsi` (torvalds/linux master, fetched 2026-12-16).
- Radxa Q8B DTS patch series v4 (`20261029-q8b-dts-v4`, linux-pci patchwork, Tested-by Qualcomm), not yet
  merged. v1 (2026-09-01) was the first posting.
- Linux `drivers/tty/serial/qcom_geni_serial.c` and `include/linux/soc/qcom/geni-se.h` for the GENI UART.
- Radxa firmware `dragon-q8b_flat_build_wp_261015` and its changelog; Radxa OS `rsdk-r8`.
- ctr54188/radxa-dragon-q8b-fixes (EL2 on the Q8B, ADSP preload with qebspil).
- PureDarwin's SC8280XP (ThinkPad X13s) target: open-source XNU with its own UEFI loader, `IOGOPFramebuffer`
  and an Adreno 690 DRM driver. It builds XNU from source, so it does not answer the 16 KiB question below.
- Web research notes for the GPU and board status: [`docs/research/2026-12-16-q8b-adreno-research.md`](../../research/2026-12-16-q8b-adreno-research.md).
- PAuth (fetched 2026-12-17): FreeBSD review D39748 (PAC disabled on the Windows Dev Kit 2023 because the
  firmware traps the key registers via `SCR_EL3.APK`/`HCR_EL2.APK`); the Arm A-profile pseudocode
  `IsAPIBKeyEnabled()`; the Cortex-A78 TRM r1p1 (101430, 4/16/64 KiB granules, `TGran16` = 1).
- Radxa docs (fetched 2026-12-17): Q8B BIOS menu (`Hypervisor Settings`), UART debug page, SPI/EDL flashing.
- Board-independent research (2026-12-17): disassembly of the 26B131 kernelcache (GIC CPU-interface and
  `MIDR_EL1` use); Linux `qcom_geni_serial.c` earlycon setup (torvalds/linux master); linux-arm-msm threads on
  sc8280xp `simplefb`/`efifb` and `dispcc` clock parking (Huawei Matebook E Go series, 2024-12, and
  "dispcc-sc8280xp: Don't park mdp_clk_src at registration time", 2026-03). No public sc8280xp log with the
  Linux line `GICD_CTLR.DS=…` was found, so G8 stays open until the probe runs.

## 1. Platform dependency inventory

### `malum-xlate`

| Piece | BCM2712 assumption | Q8B replacement |
|---|---|---|
| `malum_pack.py` stage-1 loader (`kernel_2712.img`) | Pi firmware loads a raw image at `0x80000`; VC mailbox framebuffer | UEFI application (PE/COFF) that reads payloads from the ESP and takes the framebuffer from GOP |
| `malum_pack.py` memory layout | Fixed `PHYS_BASE 0x42F04000`, `EL2_PA 0x40080000`, DT/boot_args/TC/RD PAs | Chosen at run time from the UEFI memory map. DRAM starts at `0x80000000` with firmware carve-outs |
| `malum_el2.c` (`TARGET_PI5`) | PL011 at `0x1c00030000`, GIC-400 MMIO, PSCI MPIDR Aff1, fixed SMP handoff PAs, GIC-400 IRQ relay | GENI UART TX, GICv3 (no relay needed until proven otherwise), handoff PAs passed in by the loader |
| `malum_el2.ld` | Linked at `0x40080000`, stacks below it | Position-independent stub or a link address taken from the loader |
| DeviceTree patches (`malum_pack.py`) | `ARM,gicv2`, GIC-400 regs, RP1 UART0, `arm-io ranges` at `0x1000000000`, Pi display node | Keep stock `vma2` GICv3; GICD `0x17a00000`, GICR `0x17a60000` stride `0x20000`; arm-io below `0x80000000` |
| `inject_el1_shim.py` / `malum_el1_shim.c` | GICv2 trampolines (they fall through to stock code when ICC sysregs exist) | Unchanged at first. The EL0 PAC emulation path depends on gate G3 |
| `malum_xlate.py` | Kernelcache-specific, not board-specific | Unchanged |

`boot_vma2_qemu.py` (QEMU `virt`, GICv3, PL011) is the closest existing template: it already boots
the `vma2` kernel on GICv3 with the stock GIC driver.

`appledt.py` and `nvram.py` are present since `f2e2a71`, and `tests/test_appledt_nvram.py` covers them. The
"Known gap" note in `README.md` is stale: `python3 -I malum_pack.py` fails only because `-I` drops the script
directory from `sys.path`.

### `malum-kext`

Every driver is BCM2712/RP1 hardware or the VideoCore mailbox. Nothing ports as-is:

| Driver | Coupling | Q8B |
|---|---|---|
| `v3d71_hw`, `malum_v3d_service` | V3D 7.1 | Replaced by Adreno (Stage 3b) |
| `vc_mailbox`, `rtc_bcm2712`, `status_bcm2712`, `led_bcm2712`, `pwrbtn_bcm2712` | VC firmware mailbox | No equivalent. RTC is the PMK8280 PMIC over SPMI. The fan runs as an ADSP firmware service |
| `display_bcm2712`, `iomfb_pi5` | Mailbox framebuffer | GOP framebuffer (Stage 3a). The `IOMobileFramebufferLegacy` side of `iomfb_pi5` is reusable |
| `sdhci_bcm2712`, `sdio_bcm2712`, `wifi_bcm43455` | Broadcom SDHCI/SDIO | SDHCI-MSM (SD), UFS (out of scope, see Non-goals), WCN6855/NFA765 on PCIe |
| `pcie_bcm2712`, `nvme_bcm2712` | brcmstb RC bring-up, RP1 DMA window | Split: the queue, Identify and block-device code is `nvme_core` (bus-independent: BAR0 mapping, DMA address translation, cache maintenance and log tag come from the binding); `nvme_bcm2712` keeps the RC bring-up and the RP1 DMA window; `nvme_q8b` binds the core to the BAR0 UEFI enumerated. The RC is Qualcomm DWC, and UEFI already trains the link it boots from |
| `xhci_rp1`, `usb_storage_rp1`, `apple_usb` | RP1 DWC3 behind PCIe | SoC DWC3 at `0xa6f8800` (`usb_0`). The xHCI core logic and the Apple-stack approach carry over |
| `eth_rp1_macb` | Cadence GEM on RP1 | Q8B Ethernet differs: QPS615 (TC956x, PCI `1179:0623`) on pcie3a with two Synopsys XGMAC 3.01 MACs (`1179:0220`), SGMII to Qualcomm QEP8121 PHYs (`ethernet-phy-id004d.d101`), per schematic v1.30 and the Armbian DTS; the `RTL8261` string in `eth_fw.bin` does not match this revision |

Important difference: on SC8280XP the PCIe, UFS and USB nodes are `dma-coherent` but sit behind
`apps_smmu` (`0x15000000`, SMMU-500). The BCM2712 cache-maintenance workaround does not apply. In its place,
the SMMU state UEFI leaves behind (bypass or translating) decides whether device DMA works at all.

### `malum-metal` and `malum-air2v3d`

Both target V3D 7.1 end to end (CLE packets, QPU code, TFU/CSD). Three parts carry over: the architecture
(Metal plug-in → `malum_gpud` → Mesa Gallium via `libdrm-xnu`), the AIR → NIR front end and the `drm-xnu`
shim. The V3D backend, the packet layer and the kernel HAL do not.

## 2. Q8B facts used by the plan

Checked on 2026-12-17 against the board firmware's own DTB (model "Radxa Dragon Q8B", compatible
`radxa,dragon-q8b`). It is embedded LZMA-compressed in the firmware volume of `xbl.elf` in
`dragon-q8b_flat_build_wp_261015`; the Radxa OS image ships no DTB of its own, because UEFI passes this one.
Every row below matches it. The probe's `fw.dtb` remains the final word for the board as configured.

| Item | Value | Source |
|---|---|---|
| CPUs | 8: `cpu@0`–`cpu@300` Cortex-A78C, `cpu@400`–`cpu@700` Cortex-X1C (MPIDR Aff1 = core) | sc8280xp.dtsi, firmware DTB |
| PSCI | 1.0, `smc` | sc8280xp.dtsi |
| GIC | v3, GICD `0x17a00000` (64 KiB), GICR `0x17a60000`, 8 × `0x20000`, ITS `0x17a40000` | sc8280xp.dtsi, firmware DTB |
| Timer | `arm,armv8-timer`, PPIs 13/14/11/10 (secure phys, non-secure phys, virtual, hypervisor); PMU PPI 7; GIC maintenance PPI 9 | firmware DTB |
| Watchdog | `watchdog@17c10000`, `qcom,apss-wdt-sc8280xp` + `qcom,kpss-wdt`: EN 0x8, STS 0xC, BARK 0x10, BITE 0x14 (Linux `qcom-wdt.c`) | firmware DTB, Linux |
| Debug UART | `uart17`, GENI SE at `0x00884000`, `serial0`, compatible `qcom,geni-debug-uart`. Radxa calls it UART0: 40-pin header pin 8 (TX), 10 (RX), 6 (GND), 115200 8N1 | Q8B DTS patch, Radxa UART debug page |
| DRAM | Starts `0x80000000`; the `memory` node is left for UEFI to fill. Thirteen `no-map` carve-outs from `0x80000000` to `0xC5100000`, among them the `0x8C600000` video region and `0xAEB00000`–`0xC5100000`. Below 4 GiB at most ~940 MiB stay free, so on the 16 GB board the 0xBC000000-byte managed range will sit above 4 GiB | sc8280xp.dtsi, firmware DTB |
| GPU / display | Adreno at `0x3d00000`, MDSS0 at `0xae00000`, DP2 on the Q8B display output | sc8280xp.dtsi, Q8B DTS |
| EL2 | Only with BIOS `Hypervisor Override = Enabled` (menu `Radxa Platform Configuration → Hypervisor Settings`), or `Auto` plus `/chosen/radxa,enable-kvm` in the DTB. At EL2 the firmware no longer preloads ADSP/CDSP, so the firmware fan service stops unless qebspil preloads it. Firmware changelog 260916: "Fix video firmware node for Hypervisor boot" | radxa-dragon-q8b-fixes, Radxa BIOS docs and changelog |

GENI polled TX, as done by Linux `qcom_geni_serial_poll_put_char`:
`M_IRQ_CLEAR(0x618) = M_CMD_DONE`, `UART_TX_TRANS_LEN(0x270) = n`, `M_CMD0(0x600) = 1 << 27`,
`TX_FIFOn(0x700) = word`, then poll `M_IRQ_STATUS(0x610)` for bit 0. This assumes UEFI left the SE
configured as a FIFO-mode UART with its clocks on. Gate G6 checks that.

## 3. Gates measured on the first boot

Each gate is a line the Stage 1 loader or stub prints. A failed gate stops the plan at that point.

| Gate | Check | If it fails |
|---|---|---|
| G1 | `CurrentEL` 2, or 1 under the firmware's hypervisor, before `ExitBootServices` (Gunyah hands over EL2 at `ExitBootServices`: EnvDxe issues SMC `0x2000121` per the Qcom-Secure-Launch analysis); `CurrentEL == 2` after it. If the firmware kept EL1 and its DTB's root is `qcom,sc8280xp`, the loader first leaves Gunyah itself with the SMC Qualcomm's U-Boot uses (`x0` 0x02000121, `x1` 0x23, `x4` 1; continues at EL2), so BIOS Auto may suffice; without EL2 then, it powers the board off through `ResetSystem` | The Malum design needs EL2 (sysreg traps via `HCR_EL2.TIDCP`, PSCI relay). No EL1-only fallback is planned. Untested alternative: Secure Launch via slbounce, as on Windows SC8280XP devices (the flat build ships `devcfg_windows_hyp.mbn`) |
| G1a | qebspil (GPL-2.0, stephan-gh, built separately as `\\malum\\qebspilaa64.efi`) starts the DSPs: the fan service and, likely, the Type-C policy for the USB gadget run on the ADSP. Built (`efi_rproc.c`): in boot mode the loader starts the file as a boot-services driver before reading the memory map and gives it the boot volume as its device, so it finds its firmware as ELF32 `.mbn` under `\\firmware\\<firmware-name>` (for the Q8B ADSP `qcom/sc8280xp/radxa/dragon-q8b/qcadsp8280.mbn` per Armbian's DTS). qebspil reads the installed DTB when it loads (the firmware's, already installed) and starts remoteproc nodes `qcom,sc8280xp-{adsp,nsp0,nsp1,slpi}-pas` with status okay and `qcom,broken-reset` (all of them if built with `QEBSPIL_ALWAYS_START=1`) at ExitBootServices through the firmware SCM protocol (PAS IDs 1/18/30/12). The managed range excludes every firmware-DTB `/reserved-memory` region (G5), where that firmware runs. QEMU evidence: a stand-in driver reads `\\firmware` through its device handle; without the loader setting it, it cannot. Board evidence open: whether `\\malum\\fw.dtb` has these nodes, whether the DSPs survive leaving Gunyah, and the fan running |
| G2 | `ID_AA64MMFR0_EL1.TGran16 != 0` on X1C and A78C | The stock `vma2` kernel uses 16 KiB pages. Without TGran16 a shadow MMU is required, a separate project. The porting guide says 8cx is 4 KiB-only, but that row groups 8cx with Oryon. The Arm Cortex-A78 TRM gives an MMFR0 reset value with TGran16 = 1 |
| G3 | `ID_AA64ISAR1_EL1` APA/API/GPA fields; the stub's PAuth trap message | Expected present (A78C). The kernel's own `SCTLR_EL1.En*` constants are cleared in the bundle (Stage 1b), so PAC HINT instructions stay NOPs. A trap message now means a code path the patch missed. EL0 PAC under the shim is still unreviewed |
| G4 | `CNTFRQ_EL0` (expected 19.2 MHz) | DT `timebase-frequency` comes from the measured value, never a constant |
| G5 | UEFI memory map: largest conventional region ≥ 3 GiB that admits `PHYS_BASE ≡ VIRT_BASE (mod 32 MiB)`. Every firmware-DTB `/reserved-memory` region (page-widened) is cut out first, so DSP firmware and other carve-outs UEFI may list as conventional stay untouched. Expected above 4 GiB (see DRAM); XNU booted in QEMU with `phys_base` 0x140F04000 (`qemu_xnu.py --min-phys`) | Reduce `MEM_SIZE`, or patch the kernel's physmap assumption |
| G6 | GENI TX works after `ExitBootServices`; the screen shows the stub's console | The stub console is always mirrored to the GOP framebuffer (Stage 1b), so a silent UART still leaves output on screen. If the screen goes dark at `ExitBootServices`, only GENI remains. Evidence for both: Linux's GENI earlycon keeps the firmware's clocks and baud rate and only resets the SE to FIFO mode, 4 bytes per word, 8N1, after aborting a pending command; the stub could do the same if the raw UEFI state does not work. On sc8280xp devices the early `simplefb` image survives until Linux's `dispcc` driver parks the display clock, so scanout continues after `ExitBootServices` while nobody touches the clocks |
| G7 | No reset within 60 s of `ExitBootServices`. The stub prints the APSS watchdog's EN/STS/BARK/BITE (bundle default `report`) | Rebuild with `make_bundle.py --watchdog disable`: the stub then clears WDT_EN as `qcom_wdt_stop()` does |
| G8 | `GICD_CTLR.DS` = 1: XNU makes the virtual timer (INTID 27) Group 0 and takes it as FIQ, which Non-secure software can only do on a GIC with one security state. The loader finds the distributor in the firmware DTB and reads `GICD_CTLR` (bit 6 reads 0 in the Non-secure view when DS = 0) | Stub relays the virtual timer: physical IRQ to EL2, virtual FIQ to XNU (as the Pi 5 relay does for IRQs) |
| G9 | SMMU state, read in the probe after the log is saved: `apps_smmu` (SMMU-500 at `0x15000000`) stream routing for the USB SIDs `0x800`/`0x820`/`0x860` (SMR/S2CR match, `sCR0.CLIENTPD`/`USFCFG`), and the PCIe SMMUv3 at `0x14f80000` (`CR0.SMMUEN`, `GBPA.ABORT`). The Adreno SMMU carries the same first compatible and comes first in the firmware DTB, so the lookup excludes `qcom,adreno-smmu`. QEMU: `virt` has no SMMU-500; with `iommu=smmuv3` the probe reads `CR0=0 GBPA=0x1000 bypass` | A translating or faulting USB stream needs its own bypass S2CR (USB plan). A PCIe SMMUv3 that aborts is put into global bypass by the stub (Stage 2) |
| G10 | NVMe controllers (class 01/08/02) that UEFI enumerated, found only through `EFI_PCI_IO_PROTOCOL` handles (config reads of a powered-off TC9563 port raise an SError). BAR0 comes from `GetBarAttributes`, whose `AddrRangeMin` is already the CPU address (UEFI 2.7, edk2 `PciIoGetBarAttributes`: host = device - translation). The loader cross-checks it against BAR0/BAR1 in config space: a firmware that reports the device address instead (pre-2.7) is corrected and logged `(AddrRangeMin was the device address: corrected)`, any other disagreement skips the controller; the board's 32-bit PCIe window is translated (PCI `0x40000000` → CPU `0x4_10000000` on `pcie@1c00000`), so the offset is printed too. In boot mode the first one gets memory decode and bus mastering and its BAR0 goes to XNU as `/chosen/malum-nvme` `reg` (ABI 5 fixups). QEMU: `1b36:0010` with BAR0 `0x8000008000` | No NVMe for the kext: the boot goes on without one |
| G11 | GPU power state, read in the probe after G9 and a log save: the gpucc (`qcom,sc8280xp-gpucc`, `0x3d90000`) GDSC words, CX from `gds_hw_ctrl` `+0x1540` and GX from GDSCR `+0x100c`, on when bit 31 (`PWR_ON`) is set (Linux `gpucc-sc8280xp.c`, `gdsc.c`). No GPU or GMU register is read: their clocks may be off. Prints `G11 gpucc … CX GDSC=… on\|off GX GDSC=… on\|off`; QEMU `virt`: `G11 not checked: no Adreno in the firmware DTB` | Where the A690 bring-up starts (`2026-12-17-q8b-a690-bringup.md`); the spike (display/GPU plan Task 4) reads only what G11 shows readable |

## 4. Stages

### Stage 1a: UEFI loader and EL2 stub on QEMU (no board needed)

- `malum-xlate/q8b/`: a freestanding UEFI application (C, `clang --target=aarch64-unknown-windows`,
  `lld-link /subsystem:efi_application`, no gnu-efi). It loads the EL2 stub, kernelcache, DT, TrustCache and
  boot_args from the ESP. It picks the region from the memory map (G5), records GOP mode and base, and calls
  `ExitBootServices`. Then it cleans the caches, turns the MMU off and enters the stub with a handoff struct
  (all PAs, UART base, framebuffer).
- `malum_el2.c`: a `TARGET_Q8B` build that takes every PA from the handoff struct. Kernel entry and the SMP
  handoff addresses become `PHYS_BASE`-relative. It uses a GENI `uart_putc` and keeps the existing GICv3 path.
- Acceptance: under `qemu-system-aarch64 -M virt,virtualization=on,gic-version=3` with edk2, the loader
  enters the stub at EL2 and the stub reaches `enter_el1_kernel`. QEMU has no GENI model, so this test sets
  the same stub binary to its PL011 console at run time. Host tests cover memory-map selection, bundle
  validation and fixups.
- Result (2026-12-16, QEMU 10.2.2, edk2 from Homebrew, Cortex-A76 model): `qemu_smoke.py` passes all 14
  checks. Probe mode writes `probe.txt` and `fw.dtb` (with `acpi=off`; with ACPI, edk2 publishes no DTB).
  Boot mode runs loader → `ExitBootServices` → stub at EL2 → stand-in kernel at EL1. The stand-in reads
  the boot_args fields (physBase, memSize, topOfKernelData, GOP video) as expected and powers off
  through the stub's PSCI relay. `tests/test_q8b_loader.py` covers the C layout code (ASan/UBSan) and the
  packer. The Pi 5 and QEMU stub builds are byte-identical before and after the change.
- Decisions made in 1a: one bundle file with run-time fixups, so the loader knows neither the Apple DT nor
  the boot_args layout. The stub is position-independent (stacks in `.bss`), and `build_q8b.py` proves
  this by linking at two bases. PSCI `CPU_ON` reported NOT_SUPPORTED until Stage 2 began. `HCR_EL2.API/APK` stay
  0, so a PAuth trap stops the stub with a G3 message instead of guessing.

### Stage 1b: first output on the Q8B

- Boot the loader from a USB stick (ESP only). Print G1–G7 over GENI on `uart17`. If GENI fails, draw the
  same lines into the GOP framebuffer.
- Write the firmware's own DTB (EFI configuration table `EFI_DTB_TABLE_GUID`) and the UEFI memory map to the
  ESP. Everything in section 2 then gets checked against the board's live DTB instead of the patch series.
- Then boot the kernelcache single-CPU (`cpus=1`) with the Q8B DT (GICv3 in `arm-io`). The kernel's console
  is still PL011, so XNU output is relayed to the stub, which writes it to GENI.
- Acceptance: XNU's banner and `-v` log on the serial adapter, with the raw UART log kept.
- Host-side result (2026-12-17, QEMU 10.2.2): `qemu_xnu.py` boots the real translated 26B131 kernelcache
  (`vma2_arm64_e.img`) through `BOOTAA64.EFI` and the Q8B stub. The managed range sits where the UEFI memory
  map allows (0x48f04000 in QEMU, not the Pi's fixed 0x42f04000). XNU prints its banner, reaches BSD init and
  waits for the root device (no disk attached). The relay console and direct PL011 produced the same log
  lines, apart from timestamps and interleaving.
- Decisions made in 1b:
  - The bundle carries the TrustCache at phys_base below the kernel. XNU panics early otherwise
    ("TrustCache region is in an unexpected place", `arm_vm_init.c`).
  - DT values that depend on phys_base or CNTFRQ_EL0 are written as unique sentinels and turned into
    loader fixups (`q8b_dt.py`).
  - Serial relay instead of a GENI driver in the EL1 shim. `serial_putc` and the one-instruction
    `cons_ops[0].putc` thunk in front of it become `hvc` with `RAVYN_HVC_CONSOLE_PUTC` (0x77770008). Both
    are found through com.apple.kernel's LC_SYMTAB and `_cons_ops`, and checked against the 26B131 bytes.
    `uart0` points at a zeroed RAM page below the kernel, so the pl011 driver registers without touching
    device MMIO. Cost: one EL2 round trip per character, console output only.
  - PAuth off (`q8b_kernel.patch_pauth_off`, applied by `make_bundle.py`). The translator leaves about 105,000
    `pacibsp`/`autibsp` HINTs in place but has already turned `retab` into `ret`. XNU sets
    `SCTLR_EL1.EnIA/EnIB/EnDA/EnDB`: the start-up constant `0x12001000FC14793D`, plus the mask
    `0xC8002000` on four exception paths (and one BIC). On a PAuth core, signed LRs would then be returned
    to unchecked. The patch clears those bits in the six constants (12 words). It refuses an image where
    any `msr sctlr_el1` in `__TEXT_EXEC` does not follow a patched constant. Arm's `IsAPI*KeyEnabled()`
    tests the enable bit before `HCR_EL2.API`/`SCR_EL3.API`, so nothing traps whatever the firmware sets.
    The kernel never accesses the key registers, so the SC8280XP firmware's APK trap is not hit. QEMU
    evidence (`qemu_xnu.py --cpu`): `neoverse-v1,sve=off` and `max,pauth-impdef=on,sme=off,sve=off` stop
    at the stub's G3 message without the patch, and reach the root-device wait with it. With plain `max`, XNU
    also uses SME (EC 0x1D trap); X1C/A78C have neither SME nor SVE.
  - Managed segments may be zero-filled reservations (`file_size` 0); the loader still rejects an empty
    EL2 segment or `mem_size` 0.
- Findings outside the Q8B code, recorded rather than fixed here:
  - `boot_vma2_qemu.py` places the TrustCache above the kernel and uses the image without the shim
    patches. With the 26B131 kernelcache it panics before serial init (TrustCache placement, and the debug
    boot-arg check on the unpatched image).
  - `inject_el1_shim.py` needs GCC: clang rejects `str qN` inline asm under `-mgeneral-regs-only`. On macOS
    the shim was built with clang using `-mno-implicit-float` plus no vectorizers instead. Its disassembly has
    SIMD instructions only in `read_qreg`/`write_qreg`. That is a local workaround, not a supported path.
- Screen fallback for G6 (2026-12-17). Handoff ABI 2 carries the GOP framebuffer. The loader passes it only if it
  is 32 bpp and overlaps neither the managed range nor the stub (`mq8b_fb_usable`). `q8b_fbcon.c` draws every
  stub console byte, including the XNU relay, in grey on black. That is the same in RGBX and BGRX. The font
  is 8x8, scaled 2x from 1280x720 upwards, so 1080p gives 120x67 characters. The stub's MMU is off, so all
  framebuffer accesses are aligned 32-bit Device stores. There is no read-back, which is why the console
  wraps to the top instead of scrolling and keeps a blank row ahead of the cursor. QEMU evidence: XNU does
  not draw into the framebuffer itself; screendumps before and after showed the boot_args video fields
  unused. With the mirror, the 26B131 `-v` log appears on screen up to the root-device wait. Open: whether
  the Q8B's display keeps scanning out after `ExitBootServices`. WoA uses the GOP framebuffer as Basic
  Display, which suggests it does, but the first board boot decides. The console has a lock since Stage 2
  started.
- Watchdog (G7): the bundle header and handoff (ABI 3) carry a watchdog mode and base. With `report`
  (default for profile `q8b`), the stub prints `WDT_EN`, `WDT_STS`, `WDT_BARK_TIME` and `WDT_BITE_TIME`
  of `watchdog@17c10000` after `ExitBootServices`. With `disable`, it then writes `WDT_EN = 0`, as Linux
  `qcom_wdt_stop()` does, and prints `WDT_EN` again. `qemu_smoke.py` checks both modes on the PL031 page as
  stand-in MMIO; the register values on the board are unknown until the first boot.
- Placement above 4 GiB (G5): `qemu_xnu.py --min-phys` makes the loader ignore memory below a given
  address (QEMU-only build define). XNU reached the root-device wait with `phys_base` 0x140F04000 and
  0x880F04000.
- Interrupt numbers, checked against the 26B131 kernel: XNU hard-codes the virtual timer as INTID 27
  (pe_fiq.c writes `GICR_IGROUPR0 = 0x81FFFFFF`, making INTIDs 25–30 Group 0, and `GICR_ISENABLER0 = 1 << 27`),
  and the stock DT's CPU nodes name INTID 23 (PMU). The SC8280XP has the virtual timer on PPI 11 (INTID 27)
  and the PMU on PPI 7 (INTID 23), so the numbers match. What may not carry over is the group: see G8.
- Board risks still open: G6 (GENI after `ExitBootServices`), G7 (does the firmware leave the watchdog
  running?), G8 (can Non-secure use Group 0, or must the stub relay the timer?), and whether one contiguous
  conventional region of 0xBC000000 bytes exists above 4 GiB (G5).

### Stage 2: base peripherals

Order: GICv3 + timer + all 8 CPUs via PSCI, then SMMU state (read S2CRs for PCIe/USB SIDs; program bypass
only where UEFI left translation in place), then NVMe on the UEFI-trained PCIe link (reuse the
`nvme_bcm2712` queue code, drop the brcmstb RC code), then USB via DWC3/xHCI. The references are the Linux drivers for each block.
PCIe hazard (DTS v4 notes): config-space reads to a powered-off downstream port of the TC9563 switch raise an
SError instead of returning all-ones and stop the boot. Never probe disabled TC9563 functions.
CPUs, started: logical CPU n carries the physical MPIDR `n << cpu_aff_shift` (bundle header, ABI 3: 8 for
the SC8280XP's `cpu@0`–`cpu@700`, 0 for QEMU `virt`) in its DT `reg`, in `VMPIDR_EL2` and as the PSCI
target. It has to: AppleARMGICv3 matches `GICR_TYPER[47:32]` against `reg`, and XNU's `find_gicr_pe_base`
(pe_fiq.c) matches it against `MPIDR_EL1[15:0]`; with HCR_EL2.VM=0 the stub cannot virtualise `GICR_TYPER`.
XNU's reset path, however, looks up `cpu_data` by `MPIDR_EL1 & 0xff` (the vma2 build lacks `HAS_CLUSTER`),
so `q8b_kernel.patch_reset_mpidr` widens that one mask to `0xffff`, as the `HAS_CLUSTER` build does. The
stub relays XNU's PSCI `CPU_ON` to the firmware; the secondary enters the stub's trampoline at EL2 and then
XNU's entry at EL1. Before each `CPU_ON` the stub cleans to PoC what the secondary reads with its MMU off:
the same 26B131 objects the Pi 5 stub cleans (ResetHandlerData, const boot_args, bootstrap page tables,
cpu_ttep, CpuDataEntries and each cpu_data), located from the kernel image base instead of fixed Pi
addresses and range-checked against the managed range. An earlier version cleaned all 3 GiB per CPU;
that would have cost seconds per core on the board. QEMU does not model caches, so only the board shows
whether this set is enough. `PSCI_FEATURES` now reports `CPU_ON` as supported, as on the other targets.
The console has a bakery lock, because the stub's data is Device memory (MMU off), where exclusives are
CONSTRAINED UNPREDICTABLE. QEMU evidence with `--cpus 8 --cpu neoverse-v1,sve=off`: 7 of 7 secondaries
start and XNU reaches the root-device wait, both in the plain `virt` layout and with `--aff1`, where QEMU
gets 113 vCPUs so that vCPU 16n has the board's MPIDR `n << 8` (profile `qemu-aff1`). The previous commit
(reg and virtual MPIDR = n) failed that test with `cpu 1 failed to boot for the first time`. Open on the
board: whether the firmware's PSCI starts the cores at EL2. Mixed cores: the kernel reads `MIDR_EL1` (which
`VPIDR_EL2` passes per core) at six sites; the only branch on it (`MIDR & 0xffe0 == 0x300`, an Apple part
number) takes the same path for A78C (0xD4B) and X1C (0xD4C), and one site stores a MIDR-derived value in a
global that the last core to start overwrites. If that ever matters, the stub can report the boot CPU's MIDR
on every core.
`make_bundle.py --cpus` defaults to 1 until the single-CPU boot works on the board.
Timer delivery if G8 reads DS = 0 (built, `q8b/q8b_vgic.c`, QEMU-tested): the GIC then has two security states, Non-secure
writes to `GICR_IGROUPR0` are ignored, and INTID 27 stays a Group 1 interrupt that would reach XNU's IRQ path
instead of its FIQ path. XNU's use of the GIC CPU interface is small: `ICC_IAR0/EOIR0` for the timer FIQ
(one site), `ICC_IAR1/EOIR1` in AppleARMGICv3 for device IRQs, `ICC_SGI1R` for IPIs, and setup writes to
`ICC_SRE/PMR/BPR0/BPR1/CTLR/IGRPEN0/IGRPEN1`; there is no `ICC_DIR`. That fits the GICv3 virtualisation path
KVM uses. With `HCR_EL2.IMO = FMO = 1` and `ICH_HCR_EL2.En = 1`, XNU's `ICC_*` accesses go to the virtual CPU
interface. Physical interrupts arrive at EL2, where the stub acknowledges them, drops priority (EOImode 1)
and injects them through the list registers with the HW bit set: INTID 27 as virtual Group 0 (a vFIQ, as XNU
expects), everything else as Group 1. XNU's virtual EOI then deactivates the physical interrupt. XNU's
`ICC_SGI1R` writes trap to EL2 and are re-issued unchanged, which works because the virtual and physical
MPIDRs now match. A78C/X1C (and QEMU) have 4 list registers, so the stub keeps a 32-entry pending queue per CPU and refills from
the underflow maintenance interrupt (PPI 9, INTID 25), before ending it, since it is level-triggered. If the
queue overflows, the dropped interrupt is deactivated, so a level one such as the timer fires again. XNU's GICD/GICR MMIO writes (enables, priorities,
routing) still reach the hardware. ABI 4 carries the redistributor region and a mode in the bundle:
`auto` (q8b default) turns the relay on exactly when the loader reads DS = 0 at EL2, `force` always, `off`
never. With DS = 0 the stub never touches Group 0 registers (they are Secure and may trap to EL3); a stray FIQ
at EL2 is reported and ignored, and if they keep coming (SCR_EL3.FIQ = 0) the stub stops with that reason. QEMU evidence (`qemu_xnu.py`, `neoverse-v1,sve=off`): QEMU's GIC has DS = 1,
so `--ds0` reproduces the board's view by patching XNU's two `GICR_IGROUPR0 = 0x81FFFFFF` writes to all-ones
(everything stays Group 1, as a Non-secure write under DS = 0 leaves it) and withholding the firmware DTB, so
the stub runs its Group 1 path. With the relay, XNU reaches the root-device wait with 1 CPU and with 8 CPUs
in the `--aff1` layout (7 of 7 secondaries; IPIs through the trapped `ICC_SGI1R`). `--gic-relay` alone
(DS = 1, Group 0 path) also reaches it. Negative control: relay on but physical Group 0 left disabled while
XNU makes the timer Group 0, so no timer interrupt arrives; XNU stops after the `stf0` attach messages, far
short of the root-device wait. Not covered by QEMU: an EL3 that routes FIQs to itself, and the SC8280XP GIC's
own behaviour.
NVMe (built, QEMU-tested): the loader's gate G10 lists the NVMe controllers UEFI enumerated through
`EFI_PCI_IO_PROTOCOL` and, in boot mode, enables memory decode and bus mastering on the first one and hands
its BAR0 (CPU address; edk2 `GetBarAttributes` already subtracts the window translation) to XNU as
`/chosen/malum-nvme reg = <base, size>` (ABI 5 fixups `NVME_BAR0`/`NVME_BAR0_SIZE`, little-endian u64
pair, zero without a controller). The q8b kext (`build_malum_kext.py --target q8b`, enabled by boot-arg
`malum_q8b=1` from `make_bundle.py --kext`) reads it from the IORegistry DeviceTree plane, maps BAR0, resets
the controller UEFI left enabled, and runs the shared `nvme_core` with bus address = CPU address, no cache
maintenance (the SC8280XP PCIe nodes are `dma-coherent`) and polled completions; it touches no root-complex
register and no config space. QEMU evidence (`qemu_xnu.py --cpus 8 --aff1 --ds0 --kext --nvme`, 64 MiB GPT
image, `neoverse-v1,sve=off`): G10 hands BAR0 `0x8000008000` (size `0x4000`, above 4 GiB) to XNU, the kext
resets the controller edk2 left enabled, Identify reads `QEMU NVMe Ctrl`, LBA 1 reads `EFI PART`,
`MalumQ8BNVMe` registers, and XNU reaches the root-device wait with no panic; without `--nvme` the kext
reports `no NVMe in the DeviceTree` and boots on. Open on the board: whether the link stays up after
`ExitBootServices`, and MSI through the ITS (completions are polled until then).
OSMetaClass lock order (fixed): `OSMetaClass::postModLoad` looks the kext up under OSKext's `sKextLock`
while it holds the stalled-classes lock that `preModLoad` took; a kext load holds `sKextLock` when its
constructors call `preModLoad`. A bare pair therefore deadlocked against a concurrent kext load: under QEMU
with `--cpus 8 --smmuv3` every CPU went idle at the kext's first registration (no panic; the AppleImage4
lines stop), even with all classes registered before any stage. Every driver now registers through
`mod_load_begin`/`mod_load_end` (`vma2_kpi.hpp`), which take `sKextLock` (a recursive lock) first, so both
orders agree. `sKextLock` has no symbol: `gen_vma2_kpi.find_kext_lock` derives it as the one global the
functions `postModLoad` calls pass to `IORecursiveLockLock` (vma2: `0xfffffe000ac7cb08`) and fails the build
if that is not unique. QEMU evidence: `--cpus 8 --aff1 --ds0 --kext --nvme --smmuv3` passed twice in a row
with the display on. The Pi 5 drivers use the same helpers; that side is built, not booted.
PCIe SMMUv3 (built, QEMU-tested): nothing at EL2 owns the SMMUv3 in front of the PCIe root complexes, and
XNU does not drive it, so the stub puts it into global bypass before XNU runs (`make_bundle.py --pcie-smmu`,
q8b default `bypass` at `0x14f80000`; bundle header and handoff carry the base and mode, ABI 5 extended in
place). Arm SMMUv3 sequence: if `CR0.SMMUEN`, clear it and poll `CR0ACK`; then write `GBPA` with `UPDATE`
set, `ABORT` clear and the attributes set to "use incoming" (`SHCFG = 01`, `MTCFG = 0`, `ALLOCCFG = 0`, so
the dma-coherent root complexes stay coherent and the kext's `cache_maintenance = false` holds whatever
overrides the firmware left), and poll `UPDATE` back to 0. Each poll is bounded by 10 ms of `CNTPCT`; a
timeout prints `FAIL` and the boot goes on. Success is decided by the readback (`SMMUEN` clear, `ABORT`
clear), so a `GBPA` the non-secure side cannot write prints `FAIL: writes did not take` instead of
`bypass`. QEMU never sets `SMMUEN`, so the `CR0`/`CR0ACK` branch has no QEMU evidence. It prints
`[Q8B-EL2] G9 pcie_smmu CR0=… GBPA=… -> bypass` (`-> left as found` with `leave`). QEMU evidence
(`qemu_xnu.py --smmuv3`, PCIe behind QEMU's SMMUv3): QEMU resets `GBPA` to bypass (`0x1000`), so the stub
finds it open; with `--kext --nvme` the NVMe lines above all appear, with 1 CPU and with `--cpus 8 --aff1
--ds0`. Negative control (`--smmu-abort-test`, a test-only stub build that sets `GBPA.ABORT`): the first
admin command (Set Features, 0x09) times out after 1 s with `[Q8B-NVME] admin command 0x09 timed out after
1000 ms (DMA blocked?)`, the SSD stays offline and XNU boots on to the root-device wait. Open on the board:
what the firmware leaves in `CR0`/`GBPA` (gate G9), and whether an EL3 or hypervisor-reserved SMMU accepts
the writes.
Thermal: until a fan path exists, run with the ADSP preloaded (qebspil chained before the loader) or with a
`cpu max frequency` limit set in BIOS.

### Stage 3: display and graphics

- 3a: GOP framebuffer as the scanout behind the existing `IOMobileFramebufferLegacy` service (no mode
  setting, fixed resolution). This gives WindowServer a CPU-rendered desktop. Built, QEMU-tested up to
  service start; WindowServer needs the NVMe root. The loader's GOP fixups also fill `/chosen/malum-fb`
  (`reg = <base, size>`, `stride`, `width`, `height`, `depth`; all 0 without GOP). The q8b kext's
  `display_q8b` refuses a buffer that is absent, not 32 bpp, has a stride below width × 4 or is smaller
  than stride × height, and otherwise maps it write-combined, attaches Apple's `IOBootFramebuffer` and
  starts `iomfb_pi5` with clock pacing at 60 Hz (no vsync source, no blanking: `Scanout.wait_vsync` and
  `Scanout.blank` are null; the Pi passes `mbox::wait_vsync`/`mbox::blank_screen`), maker `QCM`, no EDID
  and a 96 dpi size estimate. It logs the first framebuffer word before and after a test write, the only
  sign the UART can give that the buffer is live memory; whether the DP output keeps scanning it out after
  `ExitBootServices` (gate G6) only a person at the monitor can confirm. The display registers before the
  NVMe stage, so its OSMetaClass registration also runs before any slow bring-up.
- 3b bring-up notes: `docs/superpowers/specs/2026-12-17-q8b-a690-bringup.md` (desk research from upstream
  Linux: power state, GMU start, HFI, GX out-of-band request, the zap-less `RBBM_SECVID_TRUST_CNTL = 0`
  path, SQE start, and the open RPMh/cmd-db, bandwidth and GPU-SMMU questions). PureDarwin's `PDDRMmsm`
  was not publicly reachable on 2026-12-17, so nothing there is taken from it.
- 3b (evaluation only): Adreno 690 through Mesa freedreno/turnip via `drm-xnu`. That needs a kernel-side
  msm-like DRM ABI (GEM, submit, fences), GMU firmware, the zap shader through a TZ SCM call, GPU SMMU
  page tables, and an AIR → NIR → ir3 path instead of V3D. Firmware: zap shader `qcdxkmsuc8280.mbn` (the
  `zap-shader` subnode of `gpu@3d00000`), GMU `qcom/a660_gmu.bin`, SQE `qcom/a660_sqe.fw`. PureDarwin's
  `PDDRMmsm` (Adreno 690) is the reference to study first: PureDarwin documents it as its own clean-room
  implementation of the msm interface, with an SC8280XP bring-up write-up in
  `PDDRMmsm/spec/a690-sc8280xp-bringup.md`. Reusing its code is still subject to PureDarwin's license.
- Risk: kext collection size. With its display driver PureDarwin's kexts outgrew the room below the kernel
  and other board drivers had to leave the collection. Malum's injected drivers share that constraint.

## Non-goals

- EL1-only operation under Gunyah.
- UFS (decided 2026-12-17: the board will not use UFS storage; NVMe is the boot and root disk).
- Windows-style ACPI boot. The plan uses the DTB.
- Any change to the Pi 5 path. Q8B code lives behind its own target and must not alter `TARGET_PI5` builds.

## Addendum 2026-12-19: firmware/UEFI research findings (dated snapshot)

Research note: [2026-12-19-q8b-firmware-uefi.md](../../research/2026-12-19-q8b-firmware-uefi.md). Points
that touch this spec:

- The firmware EBS handler is real and expensive (USB-PHY re-init + TZ SMC call, ~1.3 s); an EBS retry loop
  is required (observed on real hardware, EwokOS port).
- The firmware reserves 582.5 MB including the GPU zap page `0x8bf00000` and DSP carve-outs; the loader
  memory map must exclude them (G5 sanity check).
- The GOP survives EBS (supports G6); an empty PCIe slot makes the firmware power the RC off, so an ECAM
  read returns an SError (G10).
- EDL: button + USB-C J15, Sahara to Firehose, `edl-ng`; the SPI NOR is TrustZone-owned
  (`qcom_scm_storage` MTD), so flashing is also possible from the running system.
- ADSP/CDSP preload at EBS is boot-mode dependent (EL1 path yes, EL2 path no, hence qebspil) (G1a).
- SMMU/GIC/watchdog state after EBS: not found in public sources; remains board gates (G7-G9).

No goal or non-goal changes. The UFS non-goal (2026-12-17) is unaffected: the Radxa UFS module exists as
an accessory, but NVMe remains the boot and root disk.

## Addendum 2026-12-21: scope audit

The stages above cover boot, base peripherals, display and graphics. A scope audit found areas no stage or plan
covered: thermal safety and CPU frequency, GPU frequency, reboot/power-off/idle, audio, Wi-Fi/Bluetooth and video
decode. They are listed, with state, gap and priority, in
[2026-12-21-q8b-roadmap.md](../plans/2026-12-21-q8b-roadmap.md). Two consequences for this design:

- **Stage 4 (new): power and thermal.** tsens readout and a critical-temperature path, a safe fixed CPU level
  (EPSS), GPU perf votes, restart and halt through PSCI. Thermal is priority 1 because the board runs passively
  cooled; until it exists the stage 2 rule above (ADSP preloaded or a BIOS frequency limit) stays in force.
- **Stage 5 (new): wireless, audio, media.** Wi-Fi first as a hardware choice: the M.2 E-key module is swappable,
  and the vma2 kernelcache's strings name `AppleBCMWLANCore`/`AppleBCMWLANCoreV3` and `IO80211Family` (whether
  those kexts are present and loadable is open). Audio starts with the cheapest path (USB audio class or DP audio),
  not with the ADSP-bound WCD9385 jack.

