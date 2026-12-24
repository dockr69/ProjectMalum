# Übergabe / Handoff — Malum Q8B / Adreno 690 (Stand 2026-12-19)

> **Zweck:** Kontext-Übergabe für eine Folge-Session, um die Malum-Q8B-Arbeit fortzusetzen.
> **Momentaufnahme, keine aktive Anleitung.** Aktive Specs/Pläne/ADRs liegen unter `docs/superpowers/`,
> datierte Recherche-Momentaufnahmen unter `docs/research/`. Engineering-Regeln: `AGENTS.md`.
> **Sprache:** Deutsch. **Evidenz-Trennung strikt einhalten** (siehe §6).

---

## 1. Projekt in einem Satz

Malum ist eine Bare-Metal-macOS-Porting-/Hardware-Enablement-Plattform für Nicht-Apple-ARM64-Systeme;
aktueller Schwerpunkt ist die **Radxa Dragon Q8B** (Qualcomm SC8280XP, **Adreno 690**) mit dem Ziel
**Stock-macOS + Metal** auf dieser Hardware; am Ende soll die gesamte Board-Hardware laufen.

**Prioritäten (vom Nutzer bestätigt):** 1. USB-NCM · 2. NVMe-Root bis Userland · 3. Ethernet 2× 2,5 GbE ·
4. Takt/Strom/Thermik · 5. GPU · 6. Rest (USB-Host, Audio, WLAN/BT MT7925, Displays).

## 2. Aktueller Stand — fertig (Recherche, kein Board-Test)

Alle folgenden Befunde sind **Doku-/Code-/Host-Analysen**, keine Hardware-Verifizierung.
**Maßgeblicher, vollständiger Index aller Recherche-Notizen (chronologisch): [`docs/research/README.md`](docs/research/README.md).**

- **Q8B/Adreno-690-Web-Recherche (früherer Stand, 2026-12-16):** `docs/research/2026-12-16-q8b-adreno-research.md`
  (freedreno/Turnip auf A6xx, DPU auf SC8280XP — Ausgangspunkt der Q8B-GPU-Recherche).
- **Ökosystem-Recherche** konsolidiert: `docs/research/2026-12-19-macos-arm64-ecosystem.md`
  (Pectin, PureDarwin, UniXNU, Snapintosh, HakiOS; §6 Adreno/Metal-Stacks, inkl. Nachtrag Scion/Chlorophyll).
- **PDDRMmsm/A690-Audit** gegen Upstream Linux/freedreno: `docs/research/2026-12-19-pddrmmsm-a690-audit.md`
  → GMU/CP-Sequenz value-for-value bestätigt; 4 Korrekturen (siehe §4).
- **AIR-Toolchain/Versionierung:** `docs/research/2026-12-19-metal-air-toolchain.md`
  → Stock-macOS-27-System-Shaders sind AIR 2.9; `malum-air2v3d` targett AIR 2.9 → **kompatibel**;
  AIR-Frontend geräteneutral wiederverwendbar, Lücke ist Backend (ir3) + Binding-ABI.
- **NIR→A6xx-Backend:** `docs/research/2026-12-19-nir-a6xx-backend.md`
  → Mesa **`ir3`** (Turnip-Geräte-DB FD690, MIT) ist der einzige ernste NIR→A6xx-Compiler, gut
  extrahierbar (kein Gallium/Vulkan/LLVM im Backend-Pfad); **`nak` existierte nie in Mesa** (Korrektur);
  Userspace-Daemon empfohlen, Offline-Compiler als erster Meilenstein.
- **Stock-Metal-Plug-in-Vertrag:** `docs/research/2026-12-19-metal-plugin-contract.md`
  → Host-verifiziert (macOS 27.2/M4 Max): Platform-/Non-PCIe-GPUs binden über dieselbe
  IOGPU/IOAccelerator-Route (`AppleParavirtGPU`-Präzedenzfall, kein PCIe-Sonderpfad); Route A startet
  mit **Modus B** (`_MTLDevice`-Subclass, Pi-5-Beweis), Modus A (`IOGPUMetalDevice`-Subclass) langfristig;
  headless nur über `MTLCopyAllDevices`; AIR→ISA-Lowering plug-in-seitig via `AIRNT*`.
- **Q8B-Hardware-Inventar** aus Schaltbild v1.30: `docs/research/2026-12-19-q8b-hardware-inventory.md`.
- **Stock-macOS-Treiberverträge** (PCIe-RC, NVMe, Ethernet, Display):
  `docs/research/2026-12-19-q8b-stock-macos-driver-contracts.md`.
- **Q8B Ethernet TC956x/QPS615 (2026-12-18):** `docs/research/2026-12-18-q8b-tc956x-ethernet.md`
  (kein Stock-macOS-Treiber für Synopsys XGMAC/QPS615 → eigener IOEthernetController-Kext nötig).
- **Firmware/UEFI** (Boot-Kette, EBS, EDL): `docs/research/2026-12-19-q8b-firmware-uefi.md`.
- **Pi-5-QEMU-Emulation (älterer Stand, 2026-10-30):** `docs/research/2026-10-30-pi5-emulation-research.md`
  (Firmware-/Emulations-Grundlagen; für Q8B nur bedingt einschlägig).
- **GPU-Hang-Recovery/Reset** (Upstream-msm/Turnip): `docs/research/2026-12-19-gpu-hang-recovery-research.md`
  → hangcheck-Timer als einziger polling-portabler Trigger; A690-Reset-Sequenz; Turnip-Vertrag
  „we don't try to recover"; Q8B-Präzedenz „GPU stays dead after hang"; Empfehlung: polling-only
  Minimal-Recovery + explizite Unsupported-Liste für P2/P3.
