# Q8B PCIe Root Complex for stock macOS IOPCIFamily — desk-research findings

Datum: 2026-12-19. Frage: Was muss der Malum-PCIe-Root-Complex-Treiber leisten, damit unter **stock macOS
IOPCIFamily** die NVMe-Wurzelplatte und nachgelagerte PCIe-Geräte auf dem Qualcomm SC8280XP (Radxa Dragon Q8B,
nicht-Apple ARM64, bare-metal) enumeriert werden? Methode: reine Desktop-Recherche (Upstream-Quellcode,
PureDarwin, DTS-Patches, Foren/Doku). **Keine Q8B-Hardware; nichts hier ist board-verifiziert.**

Evidenz-Tags (Pflicht aus Auftrag):
- **[oss]** = Upstream-Quellcode (Linux, apple-oss-distributions, PureDarwin) — Pfad/URL zitiiert.
- **[forum]** = Forum/Blog/Doku-Aussage, nicht selbst geprüft.
- **[open]** = ungeklärt / abgeleitet / Unsicherheit. Fakten und Inferenz sind getrennt.

Diese Notiz **korrigiert und erweitert** [2026-12-19-q8b-stock-macos-driver-contracts.md](2026-12-19-q8b-stock-macos-driver-contracts.md)
(§1: die Aussage „IOPCIFamily closed source" ist unvollständig — siehe §0).

---

## 0. Korrektur vorab: IOPCIFamily ist OPEN SOURCE

Die frühere Notiz behauptete, `IOPCIFamily` sei „closed source (nicht in XNU-OSS)". Das war nur für den
XNU-OSS-Tree richtig. **`IOPCIFamily` wird separat unter APSL 1.1 veröffentlicht** in
`apple-oss-distributions/IOPCIFamily` **[oss]** — Repo-Tree (verifiziert via GitHub API, commit `4822b27`):
`IOPCIBridge.cpp` (259 KB), `IOPCIConfigurator.cpp` (156 KB), `IOPCIDevice.cpp`,
`IOPCIMessagedInterruptController.cpp`, `IOPCIRange.cpp`, `AppleVTD.cpp`, `ApplePIODMA/`, `PCIDriverKit/`,
sowie die Public-Header `IOKit/pci/{IOPCIBridge,IOPCIDevice,IOPCIConfigurator,IOPCIPrivate,...}.h`.

Einschränkungen, die die Korrektur **nicht** aufwiegt:
- Der OSS-Stand ist **~2021** (Datei-Header „Copyright (c) 2002-2021 Apple"); das in macOS 27 ausgelieferte
  `IOPCIFamily.kext` ist **Version 2.9** (Live-Befund Host 27.2/26B118, frühere Notiz **[host]**). Die
  **Vtable-/Struktur-Layouts können driften.** Malum patcht bereits `IOPCIDevice::space` auf +168 im
  Kernelcache (`malum-kext/apple_usb_patches.py`) — genau deshalb.
- **Konsequenz:** Der OSS-Code ist eine verlässliche **Referenz für den Vertrag** (Methodennamen,
  Plattform-Funktions-Symbole, Aufrufreihenfolge), aber das **binäre Layout** muss gegen das echte
  `vma2`/26B131-Kernelcache verifiziert werden (Malums `gen_vma2_kpi.py`-Ansatz ist der richtige Weg).

---

## 1. Linux DWC-Host-Bring-up (Referenz für die Hardware-Sequenz)

Quellen: `drivers/pci/controller/dwc/pcie-designware-host.c`, `.../pcie-designware.c`, `.../pcie-qcom.c`
(torvalds/linux master) **[oss]**.

### 1.1 `dw_pcie_host_init()` Ablauf (designware-host.c)
- Mappt DBI/ATU/ELBI/config via `reg-names`; detektiert iATU-Anzahl (`dw_pcie_iatu_detect`).
- `dw_pcie_setup_rc()`: Root-Complex-Setup (Command-Register, Bus-Nummern, `dw_pcie_program_iatus`-Pfad).
- **Config-Zugriff** hat zwei Pfade:
  - **iATU-Modus (nicht-ECAM):** `dw_pcie_other_conf_map_bus()` reprogrammiert **pro Zugriff** die
    Outbound-iATU-Region 0 auf CFG0/CFG1 und prüft vorher `dw_pcie_link_up()` — ein Config-Read bei
    nicht-trainiertem Link ist eine **SError-Falle** (External Abort). Bus 0 dev 0/fn 0 wird direkt über DBI
    bedient (Typ-0-Header der Root Port ist im DBI gespiegelt).
  - **ECAM-Modus:** braucht ein **256-MB-ausgerichtetes** config-Fenster; `dw_pcie_iatu_setup()` programmiert
    dann die iATU-Regionen **0 und 1** (CFG0 + CFG1) einmalig, danach reine Memory-Dekodierung ohne
    Reprogrammierung.
- **iMSI-RX** (`dw_pcie_msi_host_init`): siehe §5.
- `dw_pcie_iatu_setup()`: ob-Index 0 ist in Nicht-ECAM-Modus CFG0-reserviert; in ECAM-Modus Index 0+1.

### 1.2 iATU-Programmiersequenz (designware.c)
`dw_pcie_prog_outbound_atu()` / `dw_pcie_prog_inbound_atu()` schreiben in dieser Reihenfolge:
`ATU_LOWER_BASE`, `ATU_UPPER_BASE`, `ATU_LIMIT`, `ATU_UPPER_LIMIT`, `ATU_LOWER_TARGET`, `ATU_UPPER_TARGET`,
`REGION_CTRL1`, `REGION_CTRL2`, dann **Poll auf `ATU_ENABLE`/`REGION_IDLE`**. `dw_pcie_setup()` setzt
`N_FTS`, `PORT_LINK_CTRL` (DLE), Link-Breite; `dw_pcie_wait_for_link()`/`dw_pcie_link_up()` lesen
`PORT_LINK_DEBUG1`. **[oss]**

### 1.3 Qualcomm-spezifisch (`pcie-qcom.c`)
- `cfg_sc8280xp = { .ops = &ops_1_21_0, .no_l0s = true }` — Qualcomm-IP-Version **1.21.0** (Synopsys 5.60a);
  dasselbe cfg für `qcom,pcie-sc8280xp`, `qcom,pcie-x1e80100`, `qcom,pcie-sa8540p`. **[oss]**
- **PARF-Register** (eigener Qualcomm-Block vor dem DWC-Core): `PARF_DBI_BASE_ADDR` 0x168,
  `PARF_SLV_ADDR_SPACE_SIZE` 0x16c, `PARF_DEVICE_TYPE` 0x1000 (RC = 0x4), `PARF_LTSSM` 0x1b0,
  `PARF_BDF_TO_SID_TABLE_N` 0x2000, `PARF_ECAM_BASE` 0x380, Outbound-Blocker 0x360–0x37c. **[oss]**
- **`init_2_7_0()`**: Reset assert/deassert mit 2–2,5 ms Delays, `DEVICE_TYPE_RC`, PHY aus Power-Down,
  DBI/ATU-Basis-Programmierung, `PARF_SYS_CTRL` Wakeup-/Clock-Bits, Q2A-Flush-Clear,
  `AXI_MSTR_WR_ADDR_HALT_V2` EN. **`post_init_2_7_0()`**: no-snoop override, Slot-Cap NCCS, Outbound-Blocker.
  **`host_init`**: entfernt die Root-Port-MSI-X-Cap und die DPC-Ext-Cap, PERST assert/deassert (100 ms),
  PHY power on. Link-Up-Erkennung über `PCI_EXP_LNKSTA` DLLLA. **[oss]**
- `qcom_pcie_config_sid_1_9_0()` programmiert die BDF→SID-CRC8-Tabelle aus `iommu-map` — wird vom
  `sc8280xp`-cfg **nicht** benutzt (nur ältere cfgs). **[oss]**
- Probe: `reg-names` parf/mhi, `dw_pcie_host_init`, ein „global"-IRQ-Thread für Link-Down. **[oss]**

**Übertragbarkeit:** Die Sequenz ist die kanonische DWC+PARF-Bring-up-Reihenfolge. Malum kann sie 1:1 als
Vorbild nehmen; die exakten Register-Offsets/Bitfelder sind aber BCM2712/SC8280XP-spezifisch und müssen
gegen das TRM bzw. die Live-Hardware belegt werden (AGENTS.md §4 `malum-kext`).

---

## 2. ECAM auf ARM64 Qualcomm

- **ECAM** = Enhanced Config Access Mechanism: ein Memory-Fenster (pro Bus 1 MiB, bei 256 MB-Ausrichtung für
  256 Busse), in dem Config-Zugriffe normale Memory-Zugriffe sind — kein iATU-Reprogrammieren pro Zugriff.
- **v4-DTS-RFC** (patchew `20261029-q8b-dts-v4`, Radxa, **nicht gemergt**) ändert die config-`reg`-Entries
  aller 5 Controller auf 256-MB-ausgerichtete, hohe Adressen **[oss]**:
  | Controller | ECAM-Basis (v4 RFC) | Größe |
  |---|---|---|
  | `pcie4@1c00000`  | `0x4_00000000` | 256 MB |
  | `pcie3b@1c08000` | `0x4_40000000` | 256 MB |
  | `pcie3a@1c10000` | `0x4_80000000` | 256 MB |
  | `pcie2b@1c18000` | `0x4_c0000000` | 256 MB |
  | `pcie2a@1c20000` | `0x5_00000000` | 256 MB |
  Patch-Begründung: „Enable ECAM to avoid reprogramming iATU on every downstream configuration access."
  Zusätzlich neue 64-Bit-MEM-`ranges` (z. B. pcie2a: 32-Bit-IO bei `0x3c200000`; 32-Bit-MEM pci
  `0x40000000`→cpu `0x5_10000000` 16 MB; 64-Bit-MEM pci `0x5_20000000`→cpu `0x5_20000000` 0xe0000000).
- **Wichtig für Malum:** Das ist ein **Linux-seitiger RFC**. Die **Q8B-UEFI/EDK2-Firmware** (geschlossener
  Qualcomm-Flat-Build, siehe [2026-12-19-q8b-firmware-uefi.md](2026-12-19-q8b-firmware-uefi.md)) konfiguriert
  RC/Link/iATU/BAR selbst und **gibt ihren eigenen Firmware-DTB durch** (Radxa OS nutzt den Firmware-DTB).
  Ob der Firmware-DTB diese ECAM-Fenster (oder überhaupt `ranges`/`msi-map`) enthält, ist **[open]** —
  auf echter Hardware aus dem übergebenen DTB zu lesen. PureDarwin/Linus-6.14-DT sind **keine** Belege für
  den Q8B-Firmware-DTB-Inhalt.
- **Fallback:** Falls der Firmware-DTB kein ECAM-Fenster hat, muss der Malum-RC-Treiber den **iATU-CFG0/CFG1-Pfad**
  (§1.1) selbst programmieren — mit Link-Up-Guard gegen SError. Das ist der Pfad, den Linux ohne `config`-Region
  fährt.

---

## 3. Stock-macOS-IOPCIFamily-Bindungsvertrag (aus OSS-Quelle)

Quellen: `apple-oss-distributions/IOPCIFamily` — `IOKit/pci/IOPCIBridge.h`, `IOPCIDevice.h`,
`IOPCIPrivate.h`, `IOPCIConfigurator.h`, `IOPCIBridge.cpp` **[oss]**.

### 3.1 ARM64-Pfad
`IOPCIPrivate.h`: `ACPI_SUPPORT` ist nur x86; auf ARM64 gilt `USE_IOPCICONFIGURATOR=1`, `USE_MSI=1`,
`USE_LEGACYINTS=1` — also der **Device-Tree-Pfad**, nicht ACPI/MCFG. `IOPCIHostBridge::probe()` liest eine
`domain-id`-Property vom Provider (jeder RC bekommt eine eigene Domain; auf Apple-Silicon hat jeder Bridge
eigene Ressourcen/Configurator). **[oss]**

### 3.2 Was der RC-Treiber implementieren muss (`IOPCIBridge`)
Der RC-Treiber ist ein `IOPCIBridge`-Subclass (bzw. `IOPCIHostBridge`-Subclass). **Pure-virtuell** (müssen
implementiert werden) **[oss]**:
- `configRead8/16/32(IOPCIAddressSpace, offset)` / `configWrite8/16/32(...)` — Config-Zugriff (ECAM oder iATU).
- `ioDeviceMemory()` — IODeviceMemory für die Bridge.
- `getBridgeSpace()` — `IOPCIAddressSpace` der Bridge.
- `setLinkSpeed()` / `getLinkSpeed()`.
Virtual mit Basis-Default (überschreibbar): `firstBusNum`/`lastBusNum`, `probeBus`,
`addBridgeMemoryRange`/`addBridgeIORange`/`addBridgePrefetchableMemoryRange`, `createNub`, `initializeNub`,
`publishNub`, `callPlatformFunction`, `resolveMSIInterrupts`, `resolveLegacyInterrupts`.
`IOPCIBridge::start()` ruft bei einer Host-Bridge `kConfigOpAddHostBridge` und danach `probeBus()` **[oss]**.

### 3.3 Enumerations-Flow (`IOPCIConfigurator`)
`IOPCIHostBridgeData::init()` erzeugt einen `IOPCIConfigurator` (eigener `IOWorkLoop`-Thread
„IOPCIConfigurator"). Der Configurator macht **selbst** Bus-Scan, **BAR-/Range-Allokation**
(`IOPCIRange`-Allocator: `bridgeTotalResources`/`bridgeAllocateResources`, `probeBaseAddressRegister`,
`bridgeScanBus`) und **Bus-Nummerierung** — der RC-Treiber liefert nur die Bridge-`ranges`
(MEM/IO/prefetch) via `addBridge*Range`. `waitForLinkUp()`/`retrainLink()` warten bis zu
`kIOPCIWaitForLinkUpTime` = 1000 ms auf Link **[oss]**.
→ Der RC-Treiber muss die DT-`ranges` in die Bridge-Ranges übersetzen; sonst kann der Configurator keine
Kind-BARs zuweisen.

### 3.4 Plattform-Funktions-Symbole (Vertrag an den Platform-/RC-Treiber)
Aus `IOPCIBridge.cpp` (verifizierte Call-Sites) **[oss]**:
- **MSI:** `IOPCIBridge::resolveMSIInterrupts()` ruft
  `callPlatformFunction("GetMessagedInterruptController", …)` → liefert `reserved->messagedInterruptController`
  (ein `IOPCIMessagedInterruptController`), dann
  `allocateDeviceInterrupts(nub, 0, msiCapability, &msiAddress, &msiData, numRequired, numRequested)`.
  Symbole: `gIOPlatformGetMessagedInterruptControllerKey` = `"GetMessagedInterruptController"`,
  `gIOPlatformGetMessagedInterruptAddressKey` = `"GetMessagedInterruptAddress"`.
- **INTx:** `IOPCIBridge::resolveLegacyInterrupts()` liest `kIOPCIConfigInterruptPin`, ruft
  `"ResolvePCIInterrupt"` (Provider, devNum, pin → irq), schreibt `kIOPCIConfigInterruptLine`, dann
  `"SetDeviceInterrupts"`. Symbole `"ResolvePCIInterrupt"`/`"SetDeviceInterrupts"` — dieselben, die
  `apple_usb_patches.py` über `AppleVirtualPlatformPCIEInterruptResolver::setDeviceInterrupts` patcht.
  → Bestätigt: moderne IOPCIFamily nutzt weiterhin `ResolvePCIInterrupt`/`SetDeviceInterrupts` für INTx.

### 3.5 `IOPCIMessagedInterruptController` (aus `IOPCIPrivate.h`)
Kein separates Public-Header; Deklaration in `IOPCIPrivate.h` **[oss]**. Subclass von `IOInterruptController`:
- `init(UInt32 numVectors, UInt32 baseVector, uint32_t domainId = 0)` / `init(UInt32 numVectors)`.
- `allocateDeviceInterrupts(IOService *entry, uint32_t numVectors, uint32_t msiConfig, uint64_t *msiAddress,
  uint32_t *msiData, uint32_t numRequired, uint32_t numRequested)` — **liefert `msiAddress`/`msiData` zurück,
  die der Client in seine MSI-Capability schreibt.**
- `reserveVectors`, `getDeviceMSILimit`, `enableDeviceMSI`/`disableDeviceMSI`, `deallocateDeviceInterrupts`.
→ Der Malum-RC-/Platform-Teil muss diese Klasse implementieren (oder instantiieren) und die zwei
`GetMessagedInterrupt*`-Plattformfunktionen bereitstellen.

### 3.6 `IOPCIDevice`-Seite (für den NVMe-Client)
Aus `IOPCIDevice.h` **[oss]**: `IOPCIAddressSpace`-Union (bus/device/function/register + extended);
`configureInterrupts(kIOInterruptTypePCIMessaged[kX], numRequired, numRequested)`;
`findPCICapability`/`extendedFindPCICapability`; `getDeviceMemoryWithRegister`/`mapDeviceMemoryWithRegister`;
Matching-Keys `IOPCIMatch`/`IOPCIPrimaryMatch`/`IOPCIClassMatch` (Default-Maske `0xffffff00`);
`kIOPCIUseDeviceMapperKey` = `"IOPCIUseDeviceMapper"` (ACPI_SUPPORT-Pfad, aber von Personalities gesetzt).

### 3.7 IONVMeFamily-Client (aus früherer Host-Inspektion **[host]**)
`GenericNVMeSSD`-Personality: `IOClass = IONVMeController`, `IOPCIClassMatch = 0x01080200&0xffffff00`,
`IOProviderClass = IOPCIDevice`, `IOPCIUseDeviceMapper = true`, **keine Vendor-/Device-Liste**. Braucht also
nur: korrekten `IOPCIDevice` (Config + BAR), DMA über Device-Mapper, **MSI-X**. IONVMeFamily selbst ist
closed; die Personality ist der einzige verlässliche Beleg. **[open]** Runtime-Verhalten jenseits der
Personality (INTx-Fallback, SEP-Notifier) gegen das echte 26B131-Kernelcache.

---

## 4. PureDarwin `PDDesignWarePCI` / `PDEcamPCI` (nächstliegende Referenz)

Quellen: `PureDarwin/PureDarwin` main — `src/Kernel/Extensions/PDEcamPCI/{PDEcamPCI.cpp,PDDesignWarePCI.cpp,Info.plist}` **[oss]**.

- **`PDEcamPCI`** (Subclass `IOPCIBridge`): Config-Zugriff über ein gemapptes ECAM-Fenster (1 MiB/Bus,
  `ECAM_BUS_SHIFT` 20); parst DT-`ranges` in Bridge-MEM/IO/Prefetch-Ranges (`addWindows`; überspringt
  Nicht-Identity-MEM-Fenster, behält BARs unter 4 GiB); liest `bus-range`; implementiert die Plattform-
  funktionen `"ResolvePCIInterrupt"`/`"SetDeviceInterrupts"` (INTx via interrupt-map/-mask, GIC-Phandle);
  publiziert Ressourcen `kResolvePCIInterrupt`/`kSetDeviceInterrupts`.
- **`PDDesignWarePCI`** (Subclass `PDEcamPCI`, `IONameMatch "qcom,pcie-sc8280xp"`): mappt `dbi`+`config` via
  `reg-names`; findet die PCIe-Capability im DBI für Link-State. **iMSI-RX:** `DWC_MSI_TARGET_LO/HI` =
  DBI+0x820/0x824, `INTR0_ENABLE` 0x828, `INTR0_MASK` 0x82c, `INTR0_STATUS` 0x830, 32 Vektoren. Stellt MSI
  über `callPlatformFunction("GetMessagedInterruptController"/"GetMessagedInterruptAddress")` bereit
  (message = `{addr_lo, addr_hi, vector}`); `PDDesignWareMSI` ist `IOPCIMessagedInterruptController`-Subclass,
  `handleMSI` liest/cleared STATUS und dispatcht pro Vektor. DMA32-Allocator über PureDarwin-spezifische
  `"PDAllocateDMA32"`/`"PDFreeDMA32"` (Loader liefert `puredarwin,dma32`; erste Seite = MSI-Target).
  `configAddress`: Root-Bus dev0/fn0 → DBI; Secondary-Bus dev0 → ECAM-Fenster. Link-Down-Guard.
- **Hardware-Beleg:** PureDarwin bootet das **Lenovo ThinkPad X13s (SC8280XP)** mit genau diesem Treiber
  (DT von Linux-6.14 `sc8280xp-lenovo-thinkpad-x13s.dts`); NVMe über PureDarwins eigene Clean-Room-
  `IONVMEFamily` (Class-Match `0x010802`), **Wi-Fi WCN6855 funktioniert über PCIe (PDQwx)** — das ist
  Beleg, dass der DWC-RC-Pfad auf echter SC8280XP-Hardware unter PureDarwin läuft.

### 4.1 Limitierungen für Malum (nicht 1:1 übernehmbar)
- **Kein DWC-Bring-up:** `PDDesignWarePCI` trainiert keinen Link, programmiert keine ATU/DBI — es **verlässt
  sich darauf, dass Firmware (UEFI) den Link bereits trainiert hat.** Auf Q8B ist das nur teilweise wahr
  (leerer Slot → Firmware powered RC ab → ECAM-Read = SError, siehe Firmware-Notiz G10).
- **Nur dev0/fn0 erreichbar** hinter dem Port (`configAddress` leitet nur Secondary-Bus-dev0 weiter) —
  **blockiert Switch-Enumerierung** (QPS615 hat dev 1/2/3). Für die NVMe-Minimalpath (direkter Endpoint an
  dev0) unkritisch.
- **DMA32-Allocator** ist PureDarwin-Loader-spezifisch (`puredarwin,dma32`) — Malum braucht eigene
  Identity-/DMA-Mapping (SMMU-Bypass, `dma-coherent`).
- **Baut gegen alte offene Darwin-IOPCIFamily** (APSL 2.0, „428.120.4"), nicht gegen die moderne 2.9 —
  Vtable-Drift-Risiko (Malum pinnt bereits `IOPCIDevice::space` +168).
- **MSI via iMSI-RX** — genau der Pfad, den Malum wegen fehlender ITS in XNU auch braucht (§5).

---

## 5. MSI/MSI-X-Zustellung an IOPCIFamily-Clients

### 5.1 Die IOPCIFamily-Seite (verifiziert, §3.4)
Client (z. B. IONVMeController) ruft `configureInterrupts(kIOInterruptTypePCIMessagedX, …)` →
`IOPCIBridge::resolveMSIInterrupts` → `GetMessagedInterruptController` (liefert den
`IOPCIMessagedInterruptController`) → `allocateDeviceInterrupts` → zurückgelieferte `msiAddress`/`msiData`
werden in die MSI-(X)-Capability des Endpoints geschrieben. **[oss]**

### 5.2 Die Hardware-Seite: iMSI-RX vs. GIC ITS — **wichtige Klarstellung**
- **Mainline-Linux nutzt auf SC8280XP den GIC ITS, nicht iMSI-RX.** Verifiziert: `sc8280xp.dtsi` trägt
  `msi-map = <0x0 &its 0xc0000 0x10000>` (ITS bei `0x17a40000`, `#msi-cells = <1>`), und `pcie-qcom.c` setzt
  `pp->use_imsi_rx = !pci_host_of_has_msi_map(dev)` — bei vorhandenem `msi-map` wird `dw_pcie_msi_host_init()`
  (iMSI-RX) **übersprungen**; die generische PCI-MSI-Schicht allokiert ITS-MSIs. **[oss]**
- **iMSI-RX ist der Fallback** für DTs **ohne** `msi-map` (ältere/Vendor-DTBs). Der DWC-iMSI-RX-Block latcht
  MSI-Memory-Writes auf eine < 4 GiB liegende Target-Adresse und meldet sie über die Summary-IRQs.
- **SC8280XP-DT hat 4 Summary-IRQs `msi0..msi3`** (GIC_SPI 312/313/314/374 für pcie3a; 4×32 = 128 Vektoren
  gesamt) — die `qcom,pcie-sc8280xp.yaml`-Binding beschreibt sie als MSI-Interrupts. **[oss]**
- **iMSI-RX-DBI-Register** (PureDarwin + Linux konsistent): `PCIE_MSI_ADDR_LO/HI` = DBI+0x820/0x824,
  `INTR0_ENABLE` 0x828, `INTR0_MASK` 0x82c, `INTR0_STATUS` 0x830; 32 Vektoren pro Block. Linux entfernt die
  Root-Port-eigene MSI-/MSI-X-Cap bei iMSI-RX-Nutzung (Endpoints behalten ihre). `msi_data`-Target muss
  < 4 GiB sein. **[oss]**

### 5.3 Was das für Malum bedeutet
- **XNU's `AppleARMGICv3` treibt kein GICv3-ITS** (Malums GIC-Relay ist custom). → Der ITS-Pfad ist für
  stock IOPCIFamily **nicht** verwertbar. **Der praktische Weg ist iMSI-RX** — exakt wie bei PureDarwin.
- Der Malum-RC-/Platform-Teil muss:
  1. die iMSI-RX-DBI-Register pro Controller initialisieren (Target-Adresse < 4 GiB, ENABLE/MASK/STATUS),
  2. die `msi0..msi3`-SPIs über den Malum-GIC-Relay in XNU integrieren,
  3. einen `IOPCIMessagedInterruptController`-Subclass liefern, der `handleInterrupt` aus dem GIC-Relay
     aufruft, `INTR0_STATUS` liest/cleared und pro Vektor dispatcht,
  4. `GetMessagedInterruptController`/`GetMessagedInterruptAddress` als Plattformfunktionen bereitstellen.
- **MSI-X** nutzt denselben Mechanismus: die MSI-X-Tabelle des Endpoints besteht aus Memory-Writes an dieselbe
  iMSI-RX-Target-Adresse (mit vector-codierendem Data/Address); `IOPCIMessagedInterruptController` deckt beides
  ab (`kIOInterruptTypePCIMessaged` und `…PCIMessagedX`). **[oss]** (Struktur); **[open]** die genaue
  Vektor-Codierung (Address-vs-Data) muss aus TRM/PureDarwin-`handleMSI` abgeleitet und hardware-verifiziert werden.
- **[open]** Wie die 4 iMSI-RX-Blöcke auf Geräte/Vektoren aufgeteilt sind (128 Vektoren, 4×32) — Adress-Schema
  aus TRM/Beispiel-Treiber ableiten.

---

## 6. SC8280XP / Q8B-spezifisch

### 6.1 Controller und Topologie (Hardware-Inventar + v4-DTS-RFC)
| Controller | Basis | Rolle auf Q8B | lanes |
|---|---|---|---|
| `pcie2a@1c20000` | M.2 M-Key | **NVMe Slot 1 (Wurzelplatte)** | Gen3 x4 |
| `pcie3b@1c08000` | M.2 | NVMe Slot 2 | Gen3 x2 |
| `pcie3a@1c10000` | QPS615-Switch | Ethernet (TC956x) | Gen3 x2 |
| `pcie4@1c00000`  | E-Key | (Wi-Fi/sonst.) | Gen2 x1 |
| `pcie2b@1c18000` | — | (zweiter M-Key/E-Key) | — |
PERST-GPIOs: pcie2a 143 (wake 145), pcie3b 153, pcie3a 151 (wake 148), pcie4 141. **[oss]** (v4-DTS)

### 6.2 QPS615/TC956x-Topologie (verifiziert against `pci-bus.yaml`/`of_pci_get_devfn`)
`reg`-Encoding eines PCI-Child-Knotens: `bus[31:16] | dev[15:11] | fn[10:8]`; **Linux ignoriert das Bus-Feld**
(`of_pci_get_devfn() = (reg[0] >> 8) & 0xff`), der Bus ergibt sich aus der Hierarchie. **[oss]**
Die v4-DTS-Knoten sind damit konsistent:
- `pcie3a_port0` (`reg 0x0`, `bus-range 1-0xff`) = **Root Port 00:00.0** (DWC-interner Root Port).
- `tc9563: pcie@0,0` (`reg 0x10000`, `bus-range 2-0xff`) = **QPS615-Upstream-Port 01:00.0**.
- Downstream-Ports `pcie@1,0/2,0/3,0` (`reg 0x20800/0x21000/0x21800`) = **02:01.0 / 02:02.0 / 02:03.0**
  (02:01.0 I-PEX + 02:02.0 FPC sind `status = "disabled"`).
- `ethernet@0,0/0,1` (`reg 0x50000/0x50100`) = **MAC-Funktionen 05:00.0 / 05:00.1** hinter 02:03.0.
Fakten zu TAMAP/Clock/Reset/MSI pro Funktion: [2026-12-18-q8b-tc956x-ethernet.md](2026-12-18-q8b-tc956x-ethernet.md).

### 6.3 SError-Fallstricken (hardware-spezifisch, kritisch)
- **Leerer Slot / aus powered RC:** Firmware powered den RC eines leeren Slots ab → ECAM-Read = External
  Abort/SError (EwokOS-Wiki, echte HW; Firmware-Notiz G10). **[forum]**/ableitung
- **TC9563:** Config-Reads an **abgeschaltete** Downstream-Switch-Ports lösen auf Q8B SError aus — Linux braucht
  dafür ein separates PCI-OF-Patch-Set (disabled bridges). Malums Loader hat bereits die Constraint „nie
  Config von nicht-UEFI-enumerierten Funktionen lesen". **[oss]**/intern
- **Konsequenz für den RC-Treiber:** Link-Up-/Power-Guard vor **jedem** Config-Zugriff (wie Linux'
  `dw_pcie_other_conf_map_bus` und PureDarwins Link-Down-Guard). Nie blind auf einen powered-down Port lesen.

### 6.4 SMMU / DMA
PCIe-SMMUv3 bei `0x14f80000`; Stream-IDs: `pcie@1c00000`=0x60000, `1c08000`=0x50000, `1c10000`=0x40000,
`1c18000`=0x30000, `1c20000`=0x20000 (Malum-SMMU-Plan). Der aktuelle NVMe-Plan nutzt **SMMUv3 global bypass**
(Bus-PA = CPU-PA, `dma-coherent`) — das ist identitäts-kompatibel zum IOPCIFamily-Device-Mapper-Modell
(`IOPCIUseDeviceMapper`). **[oss]**/intern

### 6.5 Firmware-Zustand nach EBS (siehe Firmware-Notiz)
UEFI konfiguriert RC/Link/iATU/BAR; EBS-Handler ist teuer (~1,3 s, USB-PHY-Re-Init + TZ-SMC); EBS-Retry nötig;
Firmware-DTB wird durchgereicht; **SMMU-/GIC-Zustand nach EBS unknown** **[open]**. Ob UEFI die ECAM-Fenster
des v4-RFC setzt: **[open]**.

---

## 7. Implikationen für den Malum-RC-Treiber + minimaler NVMe-Enumerationspfad

### 7.1 Was der RC-Treiber leisten muss (Konsolidiert)
1. **Matching:** als `IOPCIBridge`/`IOPCIHostBridge`-Subclass auf den Firmware-DTB-Knoten
   (`compatible = "qcom,pcie-sc8280xp"`) matchen; `domain-id` setzen.
2. **Register-Mapping:** `parf`/`dbi`/`elbi`/`atu`/`config`/`mhi` via `reg-names` mappen.
3. **Bring-up:** DWC+PARF-Sequenz (§1.3) — oder UEFI-Zustand übernehmen **mit** Verifikation. Empfohlen:
   eigenen Bring-up (Reset/PHY/DBI/iATU/Link), weil der UEFI-Zustand bei leeren Slots SError produziert.
4. **Config-Pfad:** ECAM, falls der DT ein 256-MB-Fenster hat; sonst iATU-CFG0/CFG1 mit Link-Up-Guard (§2).
5. **Bridge-Ranges:** DT-`ranges` (IO/MEM/prefetch) in `addBridge*Range` übersetzen, damit der
   `IOPCIConfigurator` Kind-BARs zuweisen kann (§3.3).
6. **Pure-virtuell implementieren:** `configRead/Write8/16/32`, `ioDeviceMemory`, `getBridgeSpace`,
   `setLinkSpeed`/`getLinkSpeed` (§3.2).
7. **MSI:** `IOPCIMessagedInterruptController` über iMSI-RX + GIC-Relay; `GetMessagedInterruptController`/
   `GetMessagedInterruptAddress` bereitstellen (§5).
8. **INTx (optional):** `ResolvePCIInterrupt`/`SetDeviceInterrupts` (NVMe braucht nur MSI-X).
9. **DMA:** Identity-Mapping (SMMU-Bypass, `dma-coherent`), Bus-PA = CPU-PA.
10. **Safety:** Link-/Power-Guard vor jedem Config-Zugriff (SError, §6.3).

### 7.2 Minimaler NVMe-Enumerationspfad (pcie2a, ohne Switch)
Ziel: nur der NVMe-Endpoint an **pcie2a** (M.2 Slot 1, direkter Endpoint, kein QPS615). Schritte:
1. RC-Treiber matcht `qcom,pcie-sc8280xp`-Knoten für pcie2a; mappt DBI/PARF/ATU/config.
2. DWC-Bring-up (Reset→PHY→DBI→iATU→Link-Training) **oder** UEFI-Verifikation + Fallback; Link-Up-Guard.
3. Config-Zugriff einrichten (ECAM-Fenster aus DT, falls vorhanden; sonst iATU CFG0/CFG1).
4. `IOPCIBridge`-Subclass live schalten; Bridge-Ranges aus DT-`ranges` publizieren.
5. iMSI-RX initialisieren; `IOPCIMessagedInterruptController` + die zwei Plattform-Funktionen bereitstellen.
6. `IOPCIConfigurator` enumeriert Bus 0: findet Root Port + NVMe-Endpoint, weist BARs zu, erzeugt
   `IOPCIDevice`-Nubs.
7. `IONVMeFamily`/`GenericNVMeSSD` matcht per `IOPCIClassMatch 0x010802`, nutzt Device-Mapper-DMA,
   programmiert MSI-X über den gelieferten Controller.
8. NVMe-Root-Platte verfügbar.

Bewusst **außerhalb** des Minimalpfads: QPS615-Switch-Bring-up (TAMAP/Clock/Reset/GPIO), Ethernet-
`IOEthernetController`, zweiter NVMe-Slot, Wi-Fi. Diese bauen auf demselben RC-Framework auf, brauchen aber
zusätzliche Malum-Kexte (§3 Ethernet-Notiz der früheren Recherche).

### 7.3 Explizite Risiken
- **Firmware-DTB-Inhalt unknown [open]:** Ob ECAM-Fenster/`ranges`/`msi-map`/`iommu-map` im Q8B-Firmware-DTB
  stecken, ist unbelegt. Falls nicht, muss Malum einen korrigierten DTB liefern oder iATU-Fallback fahren.
  **Höchste Priorität für Hardware-Verifikation.**
- **SError-Falle:** Config-Reads an powered-down Ports/leere Slots aborten. Guard ist Pflicht, nicht optional.
- **Vtable-Drift:** OSS-IOPCIFamily (~2021) ≠ ausgelieferte 2.9. `IOPCIBridge`-/`IOPCIMessagedInterruptController`-
  Vtables gegen das echte Kernelcache verifizieren (Malum pinnt bereits `IOPCIDevice::space` +168).
- **Kein ITS in XNU:** MSI nur über iMSI-RX; die Vektor-Codierung (Address-vs-Data, 4×32-Block-Aufteilung) ist
  **[open]** und muss aus TRM/PureDarwin abgeleitet + hardware-verifiziert werden.
- **IONVMeFamily-Verhalten closed:** Nur die Personality ist belegt; INTx-Fallback/SEP-Notifier-Pfad unbekannte.
- **PureDarwin ist Referenz, keine Blaupause:** kein Bring-up, nur dev0, PD-eigener DMA32-Allocator, altes
  IOPCIFamily-ABI.
- **Nichts ist board-verifiziert.** Alle Hardware-Aussagen (Register, SError, Link-Training, MSI-Delivery)
  brauchen echte Q8B-Messungen, bevor sie als erfüllt gelten (AGENTS.md §5/§6).

### 7.4 Was nicht verifiziert werden konnte
- Inhalt des Q8B-Firmware-DTBs (ECAM/`ranges`/`msi-map`) — keine Hardware, Firmware-Quellcode nicht öffentlich.
- Exakte iMSI-RX-Vektor-Codierung und 4-Block-Aufteilung — TRM nicht öffentlich einsehbar.
- Runtime-Verhalten von stock IONVMeFamily/IOPCIFamily 2.9 jenseits der Personality — closed binary.
- SMMU-/GIC-Zustand der Q8B-Firmware nach ExitBootServices.

---

## Quellen

**[oss] Upstream-Quellcode**
- Linux DWC: `drivers/pci/controller/dwc/pcie-designware-host.c`, `pcie-designware.c`, `pcie-qcom.c`
  (torvalds/linux master); `drivers/pci/of.c` (`of_pci_get_devfn`);
  `arch/arm64/boot/dts/qcom/sc8280xp.dtsi` (pcie3a-Knoten, ITS, `msi-map`);
  `Documentation/devicetree/bindings/pci/pci-bus.yaml` + IEEE-1275-1994 (reg-Encoding).
- apple-oss-distributions/IOPCIFamily (APSL 1.1, commit `4822b27`): `IOPCIBridge.cpp`, `IOPCIPrivate.h`,
  `IOPCIConfigurator.h`, `IOKit/pci/{IOPCIBridge,IOPCIDevice}.h`.
- PureDarwin main: `src/Kernel/Extensions/PDEcamPCI/{PDEcamPCI.cpp,PDDesignWarePCI.cpp,Info.plist}`.
- Q8B-DTS-v4-RFC: patchew `20261029-q8b-dts-v4-0-e8e7438f5545@radxa.com` (mbox);
  Q8B-Board-DTS-Gist `strongtz/b77f123edbd0423cd23c5af31011a2eb`;
  Radxa-Produktionskernel `strongtz/linux-radxa-qcom` Branch `linux-7.3.6`.

**[forum]/[docs]**
- Forum-Threads Radxa (SBL1-/EBS-Logs), EwokOS-Wiki (Qcom8Gen3-Port, echte HW), Armbian-Build-Repo — wie in
  [2026-12-19-q8b-firmware-uefi.md](2026-12-19-q8b-firmware-uefi.md) zitiert.

**Malum-intern**
- `docs/research/2026-12-19-q8b-stock-macos-driver-contracts.md` (diese Notiz korrigiert §1 dort).
- `docs/research/2026-12-19-q8b-firmware-uefi.md`, `docs/research/2026-12-18-q8b-tc956x-ethernet.md`,
  `docs/research/2026-12-19-q8b-hardware-inventory.md`,
  `docs/superpowers/plans/2026-12-17-q8b-smmu-nvme.md`, `malum-kext/apple_usb_patches.py`.