# Q8B-Firmware und UEFI: Boot-Kette, Zustand nach ExitBootServices, EDL

Datum: 2026-12-19. Frage: Was initialisiert die Q8B-Firmware vor und nach `ExitBootServices`, und wie läuft
Recovery/EDL? Methode: read-only; Forum-Threads (vollständige SBL1-/EBS-Logs), Radxa-BIOS-Changelog,
Flat-Build-Archiv, Armbian-Repo, EwokOS-Port (echte Hardware), öffentliche Repos. Konfidenz:
**[hoch]** = mehrere/harte Quellen, **[mittel]** = einzelne Quelle oder plausible Ableitung,
**[niedrig]** = Indiz; ⚠ = nur anekdotisch; ✗ = nicht gefunden. Keine Board-Messungen durch uns.

## 1. Herkunft der Firmware

- **Binär, kein Quellzugang:** Qualcomm-Flat-Build `dragon-q8b_flat_build_wp_261015` (12,4 MiB ZIP,
  2026-10-16); Version-String `6.0.260821.BOOT.MXF.1.1.c1-00167-MAKENA-1`,
  `IMAGE_VARIANT_STRING=SocMakenaWP`, Vendor Qualcomm, Boot-Interface SPI, Secure Boot Off **[hoch]**.
  Changelog 260429 → 261015 vollständig auf `dl.radxa.com` **[hoch]**.
- **Keine öffentlichen EDK2-Quellen für SC8280XP** ✗: `radxa/edk2-platforms`/`radxa/edk2` existieren, aber
  Default-Branch `cix_p1_dev_2026q2` = RISC-V CIX P1, nicht Q8B; upstream `tianocore/edk2-platforms`
  deckt nur neuere SoCs ab; `qualcomm/edk2-qualcomm-extra` nur DtFrameworkPkg; `qebspil` (GPL-2.0)
  unterstützt SC8280XP, ist aber von Qualcomm-ABL abgeleitet (nicht öffentlich) **[hoch]**.
- Armbian paketiert die EDK2-SPI-NOR-Images als Binärpaket `edk2-radxa-dragon-q8b` (inkl.
  `rawprogram0.xml`/`patch0.xml`, pulled `edl-ng`) — Images ja, Quellcode ✗ **[hoch]**.
- Interne Fixes shippen Radxa-Mitarbeiter über Forum/OneDrive-Links, nicht als Quell-Repo **[hoch]**.
- Ableitung: geschlossener Qualcomm-Flat-Build (aus Version-String/Vendor erschlossen) **[mittel]**.

## 2. Boot-Kette und was SBL1 initialisiert

PBL → SBL1/XBL lädt XBL Config, SHRM, CDT, AOP, QSEE/devcfg, SEC, CPUCPFW, QHEE, APPSBL (UEFI, 3,7 MB)
(vollständiges SBL1-Log, Forum-Thread 31901) **[hoch]**:

| Subsystem | Befund | Konfidenz |
|---|---|---|
| DDR | Training in SBL1: „8 channel DDR configuration", `do_ddr_training`, 1555 MHz | [hoch] |
| PMIC | Init in SBL1; „PM: Powering on USB-A VBUS and eth phy", „PM: Configuring PWM fan GPIO" | [hoch] |
| USB-PHY | USB2-PHY-Init in SBL1 (bei EBS erneut, siehe §3) | [hoch] |
| EEPROM | Radxa-EEPROM gelesen (RS782-D16S32W0X110) | [hoch] |
| PCIe | Firmware konfiguriert RC/Link/iATU/BAR; leerer Slot pcie3b → Firmware powered RC ab, ECAM-Read = External Abort/SError (EwokOS-Wiki, echte HW) | [hoch] |
| Boot-Medien | SPI NOR (Default), NVMe (Changelog 260523), UFS (260523/260818), SD (260821) | [hoch] |
| Display | GOP funktioniert, HDMI-Logo, Type-C-Display (Changelog 260916) | [hoch] |
| Clocks | `boot_clock_init_rpm` in SBL; BIOS-Option „Ignore unused clocks for Linux" setzt `clk_ignore_unused` → impliziert Firmware kann Clocks gaten | [mittel] |
| SMMU-Konfiguration | ✗ nicht gefunden | — |
| RPMh-Detailzustand | ✗ nicht öffentlich | — |