- **Minimal-WindowServer-Shader-Set:** `docs/research/2026-12-19-windowserver-minimal-shader-set.md`
  → Tier 0 (Boot-Desktop) = alle 33 SkyLight + ~10–15 QuartzCore-Basisfunktionen; Glass = Tier 1 (Volumen,
  keine neuen Sprach-Features); ~7 kleine AIR-Intrinsic-Lowers fehlen in `air_to_nir`; 33/33-Claim war als
  verifikationsbedürftig markiert — **mittlerweile verifiziert, siehe nächste Notiz**.
- **33/33-SkyLight-Verifikationslauf `[host]` (2026-12-19):** `docs/research/2026-12-19-air2v3d-skylight-verification-run.md`
  → **33/33 kompilieren fehlerfrei** (Mesa `8deb2050a62` + LLVM 23.1.7, `q8b-port` @ `2877567`);
  `sample_texture_1d_array`-Blockade manifestiert **nicht** (FC-Dead-Code-Elimination vor `air_to_nir`);
  Caveats: Ausgabe minimal (Ø 25,2 Insns bei Ø 15,6 KB AIR), „0 Spills" ungeprüft, Semantik/GPU unverifiziert;
  macOS-Build-Workarounds dokumentiert (`--start-group`, `nproc`, libdrm, zstd-Pfad).
- **PCIe-RC für Stock-IOPCIFamily (Vertiefung + Korrektur):**
  `docs/research/2026-12-19-q8b-pcie-rc-stock-iosource-findings.md`
  → `IOPCIFamily` ist OSS (APSL 1.1, ~2021), aber das 2.9-Binary kann driften (+168-Pin bleibt richtig);
  MSI muss **iMSI-RX** sein (XNU `AppleARMGICv3` fährt keinen GIC-ITS); minimaler NVMe-Pfad über pcie2a.
- **MDSS/DP + SMB2351/USB-C-PD (Vertiefung):** `docs/research/2026-12-19-q8b-mdss-dp-smb2351-deep-dive.md`
  → SC8280XP hat 4×DP, aber dp0/dp1 teilen Combo-PHY mit USB-SS (dp2 = einfachstes Treiber-Ziel); PD-Policy
  in closed ADSP-Firmware (Kernel nur `pmic_glink`-Client); für HS-NCM-Gadget nicht zwingend nötig.
- **Asahi Linux als Referenz (Spiegelrichtung):** `docs/research/2026-12-19-asahi-transfer.md`
  → keine Treiberquelle, sondern (1) beste öffentliche Apple-Device-Vertrags-Spec (ADT/IOMFB/DART/SMC/PCIe/USB),
  (2) Messwerkzeug (m1n1 EL2-Proxy-Hypervisor, MMIO-Tracing), (3) Risikolandkarte; **kein** Code-Reuse für
  xlate/Boot/GPU-Backend (AGX ≠ V3D); Asahi-Code mehrheitlich GPL-2.0 → Wissen ja, Codeübernahme nur mit
  Lizenzprüfung + Provenienz-Eintrag in `THIRD_PARTY_NOTICES.md`. Günstigster host-only-Schritt: `appledt.py`-Ausgabe
  eines Malum-Bundles gegen `AsahiLinux/adt` parsen und diffen.
- **GPU-Port-Plan (P0–P4):** `docs/superpowers/plans/2026-12-19-pddrmmsm-q8b-gpu-port.md`
  (§8 Audit-Nachtrag; §9 Review gegen den Boot-Pfad, in die P0/P2-Tasks übernommen: G11 aus dem Stub nach
  EBS, Thermik-Gate, EL2 entschieden, Firmware-Namen `a660_sqe.fw`/`a660_gmu.bin`/`a690_zap.mdt` bestätigt).
- **Bring-up-Spec / Port-Design / Display-Plan:** `docs/superpowers/specs/2026-12-17-q8b-a690-bringup.md`,
  `docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md`,
  `docs/superpowers/plans/2026-12-17-q8b-display-gpu.md`.

## 2a. Boot-Pfad / Loader / Kext — gebaut, Host+QEMU-belegt (Code-Stand `q8b-port` @ siehe `git log`, 2026-12-20)

Alles `[host]`/QEMU, **kein Board-Lauf**. Details und Belege: Port-Spec (Gates G1–G11) und USB-NCM-Spec.

- **EL2-Übergabe (G1, ABI 10):** Loader akzeptiert EL1 vor `ExitBootServices` (Gunyah), verlangt EL2 danach.
  Hält die Firmware EL1 und ist die FW-DTB-Wurzel `qcom,sc8280xp`, verlässt der Loader Gunyah selbst per SMC
  (`0x02000121`, x1 `0x23`, x4 `1`, wie Qualcomms U-Boot-Patch); sonst `ResetSystem`-Shutdown. QEMU-EL1-Lauf
  belegt nur den Shutdown-Pfad; der SMC ist in QEMU nicht testbar.
- **DSPs (G1a):** Loader startet `\malum\qebspilaa64.efi` (falls vorhanden) als BS-Treiber und gibt ihm das
  Boot-Volume als Device (sonst findet qebspil `\firmware` nicht — per QEMU-Stand-in + Mutation belegt).
- **Speicher (G5):** Platzierung schneidet alle FW-DTB-`/reserved-memory`-Bereiche heraus (DSP-Carve-outs,
  Zap-Page) — deckt den 582,5-MB-Befund der Firmware-Notiz ab.
- **USB-NCM-Gadget:** DWC3-Device-Treiber + Apples NCM-Funktion, QEMU-Loopback enumeriert;
  Stub löst die apps_smmu-Route selbst (`mq8b_usb_route`). Board offen: VBUS/Type-C-Rolle (ADSP), Kabelzug.
- **NVMe (G10):** Firmware lässt RC/Link/BAR konfiguriert; Loader reicht BAR0 weiter, Kext fährt `nvme_core`
  ohne RC-Register (QEMU: Identify, GPT gelesen, Block-Device registriert, Root-Wait). Polling statt MSI.
