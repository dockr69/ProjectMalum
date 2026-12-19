# Stock-macOS-Treiberverträge für Q8B-Peripherie (PCIe, NVMe, Ethernet, Display)

Datum: 2026-12-19. Frage: Welche in stock macOS vorhandenen Treiberketten lassen sich für die Q8B-Peripherie
nutzen, und welche Glue-Schicht muss Malum stattdessen selbst schreiben? Methode: read-only; geprüft wurden
XNU-OSS (`apple-oss-distributions/xnu`), eine Live-Inspektion dieses Hosts (macOS 27.2, Build 26B118, arm64 —
gleiche 27.x-Reihe wie Malums `vma2`-Ziel), PureDarwin (Branch `a690-experimental`), der Pectin-RX460-Branch
(`geerlingguy/pectin#1`), Snapintosh und sqlsec/Snapdragon-Hackintosh. **Keine Q8B-Hardware-Evidenz**; Host-
Inspektion ist Beleg für die Treibergegenwart in 27.x, nicht für Q8B-Verhalten.

Evidenz-Tags: **[host]** = Live-Inspektion dieses Hosts (27.2/26B118); **[oss]** = XNU-OSS-Quellen;
**[pd]** = PureDarwin `a690-experimental`; **[pectin]** = RX460-Branch; **[docs]** = Doku/Weile;
**[open]** = ungeklärt.

## 1. PCIe-Root-Complex: kein übertragbarer Stock-Treiber

- Auf Apple Silicon enumeriert ein pro SoC geschlossener Kext (`AppleT8103PCIe`, `AppleT8110PCIe`, …; auf dem
  Host vorhanden) über `AppleARMIODevice`/DT-Matching (`IONameMatch = "apcie,t8103"`) mit Basis
  `AppleEmbeddedPCIE`, das auf `ApplePIODMA`, `IODARTFamily`, `AppleARMPlatform` verlinkt — Apple-Fabric,
  Apple-DART statt SMMU, Apple-Platform. Nichts davon passt auf SC8280XP (`qcom,pcie-sc8280xp`, DWC, SMMUv3)
  **[host]**.
- `IOPCIFamily` (2.9) ist im Kernelcache **als Binary** geschlossen (nicht in XNU-OSS; `iokit/` enthält kein
  IOPCI), exportiert seine Klassen aber als Kext-Bibliothek (`AppleT8103PCIe` deklariert `com.apple.iokit.IOPCIFamily
  => 2.7`) **[host]**, **[oss]**. **Korrektur (2026-12-19):** IOPCIFamily ist *nicht* komplett closed —
  `apple-oss-distributions/IOPCIFamily` (APSL 1.1, ~2021) ist open source und belegt den Bindungsvertrag
  (`IOPCIBridge`-Pure-Virtuals, `GetMessagedInterruptController`/`ResolvePCIInterrupt`); das ausgelieferte
  2.9-Binary ist aber neuer als der OSS-Stand (Vtable-Drift). Details in
  [2026-12-19-q8b-pcie-rc-stock-iosource-findings.md](2026-12-19-q8b-pcie-rc-stock-iosource-findings.md) §0/§3.
  Intel-Macs enumerieren via ACPI/`IOPCIConfigurator` — für Q8B irrelevant.
- **Konsequenz: Malum braucht einen eigenen RC-Treiber** (ECAM/DWC-Bring-up, Enumeration, `IOPCIDevice`-Nubs,
  DMA-Adressübersetzung, MSI/MSI-X). Es gibt keinen Stock-Treiber, der „einfach so" enumeriert.