## 3. Zustand nach ExitBootServices

EBS-Handler-Log aus Thread 31901 **[hoch]**:

```
Remoteproc EBS: feature=2 initialized=1 kvm=0 active=0 adsp=1 cdsp=1 keep-adsp=0 start-cdsp=0
usb2phy: PRIM success: 4 / usb3phy: SEC success: lane_A: 145 / SSUsb1InitCommon...
ScmArmV8ExitBootServicesHandler, Status = 0x0
ExitBootServicesScmDxeV8EventHandler TZ SMC call t=1327ms
Exit EBS [19000] UEFI End
```

- **Der Firmware-EBS-Handler ist real und teuer:** USB-PHY-Re-Init + TZ-SMC-Aufruf (~1,3 s) bei jedem EBS.
  Im beobachteten (EL1-)Pfad werden ADSP/CDSP bei EBS vorgeladen **[hoch]**.
- **EL1 vs. EL2:** im EL2-Boot-Pfad werden ADSP/CDSP **nicht** vorgeladen (qebspil nötig) — verhalten ist
  boot-mode-abhängig (`ctr54188/radxa-dragon-q8b-fixes`) **[hoch]** für das Repo, Zuordnung EL1↔Log **[mittel]**.
- **EBS-Retry nötig:** der EwokOS-Port (echte HW) braucht einen „ExitBootServices retry" **[hoch]**.
- **Firmware-Reservate:** 582,5 MB inkl. GPU-Zap-Page `0x8bf00000` und ADSP/SLPI/CDSP-Carve-outs; müssen aus
  der Memory-Map herausgeschnitten werden (EwokOS-Zahlen als Sanity-Check) **[hoch]**.
- **GOP überlebt EBS** (Display läuft weiter) **[hoch]**.
- Board resetet direkt nach EBS, wenn der Kernel ohne SC8280XP-Treiber startet (strongtz, Radxa-Team)
  **[hoch]**; UKI-W^X-Abort war ein Firmware-Bug, intern gefixt.
- ✗ **SMMU-, GIC- und Watchdog-Zustand nach EBS: nicht gefunden**; ⚠ EwokOS erwähnt Watchdog-Reboot bei
  GPU-Wedge.

## 4. EDL / Recovery

- **Zugang:** EDL-Button + USB-C (J15 laut Schaltbild, korreliert mit Hardware-Inventar §4) + 20 V PD;
  BIOS-Menü „Reboot into EDL/9008" **[hoch]**.
- **Protokoll:** Sahara („Sahara Init"/„Sahara Open") → Firehose (`prog_firehose_ddr.elf`); PIDs `0x9008`
  (EDL), `0x900e` (Sahara-Crashdump) **[hoch]**.
- **Tool:** `edl-ng` (github.com/strongtz/edl-ng, MIT, .NET 9, von Radxa-Mitarbeiter): upload-loader/
  rawprogram/reset/ramdump **[hoch]**; ⚠ QFIL funktioniert generisch (XDA, anekdotisch).