- **NVMe-Root → Userland (Bundle-Seite):** `make_bundle.py --trustcache <alle Rootfs-TCs> --extra-bins
  apfs_grow,... --root-dev system [--extra-args -s]` (gemeinsamer TrustCache `malum-xlate/trustcache.py`,
  19 589 Einträge; `/chosen/root-matching` = APFS-System-Rolle). Image wie Pi 5 aus `build_nvme_image.py`.
  **QEMU-Userland [qemu]:** macOS 27 (26B131) bootet vom NVMe-Image (`malum-nvme.img`, ~/Downloads/macos27-vma2)
  über `MalumQ8BNVMe` → APFS-Volume-Group-Root (`disk1s1`, ROSV) → `launchd` → Single-User-Shell
  (`-sh-3.2#`). Dafür nötig war Konsolen-*Eingabe* über den Stub (`RAVYN_HVC_CONSOLE_GETC`, 9a761e0): die
  Relay-Konsole liegt auf einer RAM-Seite, XNUs pl011-getc las dort „Zeichen da“ und flutete das TTY mit NULs.
  GENI-RX im Stub folgt Linux' Poll-Pfad, ist aber erst am Board belegbar (Annahme 4 Byte/FIFO-Wort).
  `qemu_xnu.py --send/--until/--live-log/--monitor` treiben den Lauf. xART-Rolle per `apfs_grow_xart` gesetzt
  (`VolumeRole … new_role=256 kr=0x0`). **Mehrbenutzer-Lauf ohne `-s` [qemu]:** alle Volumes gemountet (auch
  Update-Volume neu angelegt), launchd startet Dienste, über 3 h stabil, 0 Panics; `mobileactivation` stürzt
  wiederholt ab, kein WindowServer (ohne GPU-Treiber erwartet). Log `~/Downloads/macos27-vma2/userland-multi.log`.
- **Ethernet (Plan `docs/superpowers/plans/2026-12-19-q8b-ethernet-tc956x.md`, Spec freigegeben):**
  Task 1 KPIs/Slots (eccad2c), Task 2 Loader-G10 + ABI 10 (`/chosen/malum-eth`, Fixups 13–20, eecc422; QEMU mit
  virtio-rng-Stand-in für 2 Funktionen), Task 3 Funktion-0-Bring-up nach Linux tc956x_pci (17ea197, Registermodell),
  Task 4 XGMAC/XPCS/PMA/DMA/MDIO (2761907), Task 5 QEP8121-PHY (5c6a115), Task 6 `MalumQ8BEthernet` (a2e2037:
  Port-Logik `eth_port.cpp` gegen Fakes getestet, TC956x-Backend, IOEthernetController mit Pull-Model-Output,
  1-ms-Poll), Task 7 Crossover (a1f0043): **[qemu]** `qemu_xnu.py --eth-crossover` → beide Controller
  angehängt, je ein Frame pro Richtung bis in die Family, 0 Panics; ohne TC956x laufen alle Kext-Checks grün.
  Alle Registerwerte nur `[oss]`/`[host]`; offen am Board: BAR-Größen, PHY-ID, Link, MAC-Adressquelle (jetzt aus
  der NVMe-Seriennummer abgeleitet), Linux' QCA808x-Tuning. Board-Dateien in ~/Downloads/radxa-dragon-q8b auf ABI 10
  neu gebaut (relay, relay-8cpu, kext-ncm, neu: userland).
  **Userland + Crossover [qemu]:** DLIL hängt beide Controller als `en0`/`en1` an (MTU 1500), 0 Panics über ~6 h.
  Single-User vergibt keine `en`-Namen (auch nicht mit configd). Mehrbenutzer-Lauf mit Test-LaunchDaemon auf einer
  APFS-Kopie des Images (`malum-nvme-ethtest.img`, Original unverändert): `en0`/`en1` UP/RUNNING, IP, Medium
  2500Base-T aktiv — aber **kein** Frame beim Treiber. Ursache: beim Pull-Modell startet der Output-Thread der
  Familie gestoppt; **c91e341** ruft `startOutputThread` in `enable()` / `stopOutputThread` in `disable()`. Danach
  [qemu]: erste Stack-Frames auf beiden Ports (IPv6), `en0` löst `en1`s Adresse per ARP über das Crossover auf
  (Anfrage + Antwort durch den Stack), `netstat` Ipkts 105/119 (Logs `userland-ethtest{,2}.log`). Opkts seit
  5947940 gezählt.
- **USB-Minors (efc595c, 60e221a):** M1 ZLP nach Wire-MPS, M2 ep0-IN-ZLP bei Länge < wLength (verkettetes
  ControlData-TRB-Paar), M3 ep0-Stall nicht gelatcht, M4 Bounce-Puffer wächst (Endpoint vorher per EndTransfer
  stillgelegt), M5 EndTransfer vor Reaktivierung, M6 Control-OUT > Puffer → Stall, M8 Tests Bulk-ZLP-Paar und
  Control-OUT-Datenphase. M7 (CSFTRST vor PRTCAPDIR) bleibt fürs Board.
- **air2v3d `enable_pcc` (3cd74a7 + Bool-Fix):** Erste Ursache war die Substring-Suche `.f.f` in `air.convert`
  (jetzt tokenweise). ir3 fand eine zweite: `u2f32` auf 1-Bit-Bool (V3D hatte das ungültige NIR durchgelassen);
  `i1`-Konvertierungen laufen jetzt über `b2f`/`b2i` (signed: negiert). Gegen die echte Metallib geprüft: FC 7
  kompiliert mit V3D (104) und ir3 (137). Mit `sample_texture_1d_array`/`2d_array` im Frontend gehen jetzt alle
  14 FC-Zweige von `UberCompositeFragment` auf beiden Backends. Beide CLIs haben `--fc N=Wert`.
