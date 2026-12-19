# macOS auf Nicht-Apple-ARM64 & Project Malum — Konsolidierte Recherche

**Stand:** 2026-12-19  
**Malum-Branch:** `q8b-port` (Basis-Commit `2877567`, plus unversionierte Q8B-Userland-WIP)  
**Ziel:** Ein einziges Handoff-Dokument für Folge-Sessions zu Pectin, UniXNU, Snapintosh, PureDarwin, HakiOS, Q8B-Linux-Ökosystem und Pi-5-Fundstellen.

> **Hinweis für Folge-Sessions (Claude):** Diese Datei ist eine Momentaufnahme der Recherche. Vor Änderungen den aktuellen Branch-Stand und [`AGENTS.md`](../../AGENTS.md) prüfen. Keine Hardware-Erfolge behaupten, die nicht auf einem Q8B bzw. Pi 5 belegt sind. Keine externen Dateien blind übernehmen — Hardware-Bindung, Laufzeitvalidierung, Sicherheitsgrenzen und Lizenz/Provenienz beachten. Projekt-READMEs/Statusangaben sind als Projektangaben gekennzeichnet, nicht als unabhängig verifiziert.

**Methode:** Read-only-Analyse; keine Änderungen an Malum-Code. Repos wurden temporär shallow geklont und Quellcode, Docs, Tests und Lizenzen geprüft. Einige Hosttests wurden im Rahmen der Recherche ausgeführt (Ergebnisse in Abschnitt 14); es gab **keine** Q8B-Hardwareverifikation. Pectin wurde auf Commit `3c57ff219238cadf153f8fd35af6b37692048cc3` geprüft.

---

## 1. Kurzfazit

Die relevantesten Quellen für Malum sind nicht die BCM2712-Treiber von Pectin, sondern wiederverwendbare Kernel-, Boot-, Root-, Sicherheits- und Testkonzepte:

1. **PureDarwin/PureDarwin** — aktiv, ARM64-Darwin mit **SC8280XP (ThinkPad X13s)**-Unterstützung inkl. `PDDRMmsm`, Adreno **A690**, GMU, GPUCC, SMMU500, `sc8280xp_dpu`, GENI-I²C und A690-/Display-Specs. Nächster Treffer für Q8B-GPU/Display; eigenes Darwin, nicht Stock-macOS.
2. **Pectin** — bester Bausteinspender für persistente xART-/EAN-Persistenz, Software-`IOAESAccelerator`, Root-Handoff/`boot-uuid`, Installer-Blueprint und Mach-O-/Test-Härtung; Pi-5-Treiber/DT/V3D sind nicht auf Q8B übertragbar.
3. **UniXNU** — UEFI-basierte XNU-Plattform mit nutzbaren Referenzen (SoftwareAES, ArmCpu/ArmDTPlatform, DarwinBoot, XnuPrelink, AdrenoFirmware/AdrenoPM4) und einem physisch belegten SM8550-Port (`sheng`). Keine SC8280XP-Unterstützung.
4. **Snapintosh + q1n1** — EL2-Monitor, installierter APFS-Root-Handoff, TrustCache-Pin-/Bound-Regeln, 19,2→24-MHz-Timebase und UEFI-EL2-Proxy; starke Referenz für Root-/Validierungsmechanik.
5. **UniXNU-Piano** — natives macOS 27.3 auf SM8750 mit **Gunyah auf EL2**, XNU auf EL1, Stock-APFS, native KC, TrustCache/Seed-Overlay. Wichtige Architektur-Alternative zu Malums EL2-Übernahme; GPL-2.0-or-later (nur Dateiausnahmen permissiv).
6. **sqlsec/Snapdragon-Hackintosh** — Stock-macOS 27.3 auf Snapdragon X Elite via UniXNU/DarwinBoot, ~45 XNU-Patches, ADT-Generator, native Treiber; andere SoC/GPU, aber gleiche Problemklasse.
7. **Q8B-Linux-Ökosystem** — kritische Betriebsfakten: EL2+DSP-Preload-Konflikt, ADSP/Fan-Abhängigkeit, SMMUv3-StreamIDs, A690-Firmware/Reset-Verhalten, Video-/NPU-Erkenntnisse.

**Zwei strategische Kernfragen für Q8B:**

- **EL2 vs. Gunyah:** Malum verlässt Gunyah/übernimmt EL2. Am Q8B erzwingt EL2 laut Community-Quellen einen DSP-Preloader (`qebspil`-Klasse), sonst fehlen ADSP/CDSP, Audio und die Firmware-Lüfterkurve; zudem werden QSEECOM/QTEE, TPM und EFI-Variablen als eingeschränkt berichtet. UniXNU-Piano zeigt, dass Stock-nahes macOS mit Stock-APFS auch **unter erhaltenem Gunyah auf EL2** laufen kann. Vor weiterem Q8B-Userland-Ausbau bewusst prüfen und als Hardware-Gate dokumentieren.
- **Timebase 24 MHz:** macOS/Swift scheint 24 MHz zu erwarten. Snapintosh präsentiert dem Gast 24 MHz, obwohl der Host mit 19,2 MHz läuft; UniXNU-Piano nutzt `droidvm-timebase-hz=24000000`; Pectin patcht Pi 5 per TF-A auf 24 MHz. Malums Q8B-Design erwartet aktuell 19,2 MHz aus `CNTFRQ_EL0` (Gate G4). Offener Prüfpunkt vor Swift-/Userland-Tests.

---

## 2. Aktueller Malum-Kontext & WIP

- Branch `q8b-port`, Basis-Commit `2877567`. Unversionierte WIP-Dateien: `malum-xlate/trustcache.py`, `tests/test_q8b_userland.py`.
- Q8B-Design: [`2026-12-16-radxa-dragon-q8b-port-design.md`](../superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md), A690: [`2026-12-16-q8b-adreno-research.md`](2026-12-16-q8b-adreno-research.md), [`2026-12-17-q8b-a690-bringup.md`](../superpowers/specs/2026-12-17-q8b-a690-bringup.md).
- Vorhandene Q8B-Bausteine: `malum-kext/malum_q8b_entry.cpp`, `nvme_q8b.cpp`/`nvme_core.cpp`, `dwc3_dev.cpp`, `usb_q8b.cpp`, `display_q8b.cpp`; `malum-xlate/q8b/q8b_dt.py`, `make_bundle.py`, `q8b_kernel.py`, `efi_loader.c`; Pi-5-Packer `malum-xlate/malum_pack.py`.
- Q8B-Einstieg `malum_q8b_before_find_bsd_root()` registriert aktuell Klassen und geht dann in `IOFindBSDRoot`. Sobald APFS-Root läuft, sind frühe Dienst-Initialisierung, Root-Validierung und `boot-uuid`-Publikation (u. a. für AppSSODaemon/WebKit) wahrscheinlich die nächsten kritischen Punkte.
- WIP-Teststand: `python3 -m unittest tests.test_q8b_userland -v` → 5 Tests grün, 2 Fehler: `make_bundle()` kennt `root_dev`/`extra_args` nicht, `q8b_dt.build_dt()` kennt `root_matching` nicht, `q8b_dt.ROOT_MATCH_SYSTEM` fehlt. Teile existieren im Pi-5-Packer, sind an Q8B noch nicht angeschlossen.
- Q8B hat bislang **keine physische Board-Verifikation**; Pectins `docs/status.md` belegt Pi 5/CM5/Pi500+, nicht Q8B.

---

## 3. Pectin vs. Project Malum