- **Flash-SPI-NOR:** `edl-ng --memory=SPINOR --loader prog_firehose_ddr.elf rawprogram rawprogram0.xml
  patch0.xml`; Partitionen ddr, uefi, devcfg, xbl, VarStore; Layout `\flat_build\spinor\dragon-q8b\` **[hoch]**.
- **SPI-NOR ist TrustZone-eigen:** nur über das `qcom_scm_storage`-MTD-Gerät erreichbar
  (`CONFIG_MTD_QCOM_SCM_STORAGE`); Armbian-Extension schreibt Firmware **aus dem laufenden System**:
  Backup der ganzen NOR → `edl-ng --hostdev-as-target /dev/mtdX rawprogram …` → Readback-Verifikation
  jedes Images (github.com/armbian/build `extensions/radxa-edk2-spinor.sh`, main) **[hoch]**. EDL-Flashing
  braucht also nicht zwingend EDL-Modus.
- ⚠ EUD-Option im BIOS (EwokOS,实测); EUD-SRST kann auf `05c6:900e` fallen.

## 5. Default-Bootpfad

- Qualcomm-UEFI (EDK2-basiert) von SPI NOR; Boot-Reihenfolge USB → SD Card → NVMe → UFS; F2 = BIOS,
  F12 = Boot-Menü **[hoch]**.
- Radxa OS: BLS-Einträge `/boot/efi/loader/entries/` (systemd-boot-Stil); UEFI reicht den Firmware-DTB
  standardmäßig durch **[hoch]**. Armbian: GRUB + Firmware-DTB
  (`BOOT_FDT_FILE=qcom/sc8280xp-radxa-dragon-q8b.dtb`); seit 26.11.3 wird EDK2/SPI-NOR per Extension
  installiert/aktualisiert **[hoch]**.
- Windows 11 ARM64 unterstützt (Driver Pack v1.0.0). Kein Android-Bootloader, kein U-Boot (Mainline-U-Boot
  hat kein SC8280XP) **[hoch]**.
- **Malum-Relevanz:** Standard-EFI-Handover; EBS-Retry-Loop nötig; der Firmware-EBS-Handler toucht USB-PHYs
  + TZ-SMC; „Third-party OS Compatibility Settings" (z. B. `clk_ignore_unused`) sind nutzersrelevant.

## 6. Mapping auf die Port-Design-Gates

| Gate | Recherchebefund |
|---|---|
| G1 (EL2 vor/nach EBS) | EBS-Handler-Log vorhanden (EL1-Pfad beobachtet); EL-Zustand der Flat-Build-UEFI nach EBS ✗ |
| G1a (qebspil/DSPs) | Firmware preloadet ADSP/CDSP bei EBS (beobachteter Pfad) → qebspil dort potenziell redundant; EL2-Pfad preloadet **nicht** → qebspil nötig |
| G5 (Memory Map) | 582,5 MB Firmware-Reservate inkl. GPU-Zap-Page + DSP-Carve-outs müssen herausgeschnitten werden |
| G6 (GENI/GOP nach EBS) | GOP überlebt EBS (EwokOS); „EBS retry" stützt Retry-Loop im Loader |
| G7 (Watchdog) | ✗ nicht gefunden (nur ⚠ anekdotisch) |
| G8 (GICD_CTLR.DS) | ✗ nicht gefunden |
| G9 (SMMU-Zustand) | ✗ nicht gefunden |
| G10 (NVMe/PCIe) | Bestätigt: leerer Slot → Firmware powered RC ab → ECAM-Read = SError; Design muss den GetBarAttributes-Pfad nutzen |
| G11 (GPU-Power) | ✗ nicht gefunden |

## 7. Offen

1. SMMU-/GIC-/Watchdog-Zustand nach EBS (G7–G9).
2. EL-Zustand der Flat-Build-UEFI nach EBS.
3. RPMh-Detailzustand nach EBS.
4. Öffentlicher EDK2-Quellcode für SC8280XP (existiert nicht öffentlich).

## Quellen

1. forum.radxa.com/t/talos-linux-uki-kernel-fails-to-boot/31901 (SBL1-Log + EBS-Log, 2026-12-01/02)
2. forum.radxa.com/t/31582.json (USB/BIOS-Thread, 2026-10-08..10)
3. dl.radxa.com/dragon/q8b/images/dragon-q8b-bios-changelog.md; `dragon-q8b_flat_build_wp_261015.zip`
4. docs.radxa.com: /en/dragon/q8b/low-level-dev/bios, /spi-fw, /radxa-os-boot, /download,
   /getting-started/install-system/usb-system/edl-mode, /set-edl-variable, /other-system/armbian
5. github.com/strongtz/edl-ng · github.com/ctr54188/radxa-dragon-q8b-fixes · github.com/stephan-gh/qebspil
6. github.com/MisaZhu/ewokos/wiki/24-qcom8gen3-porting.zh + docs/benchmark/q8b-kuda-step-by-step.md (echte HW)
7. github.com/armbian/build: `config/boards/radxa-dragon-q8b.conf`, `extensions/radxa-edk2-spinor.sh` (main),
   PR #11216 (Armbian 26.11.3)
8. github.com/radxa/edk2-platforms (Branch `cix_p1_dev_2026q2`), github.com/tianocore/edk2-platforms,
   github.com/qualcomm/edk2-qualcomm-extra, github.com/radxa-pkg/radxa-firmware
9. qualcomm-linux/meta-qcom Issue #2857 (W^X-UKI, in Thread 31901 referenziert)