- **air2ir3 Task 3:** Golden-Tests aus handgeschriebenem AIR (`malum-air2v3d/tests/air/*.ll`: Konstantfarbe,
  Textur+UBO, Vertex, Compute-SAXPY über SSBOs, 1D-Array-LUT) prüfen die ir3-Instruktionen. Compute brauchte
  `nir_lower_compute_system_values` (sonst Abbruch bei `load_global_invocation_id`).
- **Ethernet Opkts:** der Port meldet gesendete Pakete/Bytes/Fehler pro Ausgabe-Durchlauf
  (`ifnet_stat_increment_out`). [qemu] 2026-12-20 (`userland-ethtest3.log`, Stand b66441a): `en0` Opkts 101 /
  `en1` Ipkts 99, `en1` Opkts 91 / `en0` Ipkts 91, Oerrs 0; im selben Lauf keine `[Q8B-GPU]`-Zeile (Spike ohne
  Boot-Arg stumm).
- **GPU P1 (013c7c6 … 9301572), alles `[host]`, noch nicht im Kext verlinkt:** aus PDDRMmsm @ 6c726b7 (MIT-Option,
  Hinweis erhalten) portiert und unter ASan/UBSan + freestanding getestet, mutationsgeprüft (`tests/test_q8b_gpu.py`):
  `gpu_a690_init` (hw_init 148 Writes + CP-Protect), `gpu_smmu` (Tabellen, map/unmap, Bank-Setup; fail-closed bei
  Flush-Timeout, priv/RO-Rechte), `gpu_gmu` (Firmware-Blöcke, HFI), `gpu_gmu_boot` (RSCC/PDC, Boot-Writes,
  HFI-Nachrichten), `gpu_ring` (PM4, Ring, Submit, Fences), `gpu_gpucc` (Clocks, CX-GDSC). Datentabellen per Hash
  gegen den PDDRMmsm-Quelltext nachgerechnet. **P0 (a6c8ce7):** Task 2/5 erledigt (Spec verweist auf die Module;
  Warte-Budgets = Upstream, HFI-Ack 1 s). **Task 4 (b8915da):** `make_bundle.py --gpu-fw DIR` legt SQE und GMU als
  eigene Bundle-Segmente unter `topOfKernelData`; `/chosen/malum-gpu-fw` reg = `<sqe_pa sqe_size gmu_pa gmu_size>`
  über `FIX_PHYS` — **kein ABI-Bump**; host-getestet durch Validator + Fixup-Harness des Loaders. Kext-Seite (Knoten
  lesen) folgt in P2.
- **AIR→NIR→ir3 Offline-Compiler (e1b3f98 Design, c9e19b5 Mesa-Pin, danach air2ir3):** `build_mesa_pin.sh` baut
  Mesa `8deb2050a62` nativ auf macOS (V3D + ir3 aus einem Baum; V3D-33er-Lauf byte-identisch). `air2ir3`
  (`-DAIR2V3D_WITH_IR3=ON`) kompiliert **33/33** SkyLight-Shader für FD690 `[host]`; Mesas `ir3-disasm` dekodiert
  jede Instruktion, zwei Läufe sind byte-identisch (`tests/test_air2ir3.py`, Notiz
  `docs/research/2026-12-20-air2ir3-skylight-run.md`). Nur Default-Function-Constants; was die A690 rechnet, ist
  unbelegt.
- **Stub G11 (ABI 9, 0aa6f54):** Loader übergibt die gpucc-Basis; der Stub liest CX/GX-GDSC nach EBS und loggt
  sie (QEMU: Skip-Pfad ohne gpucc-Knoten belegt).
- **Board-Dateien:** `~/Downloads/radxa-dragon-q8b` (noch ABI 8, Neubau nach Ethernet Task 8; Bundles relay / relay-8cpu / kext-ncm +
  `LIESMICH.txt`). Erster Board-Schritt: Probe ohne Bundle → `probe.txt` + `fw.dtb` zurück.

## 3. Laufend / offen (zum Aktualisieren dieser Datei)

- **Alle Recherche-Agenten integriert** — Runde 1 (AIR-Toolchain, NIR→A6xx-Backend,
  Metal-Plug-in-Vertrag) und Runde 2 (GPU-Hang-Recovery, PCIe-RC, Minimal-WindowServer-Shader-Set,
  MDSS/DP+SMB2351). Keine offenen Recherche-Agenten mehr; siehe §2/§4.
- **P0 im GPU-Port-Plan:** Tasks 2, 4, 5 erledigt; Task 6/7 brauchen das Board. **P1** erledigt (Module oben).
- **GPU-Plan-Review (§9 im Plan, 2026-12-19):** G11 kommt auf dem Q8B nicht aus der Probe (UEFI auf EL1);
  der Stub muss die GDSC-Wörter nach EBS lesen. Der Spike läuft nur mit Lüfter-Beleg (G1a). EL2 ist entschieden.
- **Board-Spike (GPU)** erst nach Spec-Reife, mit G11 aus dem Stub nach EBS und mit Lüfter-Beleg (G1a) oder
  Taktbegrenzung; alle Hardware-Claims bis dahin als *unverifiziert* markieren.

## 4. Wichtige Entscheidungen (nicht revidieren ohne neue Evidenz)

- **Route A** (nicht Route B): minimaler A690-Kernel-Service → GMU/CP-Gate → headless
  Shader-/Runtime-Test → Stock-IOGPU/Metal-Plug-in.
- **EL2 ist entschieden:** Das Malum-Design braucht EL2 (Port-Spec G1: Sysreg-Traps, PSCI-Relay). UEFI läuft
  auf dem Q8B auf EL1 unter Gunyah; EL2 kommt bei `ExitBootServices` (BIOS Hypervisor Override) oder der Loader
  verlässt Gunyah selbst per SMC. Folgen: ADSP/Lüfter braucht qebspil (G1a); Zap-Shader ohne Gunyah offen.