**Repo:** [Cosmo/pectin](https://github.com/Cosmo/pectin) (MIT; nennt Cam396/Project Malum in `ACKNOWLEDGMENTS.md`). Pectin ist ein angepasstes Darwin-Bringen-Projekt; Pi-5-Treiber, DT, TF-A-Patch, V3D/Mesa und Stage-2-EL2-Shim sind weitgehend BCM2712-spezifisch.

### 3.1 Persistenter xART-/EAN-Store

- [`kernel/runtime/nvstore_ean.cpp`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/runtime/nvstore_ean.cpp): persistenter Store auf eigener GPT-Partition, Umleitung von `AppleNVMeEAN`/xART-Zugriffen; `nvstore::verify_root()` (Z. 1050) prüft den Store gegen das gewählte Root-Volume; Root-Selektor-Matching (ab Z. 584) orientiert sich an XNUs `/chosen/root-matching` bzw. `boot-uuid`.
- GPT-Partitionstyp `F89ABB7A-0FAE-4FDF-8BE8-25943763B01B` in [`tools/prepare/layout.py`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/tools/prepare/layout.py); Hosttest `tests/drivers/nvstore_host_test.cpp`.
- **Relevanz:** Malum umgeht xART/EAN derzeit eher über Patches/Shims. Für Q8B-Userland ohne Apple-AVP/xART-Hardware ist ein persistenter Store die vollständigere Lösung.

### 3.2 Software-AES-Accelerator

- [`kernel/runtime/aes_accel.cpp`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/runtime/aes_accel.cpp): echter `IOAESAccelerator` (ECB/CBC/CTR, Immediate-/Quantum-Pfad), ersetzt das Stilllegen einzelner Aufrufer durch eine funktionierende Instanz.
- **Einschränkung:** fester UID-Key, kein geräteindividueller Schlüssel. Bring-up-tauglich, aber als Sicherheitsgrenze dokumentieren.

### 3.3 Root-Handoff und `boot-uuid`

- [`kernel/runtime/root_search.cpp`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/runtime/root_search.cpp): Z. 44 `nvstore::init()` früh vor der Root-Suche; Z. 77 `nvstore::verify_root(id, name)`; Z. 78 `bootdev::publish_boot_uuid(id)`.
- [`drivers/storage/boot_device.cpp`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/drivers/storage/boot_device.cpp): Z. 439–458 Installation von `/chosen/root-matching`; Z. 705 `publish_boot_uuid()` setzt `/chosen/boot-uuid` aus der APFS-Volume-Group.
- [`kernel/pack.py`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/pack.py) (ca. Z. 356): rollenbasiertes `root-matching` (`AppleAPFSVolume` + `System`) wie in Malums Pi-5-Packer; `boot_device.cpp` ergänzt UUID-/GPT-PARTUUID-basierte Auswahl und Validierung.
- **Design-Hinweis:** Rollen-Matching allein ist bei mehreren APFS-Installationen mehrdeutig. Pectins UUID-/PARTUUID-Validierung ist deterministischer; für Q8B ggf. Rolle + UUID kombinieren.

### 3.4 TrustCache-Packen und WIP-Prüfpunkte

`malum-xlate/trustcache.py` entspricht im Kern Pectins Merge-Logik in [`kernel/pack.py`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/pack.py) (ca. Z. 238–283): Merge in ein sortiertes v2-Modul, Löschen des Constraint-Category-Bytes 22, Ergänzen zusätzlicher CDHashes mit `hash_type=2`. Malums Version generalisiert zusätzlich auf v1 und nutzt `ValueError` statt `assert`. Offene Prüfpunkte vor dem Einchecken:

- `macho_cdhashes`: Fat-Header-Anzahl und -Bereiche, `FAT_MAGIC_64` (`0xCAFEBABF`), `LC_CODE_SIGNATURE`-Offset/Größe innerhalb des Slices, SuperBlob-Länge, CodeDirectory-Länge (`cd_len`) validieren; bei kaputten Inputs sauberes `ValueError` statt `struct.error`.
- Obergrenzen für Eintragszahlen setzen.
- Semantik bei doppelten CDHashes klären: Docstring „erster Eintrag gewinnt“, Extra-CDHash überschreibt aber möglicherweise denselben Key.
- Pectins `assert`-Stil nicht mitkopieren (`AGENTS.md` verlangt Laufzeitvalidierung äußerer Eingaben).
- **Vergleich Snapintosh:** dort zusätzlich gepinnte Basis, begrenzte Additionen und 20-Byte-Prefix-Eindeutigkeit/Sortierung (Abschnitt 7).

### 3.5 Pi-5-Timebase: 24 MHz statt 54 MHz

- [`third_party/tf-a/timebase.patch`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/third_party/tf-a/timebase.patch): stellt den Pi-5-Generic-Timer per TF-A-Patch auf 24 MHz, weil Swift-Concurrency offenbar fest mit 24 MHz rechnet (`nsec * 3 / 125`) statt `mach_timebase_info()` zu verwenden. Malum setzt in `malum-xlate/malum_pack.py` weiterhin 54 MHz; mögliche `Task.sleep`-/Deadline-Fehler. Ansatz: gepatchten, aus gepinntem TF-A 2.16.0 gebauten `armstub8-2712.bin` verwenden.
- **Q8B:** `CNTFRQ_EL0` wird mit 19,2 MHz erwartet und in `malum-xlate/q8b/q8b_dt.py` aus der gemessenen Frequenz gesetzt (Gate G4). XNU bekommt den Wert korrekt, Swifts 24-MHz-Annahme wäre ebenfalls falsch. Vor erstem echtem Swift-Userland-Test mit kleinem Concurrency-/Sleep-Test prüfen. Der Pi-5-TF-A-Patch selbst ist BCM2712-spezifisch.

### 3.6 Cache-Coherency-Patch

- [`kernel/patch.py`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/patch.py), „Fix 42“ (ab ca. Z. 22): patcht XNUs Cache-Maintenance real (`dc civac` mit `CTR_EL0`-Stride) und hängt `wimg_to_pte`/`pmap_set_cache_attr`/`bzero_phys` an, damit NC/WC-Seiten korrekt behandelt werden.
- Malum Pi 5 fährt bislang die Policy „Cache-Maintenance ist No-op, Treiber pflegen dcache selbst“. Pectins Ansatz ist langfristig weniger fehleranfällig; für Q8B weniger einschlägig.

### 3.7 KPI-/ABI-Werkzeuge

- [`kernel/interfaces/`](https://github.com/Cosmo/pectin/tree/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/interfaces): JSON-basierte KPI-Tabellen, Build-Checks für Pflichtsymbole, Vtable-Slot-Prüfungen, Kernel-Versions-/Hash-Prüfung sowie korrekte `OSKext::sKextLock`-/`OSMetaClass`-Lock-Reihenfolge in `iokit.cpp`.
- Malum hat mit `malum-kext/gen_vma2_kpi.py` und dem kürzlichen `sKextLock`-Fix viel Ähnliches — gezielt Verifikationschecks und ggf. fehlende KPIs (NVStore, AES, USB-Device-Controller) übernehmen, nicht neu schreiben.

### 3.8 Translator-/Mach-O-Härtung

- [`kernel/fileset.py`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/kernel/fileset.py), `tests/test_fileset.py`, `tests/test_bindings.py`: striktere Mach-O-/Patch-Bounds-Prüfungen und Negativtests. Referenz für `malum_xlate.py`/EL1-Shim und Bundle-Validierung.

### 3.9 NVMe

- [`drivers/storage/nvme/`](https://github.com/Cosmo/pectin/tree/3c57ff219238cadf153f8fd35af6b37692048cc3/drivers/storage/nvme): modularer Kern mit HMB-, SMART-, Identify- und Queue-Bausteinen sowie Hosttests. Malums `malum-kext/nvme_core.cpp` protokolliert HMB/SMART teilweise, implementiert aber nach aktuellem Stand keine echte HMB-Zuteilung. Pectins Pi-5-Anbindung ist nicht übertragbar; Protokoll-/SMART-/HMB-Bausteine für Q8Bs polled-UEFI-BAR0-Modell prüfen.

### 3.10 Installer und Reproduzierbarkeit

- [`tools/prepare/`](https://github.com/Cosmo/pectin/tree/3c57ff219238cadf153f8fd35af6b37692048cc3/tools/prepare): `sources.py` (IPSW-Hash-Prüfung), `apfs.py` (APFS-Container mit Rollen `System`, `Data`, `Preboot`, `VM`, Volume Group und xART-Zuweisung), `layout.py` (GPT: `BOOT` 1 GiB, iBoot-iSC 2 GiB, Store-Partition, EFI, APFS), `restore.py` (Restore, optional Account/SSH/Auto-Login), `prepare.py` und Swift-`PectinSetup` (Laufwerksauswahl, Schreiben, Verifikation, Auswerfen), `test_prepare.py`.
- Blaupause für reproduzierbaren Q8B-NVMe-/Installer-Pfad; Pi-5-spezifische Teile (`bootcode`, `config.txt`, `kernel_2712.img`, `armstub`) ersetzen.

### 3.11 Tests und Integritätsprüfungen

- [`tests/runtime.py`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/tests/runtime.py), [`tests/drivers/`](https://github.com/Cosmo/pectin/tree/3c57ff219238cadf153f8fd35af6b37692048cc3/tests/drivers): Bundle-/TrustCache-/CDHash-/Signatur-Verifikation, Ablehnung AMFI-überschreibender Boot-Argumente, atomare Dateiausgaben, Host-Treibertests gegen Fake-KPI-Schicht.

### 3.12 Grafik

Pectins `graphics/`-Stack ist groß und reifer, aber V3D/Mesa-spezifisch. Für Q8Bs Adreno 690 nicht nutzbar; für Pi 5 als Referenz für verbleibende Metal-Lücken denkbar. Wegen Größe und Third-Party-Anteilen nicht als Ganzes übernehmen.

**Nachtrag 19.12.2026 — AMD-RX-460-eGPU unter Pectin/macOS 27.2:** Jeff Geerling hat in seinem Pectin-Fork einen offenen PR (`geerlingguy/pectin#1`, Branch `amd-display`, 15 Commits, 19 Dateien, ~3.200 Zeilen) für eine Radeon RX 460 am externen Pi-5-PCIe1-Port (OCuLink/M.2, Gen 3 x1, 1366×768) veröffentlicht; Video: <https://www.youtube.com/watch?v=V1TM5RkwPPw>. Der Branch nutzt drei neue Bausteine: `platform/bcm2712/pcie_bars.hpp` (generisches BAR-Sizing/-Assignment + Hosttest), `drivers/pci/pcie1_devices.cpp` (Nicht-NVMe-Endpunkte als `IOPCIDevice`-Nubs veröffentlichen, BAR-Speicherdekodierung an, Bus-Mastering aus, Root-`UserClient` mappt BARs) und `drivers/pci/atom_bios.cpp` (Port des AMD-AtomBIOS-Interpreters aus Linux `amdgpu`, MIT; führt VBIOS-`ASIC_Init`/Displaytabellen aus). `pectin-amdgpu` macht Modesetting über VBIOS/DCE-11.2 und schreibt Testbild/Video/Desktop-Rechtecke per CPU in den VRAM-Scanout; `desktop` nutzt dafür privates `CGVirtualDisplay` + ScreenCaptureKit. **Grenzen:** kein DisplayPort, kein MSI, kein DMA, keine 3D-/Compute-/Metal-Beschleunigung, CPU zeichnet jedes Pixel, experimenteller Root-Tool-Pfad, offener PR. **Relevanz:** Für Q8B/A690 praktisch keine direkte Codeübernahme (Adreno ist kein PCIe-BAR-Gerät, AtomBIOS/DCE ist AMD-spezifisch); höchstens `pcie_bars.hpp`/das Nub-/BAR-Mapping-Muster als generische PCIe-Referenz und die Erkenntnis, dass macOS arm64 externe AMD-Karten ohne Apple-Treiber als CPU-gefütterten Framebuffer nutzen kann. Für einen Pi-5-Framebuffer-Fallback/Experimentalzweig in Malum wäre der Branch eine Portierungsbasis (Pectin-KPI/Namespace → Malum, Kext-RX-Budget, neueste Pectin-Basis fehlt), nicht für Metal-Beschleunigung. Keine Q8B-Hardwareevidenz.

### 3.13 Was von Pectin nicht übertragen werden sollte

- **BCM2712-Hardware:** Pi-5-Treiber, DT, TF-A-Patch, `platform/bcm2712`, V3D/Mesa, PCIe-/Display-/WiFi-/HEVC-Code — nicht passend für Q8B (SC8280XP, GICv3, GENI, DWC3, Adreno 690).
- **Stage-2-EL2-Shim:** Pectins GICv2-/Stage-2-Interrupt-Relay ist Pi-5-Bringen; Q8B hat bereits ein GICv3-vGIC-Relay.
- **Validierungsstil:** Pectins `assert`s in Pack-/Pipeline-Skripten nicht übernehmen.
- **Sicherheits-/Hardwareclaims:** `docs/status.md` belegt Pi 5, keine Q8B-Hardware; Pectins AMFI-/Signaturprüfungen sind gute Muster, ersetzen aber keine eigene Bedrohungsanalyse.
- **Lizenz/Provenienz:** MIT; bei Übernahme `ACKNOWLEDGMENTS.md`/Third-Party-Hinweise (Mesa, LLVM, TF-A BSD-3, Zephyr Apache-2.0, WebKit, Firmware-Restriktionen) erhalten. Keine Apple-Firmware/IPSW-Inhalte oder privaten Blobs einchecken. Pectins eigene Regeln: [`AGENTS.md`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/AGENTS.md).

---

## 4. Weitere neue Top-Funde

### 4.1 PureDarwin/PureDarwin — höchste direkte Relevanz für Q8B

- <https://github.com/PureDarwin/PureDarwin>
- Aktiv (Dez 2026), eigenes bootfähiges Open-Darwin/XNU mit UEFI-Loader (`xnu-loader` → `BOOTAA64.EFI` → XNU).
- Unterstützt laut Repo ARM64 inkl. **Lenovo ThinkPad X13s (SC8280XP)** mit DTB, GIC, GENI-I²C, TLMM, USB, SDHCI, WCNSS sowie **`PDDRMmsm`** (DPU/Adreno-A690).
- Relevante Dateien/Bereiche: `PDQcom*`, `PDDRMmsm` (`pd_msm_a6xx.c`, GMU, GPUCC, SMMU500, `sc8280xp_dpu.c`), `SC8280XP.h`, `spec/a690-sc8280xp-bringup.md`, `spec/sc8280xp-display.md`. Commits Okt–Dez 2026 zu A690-Bring-up, interrupt-getriebenen Fences, GPU-Pagetables und Display.
- **Nutzen:** konkrete A690-/DPU-/SMMU-/Clock-Sequenzen und Hardwarebeobachtungen auf einem SC8280XP-Gerät. X13s ist nicht Q8B; Board-Unterschiede (PCIe-Konfiguration, Display, Firmware) prüfen.
- **Was `PDDRMmsm` wirklich ist:** ein DRM/MSM-Kerneltreiber über PureDarwins `fbsdkpi`/`linuxkpi`-Kompatibilitätsschicht (DRM-Core, `add_fbsdkpi_driver`, Opt-in `pdmsm=1`), der die Linux-**MSM-DRM-uAPI** bereitstellt. Userspace ist Mesa **freedreno** (OpenGL/GLES) bzw. **Turnip** (Vulkan); PureDarwins Desktop (Argon/Wayland/X11) und Metal-Implementierung sind eigene Projekte. Das ist **nicht** Apples Stock-`IOGPU`/`IOAccelerator`/Metal-ABI: Stock-macOS-`Metal.framework`/WindowServer kann den Treiber nicht direkt ansprechen.
- **A690-Stand:** Code vorhanden (`pd_msm_a6xx.c`, `pd_msm_a6xx_gmu.c`, `pd_msm_smmu500.c`, `pd_msm_gpucc8280.c`, `sc8280xp_dpu.c`), inkl. BootArgs/Images und Hosttests; offene TODOs u. a. Ressourcen-Reclamation nach verifiziertem Hardware-Stop/Reset (`pd_msm_a6xx.c`), unklare/teilweise experimentelle Display-Mode-Setzung; die Spec-README nennt A690 teils noch „not yet implemented“ (Widerspruch zum Code → Status vor Nutzung verifizieren). Evidenz ist X13s, nicht Q8B.
- **Grenzen:** eigenes Darwin-/IOKit-/LinuxKPI-Umfeld, nicht Stock-macOS. Für Malums Stock-Kernel-Pfad ist eine **Brücke** nötig: entweder Treiberlogik in einen Apple-kompatiblen GPU-Kext/`IOGPU`-Pfad portieren und Metal/AIR darauf abbilden (NativeMetal-artig), oder Metal auf Vulkan/Turnip umleiten. Die reine Existenz von `PDDRMmsm` löst weder ABI- noch Metal-Userland-Problem; keine Q8B-Hardwareevidenz.
- **Lizenz:** `PDDRMmsm`-Dateien überwiegend `SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause OR MIT`; übrige PureDarwin/Qcom-Treiber dateiweise prüfen, Apple-abgeleitete Dateien APSL-2.0/Upstream. Firmware (`a660_sqe.fw`, `a660_gmu.bin`, `a690_zap.mdt`) liegt extern unter `/Library/Firmware/qcom` und gehört nicht ins Repo.

### 4.2 sqlsec/Snapdragon-Hackintosh — Stock-macOS auf Qualcomm-X1E

- <https://github.com/sqlsec/Snapdragon-Hackintosh>
- Berichtet natives macOS 27.3 auf Lenovo Yoga Slim 7x (Snapdragon X Elite X1E-78-100, Adreno X1-85): Insyde-UEFI → `UniXNU.efi` → `DarwinBoot.efi` → XNU auf EL1, Gunyah auf EL2.
- Enthält laut Repo: ~45 XNU-Patches, DarwinBoot-/EFI-Patches, native Kext-Quellen (NVMe, GOP-Display, Adreno X1-85, GENI-I²C-HID, DWC3-xHCI, WCN7850-WLAN, Bluetooth, Audio, VPU, Kamera), ADT-Generator, Build-Skripte, natives Metal-Plugin.
- **Nutzen:** vergleichbare Problemklasse (Windows-ARM-UEFI-Laptop, Qualcomm, Adreno, kein Apple-Bootpfad); Referenz für XNU-Patchorganisation, 4-KiB-Page-Handling, ADT/Boot-Window und Kext-Struktur.
- **Grenzen:** X1E/Adreno X1-85 (A7xx) sind nicht SC8280XP/A690; Hardwareangaben sind Projektangaben, nicht unabhängig verifiziert; nur ein Laptopmodell getestet.
- **Lizenz:** eigener Code MIT; Third-Party-Header MIT/BSD/APSL; GPL-Ath12k getrennt.

### 4.3 0x6e3078/ProjectMalum — Pi-5-Fork mit Fixes

- <https://github.com/0x6e3078/ProjectMalum>
- Malum-Fork (MIT), +27 Commits / −211 gegenüber upstream `main` (Stand Recherche).
- Enthält Pi-5-V3D-/Desktop-Fixes: Mesa-`pipe_context`-Shader-Kompilierung, Geschwindigkeit großer Shader, NIR-System-Values/Attributeless-VS, Llvmpipe-Replay, Texture-View-Swizzles, `malum-metal`-Fixes (RGBA16Float/sRGB/LUT/Readback), Cursor/IOMFB-Races, `malum-kext`-x18/Frame-Pointer-Flags sowie APFS-iSC-Helfer, macOS-Host-Pi5-Image-Builder, User-Provisioning und Post-Boot-Optimiser.
- PR #33 (Image-Builder) offen, #34 gemerged, #35 geschlossen; nicht upstream.
- **Nutzen:** Pi-5-Roadmap (V3D/Metal, Pi-5-Image-Erstellung); einzelne Hunk-Reviews gegen aktuellen Stand nötig.

### 4.4 Droid-VM/macOS-DroidVM — Tooling-Teile

- <https://github.com/Droid-VM/macOS-DroidVM>
- VM-/Gunyah-Weg, aber nicht-überlappende Werkzeuge: `k27/disk-tools/mkxart.c`, `setfirmlink.c`; `scripts/apfs-*.py`, `make-trust-bundle.py`, `make-macos-disk.py`; XNU-Patches (xnu-12377); `vtable-abi-diff.py`, `kext-kernel-imports.py`, `kc-vtable.py`, `gen-iomfb-abi.py`; `docs/k27-*`-Pläne.
- **Nutzen:** Disk-/APFS-/Trust-/ABI-Tooling und ABI-Diff-Referenzen; kein Bare-Metal-Q8B-Pfad. README teilweise veraltet, `REPO-LAYOUT.md` beachten.

### 4.5 Weitere, eher Referenz / nicht sinnvoll

- <https://github.com/HackSucks/HackintARM> — GPL-2.0-or-later, QEMU-validiertes Design (Gatehouse/Trestle/Lantern, virtuelle PCIe-/Apple-Plattform), keine physische Board-Evidenz. Nur Architekturideen; Code wegen GPL nicht in Malum.
- Tooling: `insidegui/TrustCache` (BSD-2, v1), `Lakr233/swift-trustcache` (MIT, v1) — v2/TXM nicht abgedeckt; `linux-apfs/apfsprogs`, `linux-apfs/linux-apfs-rw`, `sgan81/apfs-fuse` (GPL, Host-Inspektion); `apple-oss-distributions/xnu` (APSL-2.0, Referenz).
- **Nicht sinnvoll:** iDroid/`MacOS-on-Raspberry-Pi` (HLE/Userland, GPL-3.0), `reims-vgpu`/`metal2vulkan` (VM-Layer, dual GPL/LGPL), `darwin-vm` (SPTM-Oracle), alter x64-`DarwinBoot`, x86-OpenDuet. Pectin-/Malum-Forks außer dem obigen haben keine eigenen Commits.

---

## 5. UniXNU — Kernbausteine im Detail

**Repo:** <https://github.com/UniXNU/UniXNU>  
Architektur: BootShim → UniXNU-EFI-Manager (`unixnu.toml`) → DarwinBoot → XNU auf EL1. Profile u. a. `ipados-17.7.11-21H461`, `ipados-27.0.1-24A446`, `macos-27.3-26C5035r`. Standard: native XNU aus Quellen mit prelinked Apple-Kext-Collection, **16-KiB-CPU- + 4-KiB-GPU-Pagetables** (optional 4-KiB-CPU-Modus). Belegter Hardware-Port: nur Xiaomi Pad 6S Pro `sheng` (SM8550); QEMU-Smoke-Tests. **Keine SC8280XP/Q8B-Unterstützung.**

| Baustein | Befund | Nutzen für Malum |
|---|---|---|
| [SoftwareAES](https://github.com/UniXNU/SoftwareAES) | `NativeAES : IOAESAccelerator`; CBC/ECB/CTR; NIST-SP800-38A-KATs (128/192/256); Alignment-/Range-/Selector-Validierung; Schlüssel aus `/chosen/unique-chip-id` für Selektoren `0x8a4`/`0x899`/`0x89c`; optionale UID-Selector-Emulation ausdrücklich als schwach markiert. Hosttests (2) OK. | KAT-/Telemetrie-/Validierungsmodell für Malums `hw_crypt`/AES; selektorbasiertes Design für AppleImage4-Wartebedingungen. Kein Hardware-Schutz. |
| [QcomDwc3](https://github.com/UniXNU/QcomDwc3) | Subclasses `AppleUSBXDCI`/`AppleUSBXHCI`; UCSI-Statusmaschine; SM8550-PHY/Retimer; SMMU-Identity für Stream `0x40`. Host-UCSI-Test kompilierte/lief OK. **Achtung:** Hauptdateien BSD-2-Clause-Patent, aber `QcomEusb2Phy.h`/`QcomQmpUsb3.h` GPL-2.0-only; Root-`LICENSE` GPL-2.0. | UCSI-Rollenwechsel/Diagnoseideen; keine PHY-Header kopieren. Malums polled DWC3-Device-Backend bleibt eigene Architektur. |
| [ArmCpu](https://github.com/UniXNU/ArmCpu) | XNU-`IOCPU`-Treiber: GICv3-Distributor/Redistributor, PPI27/SGI0, SPIs, PSCI-Suspend, SPI-Sharing; `sheng_*`-Hooks. Hosttests: 318 + 1053 Checks OK. | Referenz für künftigen nativen XNU-ADT-Pfad; kein Ersatz für Malums EL2-`q8b_vgic.c`. |
| [ArmDTPlatform](https://github.com/UniXNU/ArmDTPlatform) | `IODTPlatformExpert`; verlangt `/cpus`, `/arm-io`, `/defaults`, `/options`, `/chosen`-NVRAM-Proxy. | Referenz für DT-Pflichtknoten/ADT-Pfad. |
| [DarwinBoot](https://github.com/UniXNU/DarwinBoot) | UEFI-XNU-Loader; strikte Mach-O-/Segment-/Ramdisk-Prüfung, Speicherfenster, 16K/4K-Layouts, TrustCache/ADT/Bootargs. Umfangreiche Hosttests PASS. `.vroot` ungetestet; Doku/Code teils uneinheitlich bei `MH_FILESET`. | Gutes Test-/Validierungsvorbild für `q8b/efi_loader.c`, `q8b_bundle.py`, `q8b_layout.c`. |
| [XnuPrelink](https://github.com/UniXNU/XnuPrelink) | Prelink-/ABI-Toolkit für XNU-Kernelcache und `MH_FILESET`; Relokation, Chained Fixups/PAC, Corecrypto-HMAC, unaufgelöste Symbole ablehnen, atomare Ausgaben. 60 Hosttests OK. | Methodik für Bundle-/Kernelcache-Prüfungen; nicht direkt für Stock-Kernelcache-Patching. |
| [VerifiedRoot](https://github.com/UniXNU/VerifiedRoot) | Kleiner Authenticated-Block-Primitiv: RSA-3072/SHA-256, Generations-Rollback, Constant-Time-Vergleich. | Sicherheits-/Validierungsmuster, keine Storage-/Board-Evidenz. |
| [AppleKeyStoreState](https://github.com/UniXNU/AppleKeyStoreState) | Closed-Boundary-KeyStore-Modell; reversible Software-Wraps, Selektor 43, ACL/Class; Hosttest OK. | Erst nach Q8B-Userland/Keychain relevant; kein Secure-Enclave-Ersatz. |
| [ArmSmmu4K](https://github.com/UniXNU/ArmSmmu4K) | SMMUv2/MMU-500-4-KiB-Tabellen, 2-MiB-Blocks, Ownership-/Quiescence-Regeln. | Für SMMU-500 relevant; **kein** Ersatz für Q8Bs SMMUv3 bei `0x14f80000`. |
| [QcomGeniSpi](https://github.com/UniXNU/QcomGeniSpi) | GENI-SPI mit Board-Clock/Pin, Linux-Register-Semantik, ein Hosttest. | Referenz; Q8B nicht belegt. |

**Lizenz:** Überwiegend BSD-2-Clause-Patent, ArmSmmu4K MIT; QcomDwc3 gemischt. Einzelne Lizenztexte nennen „ArmVirtPlatform contributors“ (Provenienz inkonsistent; vor Übernahme prüfen). UniXNU ist nicht pauschal „BSD“.

---

## 6. Adreno/Metal-Stacks — was auf A690 überträgt

**Q8B: Adreno 690 = `a6xx_gen4`, Chip `0x06090000`**, mit `a660_sqe.fw`, `a660_gmu.bin`, `a690_zap.mdt`, 4 MiB GMEM. Die aktiven UniXNU-/Snapintosh-Stacks zielen auf **A740/A750 (a7xx)** bzw. **X2-90 (a8xx, `0x44070041`)**.

| Repo | Ziel/Stand | Auf A690 übertragbar? |
|---|---|---|
| [UniXNU/Adreno740](https://github.com/UniXNU/Adreno740) | A740/A750, ABI v2, 16K-CPU/4K-GPU-Tabellen; wenige Hosttests, kein A6xx. | Register/Power/GMU-Tabellen **nein**; Struktur (IOGPU-Accelerator, Submit/IB, Fence/Recovery) als Referenz. |
| [UniXNU/NativeMetal](https://github.com/UniXNU/NativeMetal) | AIR 2.4–2.9 → NIR → IR3 → PM4; akzeptiert nur A740/A750 (`gen==7`). Manifeste zeigen 0/170 vollständige Resource-Bindings; Tests teils mit privaten Pfaden/Corpora. | Backend/Register **nein**; AIR-Frontend- und Differenztest-Ideen bedingt. |
| [UniXNU/AirNir](https://github.com/UniXNU/AirNir) | Kleines AIR-2.6/iOS-17.7→NIR→IR3, gen==7, limitierte Stages/Ops. | Nein (zu alt/schmal); NativeMetal-Konzepte vorziehen. |
| [UniXNU/AdrenoPM4](https://github.com/UniXNU/AdrenoPM4) | PM4-Type-4/7-Encoder; A740-Konstanten/-Raster/-Shader; host-testbar. | PM4-Framing und Hosttests ja, Konstanten für A690 neu aus Mesa/Linux erzeugen. |
| [UniXNU/AdrenoFirmware](https://github.com/UniXNU/AdrenoFirmware) | GMU-Firmwareblock-Parser, moderne HFI-Transport-/Startup-Struktur; README: „Modern A6xx/A7xx“, Votes aber A7xx-spezifisch; Software-Peer-Hosttests. | **Nützlichste Struktur:** Parser/HFI-Startpattern; A690-Firmware und Votes mappen/verifizieren. |
| [Snapintosh/SnapAdreno](https://github.com/Snapintosh/SnapAdreno) & [SnapMetal](https://github.com/Snapintosh/SnapMetal) | X2-90/a8xx; IOGPU + IOMFB; hvc-/Monitor-vermittelter Ring/SMMU; KDK-rekonstruierte Header nicht verteilt; GPL-2.0-Tabellen im Build; Status nennt Stalls/Displaydefekte. | Nein für A690; Monitor-Design passt nicht zu Malums eigenständigem XNU. |
| [Snapintosh/air2ir3](https://github.com/Snapintosh/air2ir3) | AIR→NIR→IR3, fest auf Chip `0x44070041`/a8xx; Coverage 32.125/32.136 (abhängig von privaten Apple-Corpora), 46/240 Imageblock-Targets verweigert. | Backend nein; AIR-Frontend/„Refuse statt Silent Fallback“/Differenztests als Muster. |
| [HakiOS graphics/arcturus](https://github.com/oosexgang/hakios-xnu-kernel) | MIT; A6xx/A7xx; PM4-Compiler, AIR→NIR→ir3 (Mesa), `fake_gpu`-PM4-Interpreter, `check-a6xx.py` mit 1652 Mesa-Registerkonstanten, Validation-Tests. README-Status weiter `gpu=0` (Software-Rendering). | Interessante A6xx-Referenz/Testmethodik, aber Lab-/QEMU-Stand, kein belegter Desktop; A690-Unterstützung nicht nachgewiesen. |

**Konsequenz für Q8B-GPU:** PureDarwin/`PDDRMmsm` liefert sehr wertvolle A690-Bring-up-/Kernlogik (GMU, SQE/Ring/PM4, SMMU-500, GPUCC, DPU) samt Spezifikationen und Tests, spricht aber die Linux-DRM/MSM-uAPI für Mesa/Turnip statt Apples Stock-Metal-ABI. Erste Linie bleibt Malums `drm-xnu` + Mesa Turnip/freedreno (a6xx) mit portierter PureDarwin-Logik oder ein Stock-kompatibler GPU-Kext plus Metal-Brücke (NativeMetal/AIR→NIR→IR3 oder Metal→Vulkan); der eigentliche Aufwand bleibt diese ABI-/Userland-Brücke. Native A740/A750- oder a8xx-Komponenten nicht kopieren. Firmware bleibt extern (linux-firmware/Qualcomm-Notices). A690-Bring-up ist auch ein **Reset-/Recovery-/Memory-Reclaim-Problem**, nicht nur „erster Frame".

**Nachtrag 2026-12-19 (AIR-Toolchain-Recherche):** Siehe
[2026-12-19-metal-air-toolchain.md](2026-12-19-metal-air-toolchain.md). Der HakiOS-Fork
**Scion-Project/scion-kernel** (~4500 Commits, aktiv Nov/Dez 2026) meldet in `docs/air.md`: 456
System-`.metallib`-Module gelesen, **321 NIR-valid + ir3-kompiliert, 255 numerisch identisch zu LLVM,
54 auf echter Adreno-GPU ausgeführt** (7 drawn, 23/47 kernels). Das ist eine deutlich weitere
Entwicklung als der hier notierte arcturus-README-Stand `gpu=0` — dieser bezog sich auf den
Original-Stand von `oosexgang/hakios-xnu-kernel`; die AIR→NIR-Schicht ist geräteunabhängig. Zudem:
**ry-diffusion/Chlorophyll** war ein a6xx-spezifischer AIR→NIR→ir3-Versuch (Adreno 630), jetzt
archiviert (2026-11-26); Nachfolger Crimson nutzt metal2vulkan/Turnip ohne AIR-Frontend.

---

## 7. Snapintosh & q1n1 — Boot-, Root- und Trust-Mechanik

- Snapintosh: <https://github.com/Snapintosh/Snapintosh>; q1n1: <https://github.com/Snapintosh/q1n1>
- Boot: A16-UEFI → q1n1 (UEFI-App, `ExitBootServices`, EL2-Proxy) → Snapintosh-EL2-Monitor → Stock-XNU (macOS 27, Build 26A428) auf EL1.
- Monitor: 348 `genter`-Sites für SPTM/TXM, DART, SART, NVMe, UAT, CPUTRACE, HIB, TXM usw.; Software-Walk der 16-KiB-XNU-Tabellen auf 4-KiB-Hardware-Shadow-Tabellen; AIC3/IPI-Emulation; **19,2-MHz-Hosttimer → 24-MHz-Gasttimebase**; SEP-/Signing-Calls nur eingeschränkt dokumentiert.
- Storage: virtuelle ANS2 (`AppleANS3NVMeController`/IONVMeFamily/RTBuddy) über Host-NVMe (`compat/nvme-host.c`, `compat/ans*`). Strikte Window-Prüfung: GPT-Typ/GUID/Bereich, nur bewaffnete Fenster, keine Out-of-Window-Writes, Admin-Befehle (Format/Sanitize/Firmware/Security) per Allowlist blockiert (`compat/ans-window.c`).
- **Installierter Root-Handoff** (`probes/xnuboot.py`, `docs/FULL-INSTALL.md`): setzt `/device-tree/chosen/{boot-uuid, apfs-preboot-uuid, root-snapshot-name}` und Root-Hash. **`boot-uuid` muss die Volume-Group-UUID sein, nicht die System-Volume-UUID**, sonst sucht dyld in einem nicht existierenden Preboot-Pfad; `root-snapshot-name` verhindert einen APFS-Panic. AuxKC per `kmutil` gegen KDK gebaut.
- TrustCache (`probes/trustcache.py`): gepinnte Apple-v2-Basis per Digest geprüft, nur begrenzte Additionen (Default max. 64, absolut max. 256), sortiert nach 20-Byte-Prefix, doppelte Prefixe abgelehnt (TXM-Binärsuche nutzt Prefix). **Deutlich restriktiver als Malums WIP-`trustcache.py`**, das Module merged und die Constraint-Category löscht.
- q1n1: MIT (außer GPL-2.0-only Host-Tool `tools/adreno_x2_protect.py`); m1n1-Fork. Bietet EL2-Proxy über USB-C-NCM zum Mac, eigenen xHCI/DWC3-Stack, Framebuffer-Konsole, Guarded-MMIO mit Exception-Markern, EL2-Chainload (~0,3 s), BootNext/Bootwindow-Steuerung, NVMe-/GPT-Survey, UCSI, Battery/Thermal, GPU-Power-up, DDR/LLCC-Votes. Kein Gast-Hypervisor/SMP.
- **Nutzen für Q8B:** Root-Handoff-Properties, TrustCache-/GPT-Validierung, Debug-Transport-/Guarded-MMIO-Konzepte, Testdisziplin. Hardware-/A16-Code nicht übernehmen.
- **Lizenz:** Snapintosh MIT + GPL-2.0-Komponenten (Adreno-IB-Tabellen, QEMU-Tracer-Patch); q1n1 MIT mit GPL-2.0-Hosttool.

---

## 8. UniXNU-Piano — EL1 unter Gunyah

- <https://github.com/lenzhang/UniXNU-xiaomipad8pro>
- Natives macOS 27.3 auf Xiaomi Pad 8 Pro (SM8750, Mac17,11), XNU auf EL1, **Gunyah bleibt auf EL2** (kein EL2-Takeover); BootShim → Mu-Silicium-UEFI → UniXNU/DarwinBoot; 13-GiB-Fenster; ADT `vmm-present 0`; Timebase-Workaround `droidvm-timebase-hz=24000000`.
- Stock-APFS (`linux_rootfs`/OS-DMG/SystemOS-Fenster), native KC mit 48 Apple-Kexten + nativen Kexten, TrustCache + Data-Seed, persistenter Data-Overlay auf Flash. Kein eigener APFS-Treiber. Vier nicht-öffentliche Build-Inputs (KDK-Header, Kext-Headers, Trust-Bundle, Data-Seed) verhindern saubere Reproduktion.
- **AppleImage4-Befund:** `AppleImage4 start` wartet auf einen `IOAESAccelerator`; fehlt er, blockiert `/defaults` und InterfaceNamer ~240 s. SoftwareAES implementiert `0x8a4`/`0x899`; andere Selektoren liefern `kIOReturnUnsupported`. Nicht-geheime `unique-chip-id` als Schlüsselbasis → kein Geräteschutz.
- Offen benannte Sicherheitsgrenzen: `mac-amfi-launch-permissive=1`, `piano-aks=1`, Sandbox-Patches 0090/0094, Library-Validation-Drop 0095, JOP-Key-Offload 0093, `ARMPlatformStandIn`/SEP-Stub. Kein Keybag-/Passcode-Schutz.
- Evidenz: `docs/STATUS.md` trennt Hosttest/QEMU/Tablet; Tablet-belegt sind u. a. Disk-Boot, persistenter Data, Metal Adreno 830 via Turnip/Vulkan, Safari WebGPU, HW-Videodecode; Fehler wie Firefox leer, SIGBUS, Sleep-Wake ~2 s dokumentiert.
- **Lizenz:** Repo GPL-2.0-or-later; per-file permissiv: Patches/Firmware-Selector/Bootmenü BSD-2-Patent, SoftwareAES/AppleKeyStoreState/NativeRamBlock/NativeUfs BSD-2-Patent, Adreno830 MIT, DroidVM-Komponenten GPL. Nur die expliziten permissiven Dateien wären direkt verwendbar; Architektur als Referenz.
- **Vergleich zu Malum Q8B:** zeigt, dass stock-nahes macOS unter Gunyah auf EL2 mit Stock-APFS und TrustCache laufen kann. Falls Malums EL2-Übernahme am Q8B wegen DSP/Fan/USB-C-Problemen teuer wird, ist „unter Gunyah bleiben“ eine ernst zu prüfende Alternative. Voraussetzungen (GICv3-Virtualisierung, SMMU, Bootfenster) sind projektspezifisch zu prüfen.

---

## 9. HakiOS — APFS-Implementierung und Negativbeispiele

- <https://github.com/oosexgang/hakios-xnu-kernel>
- Eigener statischer XNU-Build (`xnu-12377.121.6`, Darwin 26/27) auf Snapdragon 780G/POCO X5 Pro; `gpu=0` (Software-Rendering), QEMU- und Hosttests.
- **APFS:** vollständiger In-Kernel-Reader/-Writer (~20,9k Zeilen C in `fs/apfs/`). Schreibpfad jedoch nur **in-place, gleich lange reguläre Datei-Inhalte**; keine Growth/Holes/Clones/Compression/Sealed/Snapshots/Metadaten/Geräte-Writes (`apfs_write.c`); eigener Kommentar: kein Kernel-Aufrufer. `/private/var` ist RAM-only mit gepacktem Persistenz-Archiv.
- **Testmethodik stark:** APFS-Verifikation gegen unabhängige Oräkel (Python/C/7-Zip, `apfsck` aus GPL-`apfsprogs` nur zur Testzeit geklont), Block-Diff beweist nur benannte Dateiblöcke geändert; Hosttools unter `tools/apfs/`.
- Sicherheit bewusst nur Bring-up: `miniamfi.c` ohne TrustCaches/Signaturpolitik, Entitlement-XML ungeprüft; `MiniAppleKeyStore` reversibler Wrap; `MiniFairPlay` lehnt alles ab; kein AES-XTS/GCM/RSA. **Nicht als Vorbild für Malums AMFI-/Keystore-Pfad kopieren.**
- GPU `graphics/arcturus` MIT (A6xx/A7xx, Mesa ir3, Hostinterpreter/Registerchecks) — als Test-/Compilerreferenz, nicht als fertiger Desktop.
- **Lizenz:** Kernel-Overlay/Userland/`arch/arm64/boot/` APSL-2.0 (dateiweise; nicht GPL-kompatibel), `tools/`, `workbench/`, DTS, Docs und `graphics/arcturus` MIT; APFS-`libdeflate` MIT, `libzbitmap` GPL-2.0+ OR MIT (unter MIT genutzt). Kein Code ohne Dateiprüfung übernehmen.

---

## 10. Q8B-Hardware/Linux-Ökosystem — kritische Betriebsfakten

Quellen: `ctr54188/radxa-dragon-q8b-fixes`, `jason-huanghao/q8b-kuda`, `LyricMay/dragon-q8b-npu`, `radxa-pkg/radxa-firmware`, Mainline-Linux-SC8280XP, Radxa-Docs. Alle Linux-Sachen sind Referenz; Q8B ist kein Mainline-DT-Ziel (kein `sc8280xp-radxa-dragon-q8b.dts` im geprüften Mainline-Stand).

### 10.1 EL2 + DSP-Preload ist der zentrale Q8B-Konflikt

- Bei EL2 startet die Firmware ADSP/CDSP nicht von selbst; Linux-`qcom_q6v5_pas` läuft in Timeouts. Community-Workaround: UEFI-Driver zur `ExitBootServices`-Zeit (`qebspil`-Klasse) liest DTB, startet remoteproc-Knoten via Qualcomm-SCM-PAS und übergibt an `qcom_q6v5_pas`; Filter auf `qcom,sc8280xp-adsp-pas` und `qcom,sc8280xp-nsp0-pas`, `QEBSPIL_ALWAYS_START=1`, `use_tzmem` unter EL2.
- Voraussetzung für EL2-Modus: `/chosen/radxa,enable-kvm` als nicht-leere `<1>`-Property, BIOS `Hypervisor Override=Auto`.
- Ohne diesen Pfad fehlen ADSP/CDSP, Audio, GLINK und die Firmware-Lüfterkurve. Q8B-Fixes berichten unter EL2 funktionierende DSPs/Audio/Venus, aber **QSEECOM/QTEE, TPM, EFI-Variablen und Video-Decode werden andernorts als eingeschränkt/verweigert berichtet** (EL2-Wahl ist Sicherheits-/Feature-Tradeoff; nicht als „später nachrüstbar“ darstellen ohne Evidenz).

### 10.2 Fan/Thermal

- Lüfter wird von Radxa-Firmware auf dem ADSP über `radxa_svc_glink` gesteuert (hwmon `pwm1`, `pwm1_enable`: 0 full, 1 manual, 2 Firmware-Kurve).
- PWM-Pfad laut Community-Messung: PMIC PMC8280C **LPG-Kanal 3** @ 25 kHz, invertiert über MOSFET an PMIC GPIO8; R410 bestückt, R473 (SoC-GPIO119-Route) unbestückt. Linux-`leds-qcom-lpg`/`pwm-qcom-lpg` darf nicht binden, sonst Lüfter dauerhaft 100 %.
- Ohne ADSP-Service oder bei BIOS `Hypervisor Override=Enabled` läuft der Lüfter auf Vollgas. `pwm1=0` bei aktiver Firmware-Kurve und hohe GLINK-Raten sind bekannte Fehlerbilder. Sekundärhinweis auf GPIO159-Fan-Rail separat gegen Schaltplan prüfen.
- **Vor Q8B-Lasttests:** Lüfter-/Thermalschutz und Hardware-Shutdown auf physischem Board verifizieren; bei EL2-Entscheidung mitdenken.

### 10.3 USB-C und SMMU/PCIe

- Radxa-Initramfs-Hook lädt `qcom_q6v5_pas` vorab, weil ADSP-Start die USB-C-Ports resettet und Root-from-Type-C sonst brechen kann. Für Malums DWC3-Gadget/USB-C wichtig.
- Mainline `sc8280xp.dtsi` definiert SMMUv3 bei `0x14f80000` („Controlled by QHEE“ auf EL1). `sc8280xp-el2.dtso` aktiviert ihn auf EL2 mit StreamIDs: `pcie2a=0x20000`, `pcie2b=0x30000`, `pcie3a=0x40000`, `pcie3b=0x50000`, `pcie4=0x60000`.
- Malums globaler SMMUv3-Bypass ist Boot-Scaffolding; mittelfristig per-Controller-/Stream-Policy oder mindestens klare Trust-Assumption dokumentieren. Gates G9–G12 auf Hardware messen; keine Config-Reads an powered-off Funktionen.

### 10.4 Adreno 690

- Chip `0x06090000`, `a6xx_gen4`; Firmware `a660_sqe.fw`, `a660_gmu.bin`, `a690_zap.mdt`; 4 MiB GMEM. Unter EL2 deaktiviert `sc8280xp-el2.dtso` den `gpu_zap_shader`-Pfad (Linux zappt selbst; bei `-ENODEV` schreibt `a6xx_gpu.c` `RBBM_SECVID_TRUST_CNTL=0`).
- `q8b-kuda` belegt auf Vendor-Kernel funktionierendes Vulkan/Turnip („Adreno (TM) 690“, Vulkan 1.3.354, ~59,3 GB/s Read, ~1232 GFLOP/s fp32) — aber auch: `DeviceLost`/`hangcheck recover`, reproduzierbarer Hang bei isoliertem `CONV_2D`, GPU-Faults/Unevictable-Leaks bei ungültigen GEMV-Konfigurationen, Hangs bei Submissions >~0,3–0,5 s, GPU tot nach Hang, EDID-Fehler/Display-Freeze.
- **Anforderung:** Reset-/Hang-Detection-/Timeout-/Recovery- und Speicher-Reclaim-Design von Anfang an; Firmware extern und lizenzgeprüft. PureDarwin-A690-Code als konkrete Zweitquelle prüfen.

### 10.5 Video, NPU, Lizenzen

- Video: Vendor-Setup paart `qcom_iris` mit Gen2-`vpu20_p4_gen2_s6.mbn` (scheitert auf Q8B); `ctr54188` berichtet mit Gen1-`vpu20_p4.mbn` und HFI6 1080p60-HEVC/H.264 unter EL2. Andere Quelle berichtet Decode verweigert; Firmware-/Treiberpaar unklar → nicht als gesichert behandeln.
- NPU: Hexagon-v68-HTP über FastRPC/QNN; QNN erwartet `soc_id`-Fake (`460` statt `449`); keine stabile Mainline-ABI; Modell-/Runtime-Lizenzen separat. Für Malum kurzfristig nachrangig.
- **Firmware/Lizenzen:** `qebspil` GPL-2.0-only (enthält gnu-efi/EDK2/Qualcomm-/lk2nd-Anteile); Radxa-Firmware-Packaging GPL-3+, aber Qualcomm-Blobs haben eigene Rechte (keine automatische Redistributionsfreigabe); DT BSD-3-Clause; Linux-Treiber GPL-2.0-only; `q8b-kuda` Apache-2.0, Modelle separat; NPU-Skripte MIT, FastRPC-/Qwen-/Llama-Terms separat. Apple-/Qualcomm-Firmware niemals ins Repo.

---

## 11. Priorisierte Empfehlungen

### P0 — Q8B-Architektur, Root & Sicherheit

1. **EL2/Gunyah-Entscheidung neu bewerten:** Aufwand von EL2-Takeover (DSP-Preloader, Fan/ADSP, USB-C-Reset, Verlust QSEECOM/TPM/Secure Variables) gegen „unter Gunyah bleiben“ wie UniXNU-Piano abwägen. Ergebnis mit Hardware-Gate G1a dokumentieren.
2. **Q8B-Root-Handoff fertig definieren:** Pectins Sequenz als Vorlage; `/chosen/boot-uuid` = Volume-Group-UUID, dazu `apfs-preboot-uuid`, `root-snapshot-name`, Root-Hash; Root-Validierung und frühe Dienste (`nvstore::init`) einplanen. Rollen-Matching mit UUID-/PARTUUID-Validierung kombinieren.
3. **WIP verdrahten/härten:** `ROOT_MATCH_SYSTEM`, `root_matching` in `q8b_dt.build_dt()`, `root_dev`/`extra_args` in `make_bundle.make_bundle()` inkl. CLI; `trustcache.py` gegen Bounds-, Duplikat-, Fat-Header-/CodeDirectory-Prüfpunkte härten. TrustCache-Basis pinnen, Additionen begrenzen, 20-Byte-Prefix-Eindeutigkeit/Sortierung erzwingen; Constraint-Category-Löschung als Sicherheits-Tradeoff dokumentieren.
4. **A690-Quellen konsolidieren:** PureDarwin `PDDRMmsm`/`a690-sc8280xp-bringup.md` + Mainline/Mesa-a6xx als Primärquellen; UniXNU-AdrenoFirmware/AdrenoPM4 nur als Struktur-/Testmuster. Reset/Recovery/Timeout/Memory-Reclaim vor „erstem Frame“ einplanen.
5. **Timebase 19,2 vs. 24 MHz testen:** Q8B-`CNTFRQ`/DT-`timebase-frequency` gegen XNU-/Swift-/Concurrency-Verhalten prüfen; Snapintosh/UniXNU-Piano/Pectin-Indizien ernst nehmen.

### P1 — Persistenz, Board-Treiber & Validierung

6. **Persistenz/Krypto:** Pectins `nvstore_ean.cpp` + `aes_accel.cpp` als Blaupause für Q8B; SoftwareAES-KAT-/Selector-/Telemetrie-Modell in Malums `hw_crypt`-Pfad übernehmen; sicherstellen, dass AppleImage4 nicht auf `IOAESAccelerator` wartet; festen UID-Key / nicht-geheime Chip-ID nicht als Hardware-Sicherheit beschreiben.
7. **SMMU/PCIe-Gates G9–G12:** StreamIDs gegen `sc8280xp-el2.dtso` messen, Bypass verengen/dokumentieren, TC956x-/NVMe-/DWC3-Konfiguration nur bei sicher gepowerten Funktionen lesen.
8. **Fan/Thermal auf Hardware:** ADSP-`radxa_svc_glink`/LPG3-Verhalten verifizieren, kein LPG-Binding, Vollgas-Fallback und thermischen Shutdown belegen.
9. **Installer/Reproduzierbarkeit:** Pectins `tools/prepare/`-Ablauf (Verify, APFS-Rollen, Layout, Restore, Readback) auf Q8B-NVMe/ESP übertragen; keine Apple-/Qualcomm-Blobs einchecken.
10. **Externe Reviews gezielt:** PureDarwin-A690/DPU/SMMU-Dateien, Snapdragon-Hackintosh-XNU-Patch-/ADT-Struktur, DroidVM-Disk-/ABI-Tools auf übertragbare Teile prüfen (Lizenzen beachten).

### P2 — Pi 5 & allgemeine Qualität

11. **Pi-5-Timebase:** Rückkehr zu 24 MHz per gepatchtem TF-A-Armstub (aus gepinntem TF-A 2.16.0) prüfen; Swift-Concurrency-/Sleep-Test als Nachweis.
12. **Pi-5-Roadmap:** Cache-Coherency-Patch, NVMe-HMB/SMART, Test-Harness und ggf. Grafik-Referenzen nachziehen; Pi-5-Fixes aus `0x6e3078/ProjectMalum` als einzelne Hunks prüfen und upstream-tauglich rebasen.
13. **Testdisziplin:** DarwinBoot-/XnuPrelink-/SoftwareAES-Hosttests (inkl. ASan/UBSan-Muster), Atomarität, Digest-Pinning, Negativfälle; Q8B-Status strikt als QEMU/Host vs. physisches Board trennen.
14. **Snapintosh/q1n1-Debugmuster:** Guarded-MMIO/Exception-Marker, Proxy-Transport, Bootfenster-Iteration als optionale Debug-Hilfen evaluieren; A16-Hardwarecode fernhalten.

---

## 12. Lizenz-Schnellübersicht

| Projekt | Hauptlizenz | Achtung |
|---|---|---|
| Pectin | MIT | Pi-5-spezifische Hardwareteile; Third-Party-Notices (Mesa, LLVM, TF-A BSD-3, Zephyr Apache-2.0, WebKit) erhalten |
| PureDarwin | dateiweise MPL-2.0 OR BSD-2-Clause; Qcom/Adreno MIT | Apple-abgeleitet APSL-2.0; X13s-Evidenz, nicht Q8B |
| UniXNU Kern | überwiegend BSD-2-Clause-Patent; ArmSmmu4K MIT | QcomDwc3 enthält GPL-2.0-only Header, Root-LICENSE GPL; keine Q8B-Evidenz |
| UniXNU-Piano | GPL-2.0-or-later | per-file Ausnahmen (SoftwareAES/AppleKeyStoreState/NativeRamBlock/NativeUfs BSD-2-Patent, Adreno830 MIT) |
| Snapintosh | MIT + GPL-2.0-Anteile | Adreno-IB-Tabellen GPL; KDK-Header nicht verteilt |
| q1n1 | MIT | `tools/adreno_x2_protect.py` GPL-2.0-only |
| HakiOS | APSL-2.0 (Kernel/Userland) + MIT (Tools/Graphics) | Kein GPL-Mix; APFS-Schreibpfad begrenzt; Security-Stubs nicht übernehmen |
| sqlsec/Snapdragon-Hackintosh | eigener Code MIT, Third-Party gemischt | GPL-Ath12k separat; X1E/A7xx, Angaben unverifiziert |
| Q8B-Linux-Repos | GPL-2.0/3.0, Apache-2.0, DT BSD-3 | Firmware/Blobs eigene Rechte; `qebspil` GPL-2.0-only |
| Droid-VM/macOS-DroidVM | Tooling teils MIT | README teilweise veraltet, `REPO-LAYOUT.md` beachten |
| iDroid/MacOS-on-Raspberry-Pi | GPL-3.0-or-later | HLE, nicht Bare-Metal; nicht in MIT-Code |

---

## 13. Quellen

**Pectin / Pi 5**
- [Cosmo/pectin](https://github.com/Cosmo/pectin) · [`docs/status.md`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/docs/status.md) · [`docs/runtime.md`](https://github.com/Cosmo/pectin/blob/3c57ff219238cadf153f8fd35af6b37692048cc3/docs/runtime.md)

**Weitere Darwin-/XNU-Projekte**
- [PureDarwin/PureDarwin](https://github.com/PureDarwin/PureDarwin)
- [UniXNU/UniXNU](https://github.com/UniXNU/UniXNU) · [SoftwareAES](https://github.com/UniXNU/SoftwareAES) · [QcomDwc3](https://github.com/UniXNU/QcomDwc3) · [ArmCpu](https://github.com/UniXNU/ArmCpu) · [ArmDTPlatform](https://github.com/UniXNU/ArmDTPlatform) · [DarwinBoot](https://github.com/UniXNU/DarwinBoot) · [XnuPrelink](https://github.com/UniXNU/XnuPrelink) · [VerifiedRoot](https://github.com/UniXNU/VerifiedRoot) · [AppleKeyStoreState](https://github.com/UniXNU/AppleKeyStoreState) · [ArmSmmu4K](https://github.com/UniXNU/ArmSmmu4K) · [QcomGeniSpi](https://github.com/UniXNU/QcomGeniSpi)
- [UniXNU/Adreno740](https://github.com/UniXNU/Adreno740) · [NativeMetal](https://github.com/UniXNU/NativeMetal) · [AirNir](https://github.com/UniXNU/AirNir) · [AdrenoPM4](https://github.com/UniXNU/AdrenoPM4) · [AdrenoFirmware](https://github.com/UniXNU/AdrenoFirmware)
- [Snapintosh/Snapintosh](https://github.com/Snapintosh/Snapintosh) · [q1n1](https://github.com/Snapintosh/q1n1) · [SnapAdreno](https://github.com/Snapintosh/SnapAdreno) · [SnapMetal](https://github.com/Snapintosh/SnapMetal) · [air2ir3](https://github.com/Snapintosh/air2ir3) · [SnapI2CHID](https://github.com/Snapintosh/SnapI2CHID) · [SnapQCC2072](https://github.com/Snapintosh/SnapQCC2072)
- [lenzhang/UniXNU-xiaomipad8pro](https://github.com/lenzhang/UniXNU-xiaomipad8pro)
- [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel)
- [sqlsec/Snapdragon-Hackintosh](https://github.com/sqlsec/Snapdragon-Hackintosh)
- [0x6e3078/ProjectMalum](https://github.com/0x6e3078/ProjectMalum)
- [Droid-VM/macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM)
- [HackSucks/HackintARM](https://github.com/HackSucks/HackintARM)

**Q8B-Linux / Firmware / Hardware**
- [ctr54188/radxa-dragon-q8b-fixes](https://github.com/ctr54188/radxa-dragon-q8b-fixes) · [jason-huanghao/q8b-kuda](https://github.com/jason-huanghao/q8b-kuda) · [LyricMay/dragon-q8b-npu](https://github.com/LyricMay/dragon-q8b-npu) · [radxa-pkg/radxa-firmware](https://github.com/radxa-pkg/radxa-firmware) · [aarch64-laptops/build](https://github.com/aarch64-laptops/build) · [Linux SC8280XP DT](https://github.com/torvalds/linux/tree/master/arch/arm64/boot/dts/qcom)

**Malum-intern**
- [`AGENTS.md`](../../AGENTS.md)
- [`Q8B-Design`](../superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md)
- [`A690-Bring-up`](../superpowers/specs/2026-12-17-q8b-a690-bringup.md)
- [`A690-Recherche`](2026-12-16-q8b-adreno-research.md)
- Code: `malum-kext/malum_q8b_entry.cpp`, `malum-xlate/q8b/q8b_dt.py`, `malum-xlate/q8b/make_bundle.py`, `malum-xlate/malum_pack.py`, WIP `malum-xlate/trustcache.py`, `tests/test_q8b_userland.py`

---

## 14. Evidenz & tatsächlich ausgeführte Hosttests

**Ausgeführt (Host/Recherche, keine Hardware):**

- Pectin-Analyse: `python3 -m unittest tests.test_q8b_userland -v` → 5 OK, 2 Fehler (fehlende `root_dev`/`extra_args`/`root_matching`/`ROOT_MATCH_SYSTEM`).
- UniXNU/SoftwareAES: `PYTHONDONTWRITEBYTECODE=1 python3 test_software_aes.py` → 2 Tests OK.
- UniXNU/XnuPrelink: 7 `test_*.py` → 60 Tests OK.
- UniXNU/DarwinBoot: 6 `Test/test-*.py` → PASS.
- UniXNU/AppleKeyStoreState: `test_closed_boundary.py` → PASS.
- UniXNU/QcomDwc3: `tests/ucsi_host.cpp` mit `clang++ -std=c++17 -I..` kompiliert und ausgeführt → PASS.
- UniXNU/ArmCpu: `tests/armcpu_psci_idle_host.c` → 318 Checks PASS; `tests/armcpu_sleep_host.c` → 1053 Checks PASS.
- UniXNU/VerifiedRoot: `tests/check.py` nicht ausgeführt (benötigt `iphoneos`-SDK; `xcrun` meldete es fehlend).

**Nicht ausgeführt / offen:**

- Keine Q8B-Hardware, kein Q8B-Boot, keine GPU-/Display-/NVMe-/USB-Messung auf Q8B.
- Keine Nachprüfung der Hardwareangaben aus PureDarwin (X13s), Snapdragon-Hackintosh (X1E), Snapintosh (A16), UniXNU (`sheng`), HakiOS, q8b-kuda/Q8B-Fixes; diese sind Projektangaben bzw. Linux-Community-Berichte.
- Qt-/SDK-abhängige Tests, echte Firmware-/Blob-Prüfung und Lizenzprüfung für eine Veröffentlichung stehen aus.