- Referenzen:
  - PureDarwin hat exakt diesen Fall gebaut: `PDEcamPCI` (Subclass von `IOPCIBridge`, ECAM, DT
    `bus-range`/`ranges`, MSI via `ResolvePCIInterrupt`/`SetDeviceInterrupts`), `PDArmPCI` (matcht
    `pci-host-ecam-generic`) und **`PDDesignWarePCI` (matcht `qcom,pcie-sc8280xp`; mapt `dbi`+`config` via
    `reg-names`, prüft Link-Status über die PCIe-Capability)** **[pd]**. Wichtig: PureDarwin baut gegen eine
    **alte, offene Darwin-IOPCIFamily** (APSL 2.0, Version „428.120.4"), nicht gegen die moderne geschlossene.
  - Pectin RX460: veröffentlicht Endpunkte als `IOPCIDevice`-ähnliche Nubs über geklonte Method-Tables, nur
    BAR-Publishing, **kein DMA, kein MSI**; die Nubs matchen absichtlich keine Personalities **[pectin]**,
    siehe Ökosystem-Notiz §3.12.
  - Malum berührt die geschlossene IOPCIFamily bereits: `apple_usb_patches.py` pinnt `IOPCIDevice::space` auf
    +168 im Kernelcache; der Porting-Guide patcht den `extendedFindPCICapability`-Livelock. Die KPI-
    Extraktion (`gen_vma2_kpi.py`) ist der richtige Weg, `IOPCIController`/`IOPCIBridge`-Vtables gegen `vma2`
    zu verifizieren.
- **[open]** Ob ein `IOPCIController`-Subclass gegen die geschlossene `vma2`-IOPCIFamily (Vtable-Layout
  interner Virtuals wie `configAddress`) ohne weitere Pins funktioniert; MSI-X über GICv3-ITS durch den
  Malum-GIC-Relay.

## 2. NVMe: Stock-Treiber offen, Blocker ist die PCIe-Schicht darunter

- Live-Befund `IONVMeFamily.kext` (2.1.0, arm64-Slice) auf dem Host **[host]**:
  - `GenericNVMeSSD`-Personality: `IOClass = IONVMeController`, `IOPCIClassMatch = 0x01080200&0xffffff00`,
    `IOProviderClass = IOPCIDevice`, `Vendor Name = Generic`, `IOProbeScore 100`, `IOPCIUseDeviceMapper = true`.
    **Kein `IOPCIMatch`, keine Vendor-/Device-Liste.**
  - Zusätzlich ANS-Personalities (`AppleANS2/ANS3NVMeController`, Provider `RTBuddyService`) und
    `AppleEmbeddedNVMeController` (`IOPCIMatch 0x2002106b`). Der Generik-Pfad braucht funktional nur
    `IOPCIFamily` + `IOStorageFamily`.
- Annahmen des Treibers: korrekter `IOPCIDevice` (Config-Space, BAR-Mapping), DMA über den Device-Mapper
  (Malums Schema „Bus-PA = CPU-PA, SMMU-Bypass, dma-coherent" wäre identitäts-kompatibel) und **MSI-X**
  (INTx-Fallback des `IONVMeController`: **[open]**).
- Erfahrungsberichte: niemand nutzt Stock-IONVMeFamily auf echtem Nicht-Apple-PCIe — Snapintosh virtualisiert
  ANS2/ANS3 über Host-NVMe (`compat/ans.c`, `nvme-host.c`); PureDarwin hat eine eigene Clean-Room-
  `IONVMEFamily` (Class-Match `0x010802`); UniXNU/Snapdragon-Hackintosh einen eigenen `X1ENVMeBlock` mit
  Schreib-Whitelist; Pectin einen eigenen Stack **[pd]**, **[docs]**.
- **Fazit:** Der Stock-Treiber ist prinzipiell offen (Klassen-Match, wie auf Intel-Macs); der Blocker ist nie
  der NVMe-Treiber, sondern die PCIe-Schicht darunter (RC + `IOPCIDevice` + DMA + MSI-X). Malums eigener
  `nvme_q8b`-Pfad bleibt der verifizierte; ROADMAP §7 (Stock-IONVMeFamily) setzt genau die aus §1 resultierende
  RC-Glue voraus. Die Porting-Guide-Aussage „standard `IONVMeFamily` works once PCIe ECAM/MSI is exposed" ist
  eine Doku-Aussage, **nicht** hardwareverifiziert.
- **[open]** Runtime-Checks der `vma2`-Binärdatei jenseits der Personality (ggf. SEP-Notifier-Pfad): gegen das
  echte 26B131-Kernelcache prüfen; Host 26B118 hat die Personality, 26B131 vermutlich identisch.

## 3. Ethernet QPS615/TC956x: kein Stock-Treiber, alles eigene Kexte

- Die in macOS ausgelieferten PCIe-Ethernet-Kexte (`AppleIntelI210Ethernet`, `Intel82574L`,
  `AppleBCM5701Ethernet`, `AppleEthernetAquantiaAqtion`, `AppleIntel8254XEthernet`, plus `AppleUSBEthernet`)
  matchen weder Synopsys XGMAC/DWMAC (`1179:0220`) noch den QPS615-Switch (`1179:0623`) **[docs]**, **[host]**.
  Für DWMAC/XGMAC existiert kein macOS-Treiber anywhere (nur Linux `stmmac`, barebox, Zephyr); ein
  QEP8121/QCA8081-PHY-Treiber für macOS: nicht gefunden.
- Nötige Glue-Schicht in Malum (alles eigene Kexte):
  1. **QPS615-Switch-Bring-up:** BAR0-TAMAP (AXI↔PCIe-Übersetzung, host PA + `0x10_0000_0000`), Clock/Reset
     via BAR4-Regmap, GPIO-PHY-Resets — Fakten in [2026-12-18-q8b-tc956x-ethernet.md](2026-12-18-q8b-tc956x-ethernet.md).
  2. **`IOEthernetController`-Subclass für XGMAC 3.01** (Profil ~Linux `dwmac-stmmac`/`dwxgmac2`): 8 RX/8 TX
     Queues, PBL 32, SGMII-Speed-Select, XPCS/PMA-Init, RX-Ring-Erratum. Gleiches Muster ist für Pi 5 RP1
     MACB bereits geplant (ROADMAP).
  3. **PHY-Handling** QEP8121 (`ethernet-phy-id004d.d101`) über MDIO durch den MAC.
  4. **MSI:** eine MSI pro Funktion — setzt §1 voraus.
- Struktur-Referenz für einen Nicht-Apple-GMAC-`IOEthernetController`-Kext: PureDarwins `PDSg2002Eth`
  (DT-basiert, SG2002-spezifisch — Struktur ja, Code nein) **[pd]**.

## 4. Display: CH7218A treiberlos, die Arbeit liegt im DP-Controller-Treiber

- **CH7218A ist protokollseitig treiberlos:** Chrontel-Protocol-Converter (DP 1.4/USB-C → HDMI 2.1); aus
  Sicht der DP-Quelle ein normaler DP-Sink, EDID über DDC/AUX. Es gibt (und braucht) keinen Host-Treiber —
  weder in macOS noch Linux **[docs]**. Der HDMI-Port ist für Malum erst relevant, wenn der DP-Controller
  läuft (Hardware-Inventar §10).
- Stock-macOS auf Apple Silicon treibt Displays über `AppleDCP`, `AppleDPDisplay`, `AppleDPDisplayTCON`,
  `AppleMobileDisp*-DCP` (pro SoC) und `AppleDisplayCrossbar` — closed, nicht übertragbar **[host]**.
- Auf Q8B ist der DP-Controller Teil von MDSS (`sc8280xp_dpu`/DP2): **Malum braucht einen eigenen
  DP-Controller-Treiber** — Referenz PureDarwins `sc8280xp_dpu.c` (SC8280XP-spezifisch, nur Logik
  übertragbar) — plus Anbindung an den bestehenden `display_q8b`/`iomfb_pi5`-`IOBootFramebuffer`-Pfad bzw.
  später IOGPU/IOAccelerator.
- **USB-C DP Alt Mode:** CC/PD liegt auf SMB2351 über SPMI; im Linux-Stack läuft die TCPC-Policy auf dem
  ADSP (`pmic-glink`) — dieselbe ADSP-Abhängigkeit wie bei qebspil (EL2-Konflikt). Malum-Glue: SMB2351-
  Treiber (SPMI) oder ADSP-Service + Alt-Mode-/DP-Mux-Konfiguration + DP-Controller-Treiber.
- **[open]** SMB2351-Registersequenz nach UEFI-Übergabe (Hardware-Inventar §11.3).

## 5. Übersicht

| Peripherie | Stock-Treiber in 27.x? | Annahmen | Malum-Glue |
|---|---|---|---|
| PCIe-Root | nein (nur Apple-SoC-Kexte; IOPCIFamily-Binary closed, OSS-Quelle ~2021 verfügbar) | Apple-Fabric/DART/Platform | eigener RC-Treiber (ECAM/DWC), `IOPCIDevice`-Nubs, DMA-Übersetzung, MSI/MSI-X |
| NVMe | ja, `GenericNVMeSSD` (Klassen-Match, keine Whitelist) | korrektes `IOPCIDevice`, Device-Mapper-DMA, MSI-X | nur die PCIe-Schicht aus Zeile 1; sonst läuft der Stock-Treiber |
| Ethernet QPS615/XGMAC | nein | — | QPS615-Bring-up + `IOEthernetController`-Subclass + PHY über MDIO + MSI |
| HDMI (CH7218A) | treiberlos (Protocol-Converter) | DP-Quelle + DDC/AUX | keiner für den Converter; DP-Controller-Treiber nötig |
| USB-C DP Alt Mode | nein (Apple-DCP/TCON closed) | SMB2351/SPMI + ADSP-Policy | SMB2351-Treiber oder ADSP-Service + DP-Mux + DP-Controller-Treiber |

## 6. Offen/unbekannt

1. Vtable-Kompatibilität eines `IOPCIController`-Subclasses gegen die geschlossene `vma2`-IOPCIFamily.
2. MSI-X-Verhalten von Stock-IONVMeFamily über Malums GICv3-ITS-Relay; INTx-Fallback.
3. Runtime-Checks der `vma2`-IONVMeFamily jenseits der Personality (Kernelcache 26B131 prüfen).
4. macOS-PHY-Treiber für QEP8121/QCA8081 (existiert nicht; muss mitgebaut werden).
5. SMB2351-Registersequenz nach UEFI-Übergabe.

## Quellen

- Host-Inspektion (macOS 27.2/26B118): `/System/Library/Extensions/IONVMeFamily.kext/Contents/Info.plist`
  (Personalities, OSBundleLibraries), `IOPCIFamily.kext` (2.9), `AppleT8103PCIe.kext`,
  `AppleEmbeddedPCIE.kext`, `AppleT8103PCIeC.kext`, `kmutil showloaded`, Display-Kext-Liste.
- XNU-OSS: `apple-oss-distributions/xnu` — `iokit/` ohne IOPCI/IONVMe.
- PureDarwin `a690-experimental`: `PDArmPCI/Info.plist`, `PDEcamPCI/{PDEcamPCI.cpp,PDDesignWarePCI.cpp,Info.plist}`,
  `IONVMEFamily/{Info.plist,IONVMEController.cpp}`, `PDSg2002Eth/Info.plist`, `IOPCIFamily/` (APSL 2.0, 428.120.4).
- Pectin: `geerlingguy/pectin` Branch `amd-display`, `drivers/pci/pcie1_devices.cpp`; Basis `Cosmo/pectin@3c57ff2`.
- Snapintosh: `compat/ans.c`, `compat/ans-window.c`, `compat/nvme-host.c`.
- sqlsec/Snapdragon-Hackintosh: `docs/en/architecture.md` (`X1ENVMeBlock`).
- Chrontel CH7218A: `chrontel.com/product/detail/78` (Protocol Converter).
- Dortania OpenCore-Install-Guide `ktext.html` (Stock-Ethernet-Kext-Liste); Asahi-Doku `hw/soc/apcie`.
- Malum-intern: `docs/research/2026-12-18-q8b-tc956x-ethernet.md`, `docs/research/2026-12-19-q8b-hardware-inventory.md`
  §5–7, `docs/research/2026-12-19-macos-arm64-ecosystem.md` §3.12/§7, `docs/MACOS-27-PI5-PORTING-GUIDE.md`,
  `ROADMAP.md` §7, `malum-kext/apple_usb_patches.py`.