- **Kext auf EL1:** Der Kext läuft in **EL1 inside XNU**; nur Loader/EL2-Stub laufen auf EL2. Jeder Kext-MMIO-
  Zugriff ist ein EL1-Zugriff (ungetaktete Bereiche → Abort/Panic).
- **Chip-Identität** kommt aus dem Firmware-DTB-`compatible` (`qcom,adreno-690.0`), **nicht** aus einem
  Chip-ID-Register-Read.
- **SECVID-Fallback:** `RBBM_SECVID_TRUST_CNTL = 0` (Zap-less) ist **Upstream-Standard**
  (`a6xx_gpu.c:1499-1520`, `dev_warn_once`), kein experimenteller Trick; PDDRMmsms hartes Scheitern ist
  die Abweichung. Sicherheits-Offenlegungspflicht (CP ohne Zap-Shader) bleibt bestehen.
- **SMMU-Walks:** PDDRMmsms Non-Cacheable-Walks (TCR `0x80100010`) sind eine **Deviation vom Upstream**
  (Upstream = kohärente WBWA/IS-Walks via `dma-coherent`); hardware-beobachtet (FSR `0x80000402`).
  → Policy-Flag, Entscheidung an Q8B-Evidenz (G9/G11).
- **SMMU-500** wird von `arm-smmu.c` + `arm-smmu-qcom.c` behandelt, **nicht** `arm-smmu-v3.c`.
- **`a6xx_rm.c` → `a6xx_gpu.c`** (Linux-Baum reorganisiert).
- **PCIe ist der Flaschenhals,** nicht die Peripherie: kein übertragbarer Stock-PCIe-Root-Treiber
  (Malum braucht eigenen RC-Treiber); Stock-`IONVMeFamily` ist vendor-frei; **Ethernet hat keinen
  Stock-Pfad** (reiner Custom-Kext).
  *Nachtrag 2026-12-19:* Für **NVMe** ist kein RC-Treiber nötig — der gebaute G10-Pfad nutzt den von der
  Firmware konfigurierten RC/BAR (laut Firmware-Notiz `[hoch]`) und den eigenen `nvme_core`-Kext, nicht
  `IONVMeFamily`; QEMU-belegt (§2a). Ein RC-Treiber wird erst für Hotplug, MSI (iMSI-RX) oder Slots nötig,
  die die Firmware nicht hochfährt (leerer Slot → RC aus).
- **PCIe-MSI muss iMSI-RX sein** (nicht GIC-ITS wie Mainline-Linux): XNUs `AppleARMGICv3` fährt keinen
  ITS; Vektor-Encoding bleibt `[open]` (TRM nicht öffentlich). Minimaler NVMe-Pfad über pcie2a (M.2 Slot 1,
  direkter Endpoint, ohne Switch). Details: `q8b-pcie-rc-stock-iosource-findings`-Notiz.
- **Type-C-Policy liegt auf dem ADSP** (SMB2351 nur SPMI-Charger; CC/PD via `pmic_glink`).
- **HDMI ist entkoppelt:** CH7218A = treiberloser Protokoll-Konverter; eigentliche Display-Arbeit ist der
  **DP-Controller-Treiber (MDSS)**; GOP/`display_q8b` ist nur Stage 3a.
- **AIR 2.9** ist kompatibel (Stock-27 vs. `malum-air2v3d`); Frontend wiederverwendbar, Backend (ir3) +
  Binding-ABI neu.
- **Backend-Wahl:** Mesa **`ir3`** (Turnip-Geräte-DB FD690, MIT) ist der einzige ernste NIR→A6xx-Compiler;
  **`nak` existierte nie in Mesa** (Korrektur — nicht mit Nouveau/NVK-nak verwechseln). Userspace-Daemon
  empfohlen (Kernel-Kext unrealistisch), Offline-Compiler über die 33 WindowServer-Shader als erster
  Meilenstein. **Mesa-Commit für AIR-Frontend und ir3-Libs gemeinsam pinnen** (NIR-ABI instabil).
- **Metal-Plug-in-Route (host-verifiziert, 27.x):** Platform-/Non-PCIe-GPUs binden über dieselbe
  IOGPU/IOAccelerator-Matching-Route wie PCIe (`AppleParavirtGPU`-Präzedenzfall). Route A startet mit
  **Modus B** (`_MTLDevice`-Subclass, Pi-5-Beweis); **Modus A** (`IOGPUMetalDevice`-Subclass + private
  IOGPU-User-Client-SPI) ist das langfristige Ziel. Headless-Tests müssen `MTLCopyAllDevices` nutzen
  (nicht `MTLCreateSystemDefaultDevice`). AIR→ISA-Lowering passiert plug-in-seitig (`AIRNT*`-Schnittstelle)
  oder via vorab kompilierter Binaries; `MTLCompilerService` ist nur das quelle-nahe Frontend.
  Tier-1-sicher: `argumentBuffersSupport=1`, `readWriteTextureSupport=1`, `supportsFamily:` Apple1..4/
  Mac1..2/Common1..3, `maxIndirectBuffers` nur wenn tatsächlich implementiert (sonst Assert).

## 5. Datei-Landkarte

| Bereich | Pfad |
|---|---|
| Engineering-Regeln | `AGENTS.md` |
| Roadmap / Überblick | `ROADMAP.md`, `README.md` |
| Recherche-Notizen (datiert) | `docs/research/` (+ `README.md`-Index) |
| Implementierungspläne | `docs/superpowers/plans/` |
| Specs / ADRs | `docs/superpowers/specs/` |
| AIR→NIR→V3D-Frontend | `malum-air2v3d/` (`src/air_to_nir.cpp`, `src/v3d_backend.cpp`) |
| Zweites AIR-Frontend (HakiOS/DarwinTV, MIT) | `malum-metal/air/` (`airspec.c`) |
| Metal-Runtime / IOGPU (Pi-5-Vorlage) | `malum-metal/` (`MalumV3DMetal.m`), `malum-kext/malum_v3d_service.cpp` |
| Q8B-USB-Gadget | `malum-kext/usbdev_abi.hpp`, `dwc3_dev.*`, `usbdev_q8b.*`, `usb_epq.hpp`, `usb_q8b.*` |
| Q8B-Loader (UEFI) | `malum-xlate/q8b/efi_loader.c`, `efi_out.c`, `efi_rproc.c` (qebspil), `q8b_gunyah.h` |
| Q8B-EL2-Stub | `malum-xlate/malum_el2.c` (+ `q8b/q8b_vgic.c`, `q8b_smmu500.h`, `q8b_smmuv3.h`) |
| Bundle-ABI / Layout (pure C, host-getestet) | `malum-xlate/q8b/q8b_abi.h`, `q8b_layout.c/.h` |
| Bundle bauen | `malum-xlate/q8b/make_bundle.py`, `q8b_bundle.py`, `q8b_dt.py`, `malum-xlate/trustcache.py` |
| Q8B-Kext (NVMe, Display, USB) | `malum-kext/malum_q8b_entry.cpp`, `nvme_core.cpp`, `display_q8b.cpp` |
| QEMU-Belege | `malum-xlate/q8b/qemu_smoke.py`, `qemu_xnu.py` |
| Host-Tests | `tests/test_q8b_loader.py`, `test_q8b_stage1b.py`, `test_q8b_userland.py`, `q8b_layout_harness.c` |
| Board-Dateien (außerhalb des Repos) | `~/Downloads/radxa-dragon-q8b/` (Stick, Bundles, `LIESMICH.txt`) |
| Stub-Baseline + Check (außerhalb) | `~/Downloads/radxa-dragon-q8b/dev-baseline/stubcheck.sh` |

## 6. Regeln & Constraints (verbindlich)

- **Auf Deutsch** antworten/teilen.
- **Evidenz strikt trennen:** `[host]` (Live-Inspektion auf diesem macOS-Host), `[oss]`
  (Open-Source-Code/Doku), `[forum]` (Forum/Blog/Log), `[open]` (offen). Host-, Emulator- und
  reale-Board-Ergebnisse nie vermischen.
- **Keine Q8B-Hardware-Claims** — es gab keinen Board-Lauf. „Verifiziert" nur mit präziserem Scope + Evidenz.
- **Recherche-Notizen:** `docs/research/YYYY-MM-DD-thema.md`; Korrekturen als **datierten Nachtrag**
  (keine stillen Overwrites); README-Indexzeile ergänzen.
- **Implementierungspläne** gehören nach `docs/superpowers/plans/`.
- **Kein fake Erfolg / keine Platzhalter** als fertige Implementierung (`AGENTS.md` §3).
- **Teststand (2026-12-19, `e62fc00`):** `LLVM_BIN=/opt/homebrew/opt/llvm/bin python3 -m unittest discover -s
  tests` → 262 OK, 7 skipped; `malum-xlate/q8b/qemu_smoke.py` ALL PASSED; Pi-5-/QEMU-EL2-Stubs byte-identisch
  zur Baseline. Commits ohne Hinweise auf KI-Werkzeuge, keine Trailer.

## 7. Nächste Schritte (priorisiert nach den Nutzer-Prioritäten, §1)

**Mit Board** (UART-Adapter bestellt):
1. Probe ohne Bundle → `probe.txt` + `fw.dtb` auswerten (G1/G1a/G5/G10; G8/G9/G11 meldet die Probe auf EL1
   nicht). Danach Bundles laut `LIESMICH.txt`; zuletzt USB-NCM mit dem Mac über ein USB-C-Messgerät.

**Ohne Board:**
1. **Ethernet:** unter QEMU durch (Opkts bestätigt 2026-12-20); Board offen.
2. **NVMe-Userland:** Geräteidentität im DT gesetzt (80687e2: Seriennummern, Modell, Region, chip-id FE00,
   board-id 0x20). QEMU-Lauf 2026-12-20 (30 min, `userland-identity.log`): 0 Panics, **0** „crashed:
   mobileactivation“-Zeilen (vorher 8, erste ab Zeile 1214; der neue Log läuft bis Zeile 1682).
   `ReportCrashService` ist ähnlich aktiv wie vorher (32 vs. 33 Keystore-Anfragen): stille, gemeldete Abstürze
   sind damit nicht ausgeschlossen. Aktivierungs-Attestierung scheitert in VMs ohnehin by design (Recherche B1).
3. **GPU** (Priorität 5): P2-Spike Schritte 0–12 gebaut und host-getestet (10 = ir3-Compute cs_iota per IB,
   11 = cs_saxpy mit Float-FMA und Konstanten-Buffer, 12 = erster Draw: RECTLIST über VS+FS in ein 32×32-RGBA8-
   Target im Sysmem, nach turnips r3d-Pfad; Dispatch- und Draw-Wörter gegen Mesas a6xx-Header geprüft;
   SMMU-Fault-Dump bei Fehlern ab Schritt 4) (`gpu_spike*.cpp` mit Fake-GMU/-CP,
   `gpu_a690_spike.cpp`); am Board schrittweise mit `malum_gpu_spike=N` (+ `malum_gpu_cooled=1` ab Schritt 2).
   Ohne Board offen: Bundle mit `--gpu-fw` (a660_sqe.fw, a660_gmu.bin aus linux-firmware) bauen.
   **P3 (Kernel-Dienst) im Q8B-Kext `[board]` angemeldet; erster Client-Auftrag hängt, Reset reißt den SoC mit (Bring-up-Spec, „Board results“):** `gpu_a690_vm/queue/service/uc` +
   `gpu_a690_accel` (`MalumA690Accelerator`/`IOAccelA690UserClient`, msm-artige Methoden GET_PARAM, GEM_NEW/INFO/
   CLOSE, SUBMIT, WAIT; Puffer per clientMemoryForType(Handle)); Übergabe nur aus einem Spike-Lauf, der bei
   Schritt 9 endet; Watchdog (5 s ohne Fence-Fortschritt → Hang, Queue gestoppt). Board-Test:
   `malum_gpu_spike=9 malum_gpu_cooled=1 malum_gpu_accel=1`, dann `malum-xlate/q8b/a690_probe` (Build-Zeile im
   Kopf der Datei). **Turnip auf macOS `[host]`:** `malum-vk/` (msm-Shim `malum_msm.c`, libdrm-Teilmenge
   `libdrm_malum.c`, IOKit-Backend) + Mesa-Patch `malum-vk/turnip/0001-*.patch`, Build
   `malum-vk/turnip/build_turnip_macos.sh [--fake]`; der echte Turnip läuft auf dem Host gegen den echten
   Dienst-Code auf dem Fake-CP durch (Instanz, „Turnip Adreno (TM) 690“, Gerät, Speicher, leerer Submit, Fence).
   Board-Test: LIESMICH Schritt 12 (`turnip_smoke`). **GPU-Reset nach Hang `[host]`** (cf86760, 4793ad8):
   Linux-Force-Off-Reihenfolge, dann Schritte 2–9 auf demselben Speicher; verlorene Fences bleiben kIo; ein
   gescheiterter Reset ist endgültig. hw_init: UCHE-Trap auf Linux-Wert. Danach: echte Command-Buffer
   (Draw/Dispatch, Recherche R2), IRQ-Fences (R3), GPU-Takt/-Temperatur, SCM-Aperture am Board. Details im
   Plan, „P3 progress“.
5. **Scope-Audit 2026-12-21:** `docs/superpowers/plans/2026-12-21-q8b-roadmap.md` listet alle Bereiche bis „alles
   läuft“ mit Stand, Lücke und Priorität. Neu und ungeplant waren: Wärmeschutz/CPU-Takt (Priorität 1 wegen
   passiver Kühlung), GPU-Takt, Neustart/Aus/Idle, Display-Modi, Audio, WLAN/BT (M.2-Karte tauschbar; der
   vma2-Kernelcache nennt `AppleBCMWLANCore`), Video. Recherche dazu: `~/Downloads/radxa-dragon-q8b/recherche-2/`
   R1–R5 (Multi-Agent-Aufträge für opencode); Pläne folgen je nach Antwort (Liste im Roadmap-Dokument).
6. **Wärmeschutz `[host]` (f4642ba):** `q8b_thermal*.cpp` liest die vier tsens-Controller wie Linux (nur lesen,
   nichts programmieren), startet als Erstes im Kext, schaltet bei ≥ 105 °C an zwei Abfragen nacheinander per
   PSCI SYSTEM_OFF ab; loggt einmal den EPSS-Zustand beider CPU-Domänen. Boot-Args `malum_thermal=0`,
   `malum_thermal_crit=<°C>` (40–105, zum Testen des Pfads); QEMU-Profile setzen `malum_thermal=0`. Grundlage:
   R5-Antwort (`recherche-2/R5-luecken-ANTWORT.md`), Registerangaben gegen Linux-Quelltext geprüft.
   b9a0797: GPU-Drosselung (gpuss-Sensoren ≥ 85 °C, aus unter 80 °C: jeder SUBMIT wartet 8 ms). a69504b:
   Display-Probe (`malum_disp_probe=1`, nur mit GOP): roh geloggte DP2-/MDP-/INTF_6-Register für die
   Modeset-Planung. Board-Dateien 2026-12-21 abends: alle Kext-Bundles auf f4642ba, gpu-accel auf b9a0797,
   neu `thermal-test` (Grenze 40 °C) und `disp-probe` (a69504b); vorige in `alt-4793ad8/`.
8. **Upstream-Merge (Branch `q8b-upstream`, 2026-12-21):** 317 Commits aus Cam396/main (Rosetta 2, Cache-Fixes in
   malum-xlate, nativer WLAN-Menü-Treiber über IO80211, air2nir/mfcs/mfrp, USB/NVMe-Fixes, RO-Region des Kexts).
   Konflikte gelöst: Pi5-Dateien = Upstream (Pi5-Objekte byte-identisch zum reinen Upstream-Build, EL2 pi5/qemu
   ebenso); OSMetaClass-Lock jetzt über Upstreams `osmetaclass_lock.cpp` (unser `mod_load_begin/end` ruft es);
   `iomfb_pi5` bleibt nur für Q8B; USB-Sticks warten auf dem Q8B, bis Root gewählt ist (`boot_device_q8b.cpp`).
   Board-Bundles für Dienstag bleiben auf `q8b-port`. Offen danach: `vma2_arm64_e.img` mit dem neuen
   `malum_xlate.py` neu erzeugen (erst dann wirken Cache-Fixes/Rosetta/FlagM), Upstream-NVMe-Verbesserungen in
   `nvme_core.cpp` übernehmen, trap_census (Rosetta-Policy-Flags) für Q8B.
7. **USB-Host (Tastatur, Maus, Hubs, USB-Speicher):** fehlte bisher ganz (die Roadmap führte USB fälschlich als
   gebaut). Jetzt läuft der Pi5-xHCI-Treiber `xhci_rp1.cpp` in seiner Q8B-Form (`#ifdef MALUM_Q8B`: DMA = physisch,
   ein Controller, DWC3-Globals nur wenn im Fenster; der Pi5-Build bleibt byte-identisch, geprüft per ELF-Vergleich)
   auf dem Multiport-DWC3 `usb@a400000` (USB-A-Buchsen). Vorprüfung `q8b_usb_host.cpp`: usb30_mp-GDSC und drei
   Takte an (sonst nicht anfassen), Stream 0x800 per S2CR auf Bypass um apps_smmu (gleiche Regel wie der Stub
   fürs Gadget). Am Board nur mit `malum_usb_host=1`. QEMU-Beweis: `qemu_xnu.py --usb-host` (qemu-xhci + usb-kbd +
   usb-mouse, `highmem-ecam=on`, Testbuild `--xhci-qemu` findet den Controller über die ECAM).
4. **Board-Dateien für Dienstag (2026-12-22) gebaut, Stand 0bdabce:** Loader + 11 Bundles (relay, relay-8cpu,
   kext-ncm, userland, gpu-step1/9/10/11/12, gpu-accel) + `a690_probe` in `~/Downloads/radxa-dragon-q8b/bundles`
   (LIESMICH Schritt 11 für den Accelerator); alte Dateien in `alt-1884f2e/`. gpu-accel danach mit `turnip/`
   (Turnip, libdrm, turnip_smoke) in der TrustCache neu gebaut (LIESMICH Schritt 12), vorherige in `alt-0bdabce/`. QEMU-Smoke (Loader+Stub) grün.
   2026-12-21: gpu-step1/9–12 auf cf86760 (UCHE-Trap), gpu-accel auf 4793ad8 (GPU-Reset) neu; Loader unverändert;
   vorige in `alt-a76d660/`.
   (`gpu_a690_spike`, Boot-Arg-gated) auf den P1-Modulen, inkl. Lesen von `/chosen/malum-gpu-fw`.

## 8. Offene Fragen / Blocker

- **EBS-Retry (entschieden 2026-12-19):** ein Retry bleibt. Linux' EFI-Stub (`efi_exit_boot_services`) wiederholt
  ebenfalls genau einmal („the spec implies one retry should be sufficient, which is confirmed against the EDK2
  implementation"); eine Schleife wäre spekulativ.
- **Push:** gepusht bis vor 0aa6f54; alles danach (G11, qemu_xnu-Root, Ethernet Spec/Plan/Tasks 1–3, Konsolen-
  Eingabe) ist lokal. Nur nach Rückfrage pushen.
- **Board-abhängig (unverifiziert):** G11/Power-State nach UEFI; PHY-Zustand nach EBS; SMB2351-Register-
  Sequenz; FPC/I-PEX/Lane-Mapping; DP-Port-Zuordnung; Silkscreen J15/J8 ↔ USB-C0/C1.
- **Host:** `xcrun metal` nicht lauffähig (Metal-Toolchain-Komponente fehlt) → kein frisches
  `.metal`→`.air` auf diesem Host prüfbar.
- **`malum-air2v3d`:** LLVM nicht gepinnt (`llvm-config` vom PATH); 64-Bit-Int-Mappping auf 32 Bit
  korrektheitskritisch zu prüfen.
- **Prior Art:** Chlorophyll-Archivgründe (a6xx AIR→ir3) vor Neuentwicklung lesen.
- **AIR→NIR→IR3 für A6xx** steht offline (`air2ir3`, 33/33 SkyLight + 14/14 FC-Zweige, Golden-Tests); offen
  bleiben GPU-Ausführung (P2-Board-Spike), Kernel-Dienst (P3) und die Metal-/WindowServer-Anbindung (P4), der
  größte Block. Gecaptete WindowServer-Shaders sind **kein** allgemeiner Metal-Support.
- **33/33-SkyLight-Claim** (`ROADMAP.md`/`README.md`/Porting-Guide): **verifiziert `[host]` 2026-12-19** —
  33/33 kompilieren fehlerfrei aus dem aktuellen Baum (`air2v3d-skylight-verification-run`-Notiz);
  der `sample_texture_1d_array`-Hard-Reject (`air_to_nir.cpp:918`) wird nicht ausgelöst, weil der Call in
  FC-gated Dead-Code liegt und `specialize_air_module` ihn vor `air_to_nir` eliminiert.
  FC-Varianten-Lauf **erledigt `[host]`** (Notiz-Addendum): `enable_cc`-Reaktivierung hard-rejectet in
  4 Funktionen sauber (`sample_texture_1d_array`); `enable_pcc` (FC7) **crasht** (SIGABRT,
  NIR-Validate-Assert — Robustheits-Defekt, separat zu beheben); 12/14 UberCompositeFragment-FC-Zweige
  clean. Rest offen: „0 Spills" ungeprüft (CLI reportet kein `spill_size`), Semantik/GPU unverifiziert.
  macOS-Build-Portierbarkeits-Fixes für `malum-air2v3d` **angewendet** (2026-12-19):
  `CMakeLists.txt` — `-Wl,--start-group/--end-group` entfernt (ld64 kann das nicht; die
  `MESA_ARCHIVES` haben keine Zirkularabhängigkeiten) und `zstd` via `find_library` gebunden
  (Homebrews `/opt/homebrew/lib` liegt nicht im ld64-Default-Suchpfad); `build_air2v3d.sh` —
  `nproc` (GNU/Linux) durch `nproc || sysctl -n hw.ncpu`-Fallback ersetzt.
- **IOGPU-User-Client-ABI (Modus A)** + **`AIRNT*`-Plug-in-Vertrag:** privat/versionsabhängig; nur via
  KDK/vma2-Reversing oder Paravirt-Plug-in-Dylib (Cache-File 44) zugänglich.
- **Trust/Signierung auf `vma2`:** besteht die `KernelExtensionManagement`-Prüfung für ad-hoc-signierte
  Bundles ohne zusätzliche Patches?
- **Display-Timing ohne DCP:** CVDisplayLink-/VRR-Quelle für WindowServer-Scanout auf Q8B offen.