# Asahi Linux als Referenz für Project Malum — was übertragbar ist, was nicht

**Stand:** 2026-12-19
**Ziel:** Beantworten, ob und wo Asahi Linux (m1n1, `AsahiLinux/linux`, `AsahiLinux/docs`, `AsahiLinux/adt`) für Malum nutzbar ist, obwohl es die *Spiegelrichtung* des Projekts fährt (Linux auf Apple-Hardware statt macOS auf Nicht-Apple-Hardware).
**Methode:** Read-only. Alle unten verlinkten Pfade/Dateien und Lizenzen wurden gegen die GitHub-API geprüft (Stand 2026-12-19). **Keine** Hardware-Verifikation, kein Q8B-/Pi-5-Test, keine Codeübernahme.

> **Hinweis für Folge-Sessions:** Diese Datei ist eine Momentaufnahme. Vor Änderungen [`AGENTS.md`](../../AGENTS.md) und den aktuellen Branch-Stand prüfen. Asahi-Code ist mehrheitlich **GPL-2.0** (siehe §8) — Referenz/Wissen ja, Codeübernahme nur mit Lizenzprüfung und Provenienz-Eintrag in [`THIRD_PARTY_NOTICES.md`](../../THIRD_PARTY_NOTICES.md).

---

## 1. Kurzfazit

Asahi ist für Malum **keine Treiberquelle**, sondern drei Dinge:

1. **Die beste öffentliche Spezifikation der Apple-seitigen Geräte-Verträge** — also genau der Oberfläche, die Malums Kexts auf Nicht-Apple-Hardware emulieren oder wegpatchen müssen (ADT, IOMFB, DART, SMC/ASC, PCIe, USB).
2. **Ein Messwerkzeug für „was fasst ein Apple-Kext wirklich an“** — m1n1s EL2-Proxy-Hypervisor mit MMIO-Trapping und fertigen Peripherie-Trace-Skripten. Das ist die Antwort auf die Frage, die Malum aktuell per Raten beantwortet.
3. **Eine Risikolandkarte** — Asahis Zeitfresser (Display/DCP, USB-C, Audio, GPU) decken sich fast deckungsgleich mit Malums offenen Roadmap-Punkten.

**Kein** Beitrag von Asahi: CPU/ISA-Übersetzung (`malum-xlate`), Boot-Kette, GPU-Backend (AGX ≠ V3D), Linux-Treibercode (GPL + Kernel-API ≠ XNU/IOKit).

---

## 2. Zuordnungstabelle

| Malum-Baustein | Asahi-Referenz (verifiziert) | Konkrete offene Frage |
|---|---|---|
| [`malum-xlate/appledt.py`](../../malum-xlate/appledt.py), [`malum-kext/apple_usb_dt.py`](../../malum-kext/apple_usb_dt.py), `malum-xlate/q8b/q8b_dt.py`, [`malum-xlate/boot_vma2_pcie.py`](../../malum-xlate/boot_vma2_pcie.py) | [`AsahiLinux/adt`](https://github.com/AsahiLinux/adt) (Rust, GPL-2.0, aus m1n1 `rust/src/adt.rs` abgeleitet); [`docs/fw/adt.md`](https://github.com/AsahiLinux/docs/blob/main/docs/fw/adt.md); m1n1 `src/adt.c` | Welche ADT-Knoten/Properties liest Apple XNU wirklich, und fehlen bei uns Knoten, die nur zufällig nicht gebraucht werden? |
| [`malum-kext/iomfb_pi5.cpp`](../../malum-kext/iomfb_pi5.cpp), `display_bcm2712.cpp`, `display_q8b.cpp` | [`drivers/gpu/drm/apple/`](https://github.com/AsahiLinux/linux/tree/main/drivers/gpu/drm/apple): `iomfb.c`, `iomfb_v12_3.c`, `iomfb_v13_3.c`, `iomfb_v14_7.c`, `plane.c`, `connector.c`, `dcp.c`, `dcp_trace.c`; m1n1 `src/dcp/`; [`docs/hw/soc/display-controllers.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/display-controllers.md) | Welche IOMFB-Versionssemantik (v12_3 / v13_3 / v14_7) erwartet `WindowServer` bzw. `IOMobileFramebufferUserClient`, und welche Swap-/Commit-Semantik ist Apple-spezifisch vs. generisch? |
| [`malum-kext/nvme_bcm2712.cpp`](../../malum-kext/nvme_bcm2712.cpp), `nvme_core.cpp`, `nvme_q8b.cpp` | **Schwacher Punkt.** Kein eigenes ANS-Doku-Blatt unter `docs/hw/soc/`; ANS-NVMe läuft in Linux über den regulären PCI-NVMe-Pfad. Relevant nur als „was erwartet `IONVMeFamily`/`AppleANS3NVMeController`“ aus [`2026-12-19-q8b-stock-macos-driver-contracts.md`](2026-12-19-q8b-stock-macos-driver-contracts.md) | virtuelles ANS2-Verhalten (Window-Prüfung, Admin-Allowlist) bleibt Malum-eigene Arbeit |
| [`malum-kext/pcie_bcm2712.cpp`](../../malum-kext/pcie_bcm2712.cpp), `nvme_bcm2712.cpp` (DMA-Cache-Maintenance) | [`drivers/iommu/apple-dart.c`](https://github.com/AsahiLinux/linux/blob/main/drivers/iommu/apple-dart.c), `io-pgtable-dart.c`; m1n1 `src/dart.c`, `src/sart.c`; [`docs/hw/soc/apcie.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/apcie.md) | Welche macOS-Kexte treffen Coherency-/Barrier-Annahmen, die auf Apple-Silicon (DMA koherent) gelten und auf BCM2712-PCIe (nicht koherent) falsch sind? |
| [`malum-kext/apple_usb.cpp`](../../malum-kext/apple_usb.cpp), `dwc3_dev.cpp`, `dwc3_proto.cpp`, `xhci_rp1.cpp`, `usb_q8b.cpp` | m1n1 `src/usb_dwc3.c`, `src/usb_dwc3_regs.h`, `src/tps6598x.c`; [`docs/hw/soc/usb-pd.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/usb-pd.md), [`usb-debug.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/usb-debug.md) | Welche ADT-Properties (Phy-Referenzen, Port-Numbering, `connector-type`) setzen `IOUSBHostFamily`/`AppleUSBHostController` voraus? |
| [`malum-kext/rtc_bcm2712.cpp`](../../malum-kext/rtc_bcm2712.cpp), `fan_control.hpp`, `pwrbtn_bcm2712.cpp`, `status_bcm2712.cpp` | Linux [`drivers/rtc/rtc-macsmc.c`](https://github.com/torvalds/linux/blob/main/drivers/rtc/rtc-macsmc.c) (`macsmc_hwmon` analog); m1n1 `src/asc.c`, `src/smc.c`, `src/pmgr.c`, `src/wdt.c`; [`docs/hw/soc/asc.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/asc.md), [`smc.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/smc.md), [`wdt.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/wdt.md) | Reicht `IORTC` über den DA9091, oder erwartet macOS-Userland/Thermal-Monitoring zusätzlich eine `AppleSMC`-artige Oberfläche (Key-Protokoll, Sensoren, Power-Off-Pfad)? |
| `malum-air2v3d/`, [`malum-kext/v3d71_hw.cpp`](../../malum-kext/v3d71_hw.cpp) | [`docs/hw/soc/agx.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/soc/agx.md), [`docs/sw/agx-driver-notes.md`](https://github.com/AsahiLinux/docs/blob/main/docs/sw/agx-driver-notes.md); `AsahiLinux/gpu` (Mesa-Fork) | Nur Architektur-Referenz: wie ein NIR-Backend eine mobile TBDR-GPU, welche NIR-Features werden erwartet (Subgroups, Tessellation, Tile-Buffer, UBO-Push)? **Kein Code-Reuse** — V3D-Backend kommt aus Upstream-Mesa. |
| `malum-xlate/` (arm64e → ARMv8.2-A) | [`docs/hw/cpu/apple-instructions.md`](https://github.com/AsahiLinux/docs/blob/main/docs/hw/cpu/apple-instructions.md), `debug-registers.md`, `system-registers.md` | Einziger CPU-seitiger Anknüpfungspunkt, aber schwach: beschreibt Apple-Kerne, nicht die Übersetzung *weg* davon. Für Malum primär irrelevant (§7). |
| Kernelcache-/TrustCache-Patching (`malum-xlate/trustcache.py`, `patch_boot26_full.py`) | [`docs/sw/macos-kernelcache.md`](https://github.com/AsahiLinux/docs/blob/main/docs/sw/macos-kernelcache.md) | Referenz für KC-Aufbau/Signatur-Verständnis. **Achtung:** andere Rechtslage als Asahis Clean-Room-Framing (§8). |

---

## 3. Höchster Hebel: ADT und synthetische Geräte-Knoten

Malum synthetisiert Apples Device-Tree-Format, weil XNU auf Nicht-Apple-Hardware keine iBoot-Übergabe bekommt:

- [`malum-xlate/appledt.py`](../../malum-xlate/appledt.py) liest/schreibt das flattened DeviceTree (Knoten `u32 nProperties, u32 nChildren, …`, Property-Name 32 Byte, Bit 31 = iBoot-Platzhalter).
- `apple_usb_dt.py` und `q8b_dt.py` erzeugen board-spezifische Knoten.

Asahi hat dasselbe Format von der anderen Seite her dokumentiert und als eigenständiges Rust-Package ausgegliedert:

- [`AsahiLinux/adt`](https://github.com/AsahiLinux/adt) — „Derived and refactored from the m1n1 adt parser Rust code“ (`m1n1/rust/src/adt.rs`), **GPL-2.0**.
- [`docs/fw/adt.md`](https://github.com/AsahiLinux/docs/blob/main/docs/fw/adt.md) — ADT-Aufbau, Relationship z. B. zu iBoot/SEP.
- [`docs/sw/devicetree-bindings.md`](https://github.com/AsahiLinux/docs/blob/main/docs/sw/devicetree-bindings.md) — die Bindings, die Apple-Kernel-Treiber an den Knoten erwarten.

**Konkrete Aufgabe (host-only, keine Hardware):** `appledt.py`-Ausgabe eines bestehenden Malum-Bundles gegen `AsahiLinux/adt` parsen und die Knoten/Properties diffen. Jede Differenz ist entweder ein Malum-Bug oder eine dokumentierte Annahme, die bisher nirgends steht. Das ist der günstigste Fundstellen-Jagd-Schritt in dieser Datei.

---

## 4. Display: IOMFB ist der direkteste Treffer

[`malum-kext/iomfb_pi5.cpp`](../../malum-kext/iomfb_pi5.cpp) implementiert bereits einen `IOMobileFramebufferLegacy`-Subclass mit dem expliziten Ziel, Apples `AppleParavirtDisplay`-Rolle nachzubauen (Attribute publizieren, Queued Swaps entgegennehmen, Surfaces auf Screen, Completion melden).

Asahi hat denselben Interface-Schnitt im Linux-Kernel: `drivers/gpu/drm/apple/iomfb.c` plus **drei Versionsschienen** (`iomfb_v12_3.c`, `iomfb_v13_3.c`, `iomfb_v14_7.c`) — das ist die öffentliche Antwort auf die Frage, welche Teile des Framebuffer-Vertrags versionsabhängig sind. Ergänzend `plane.c`/`connector.c` (Topologie), `dcp_trace.c`/`trace.c` (Beobachtungspunkte) und m1n1 `src/dcp/` (Endpoint-Protokoll: `system_ep.c`, `dptx_port_ep.c`, `parser.c`).

**Frage, die Asahi beantwortbar macht:** Welche Semantik von `IOMobileFramebufferUserClient` (Swap-Queueing, Commit/Complete-Ordering, Power-Notifications) ist Apple-spezifisch und welche können wir auf einem VideoCore-Scanout-Puffer ehrlich erfüllen — und wo müssen wir `kIOReturnUnsupported` melden statt zu simulieren (AGENTS.md §3/§4, `malum-metal`).

---

## 5. Coherency: der unterschätzte Transfer

Malums [`README.md`](../../README.md) stellt die Asymmetrie bereits richtig fest: Apple-Silicon-DMA ist koherent (daher sind die Cache-Maintenance-Routinen No-Ops), BCM2712-PCIe ist es **nicht** — jeder PCIe-Treiber muss selbst clean/invalidate.

Asahi ist die Referenz dafür, *welche* Subsysteme welche Annahme treffen und wo Linux explizit `dma-noncoherent`-Behandlung braucht (`apple-dart.c`, `drivers/gpu/drm/apple/`, USB/PCIe-Pfade). Das ist eine fertige Checkliste für `malum-kext`: NVMe-DMA-Windows, xHCI-Ringpuffer, Scanout-Buffer und Mailbox-Transfers sind die vier Stellen, an denen eine fehlende Barriere erst als Graphik-Artefakt oder Datenkorruption auffällt.

---

## 6. Tooling: m1n1s Proxy-Hypervisor als Messinstrument

Der wertvollste Transfer ist methodisch. m1n1 betreibt einen EL2-Proxy mit MMIO-Trapping und hat dafür **fertige Peripherie-Trace-Skripte** in [`proxyclient/hv/`](https://github.com/AsahiLinux/m1n1/tree/main/proxyclient/hv):

`trace_agx.py`, `trace_dart.py`, `trace_smc.py`, `trace_nvme.py`, `trace_dcp.py`, `trace_pmgr.py`, `trace_aop.py`, `trace_atc.py`, `trace_gpio.py`, `trace_i2c.py`, `trace_mesa.py`, `trace_wlan.py`, `trace_z2.py`, `trace_all.py` …

Dazu [`docs/sw/m1n1-hypervisor.md`](https://github.com/AsahiLinux/docs/blob/main/docs/sw/m1n1-hypervisor.md) und [`m1n1-dev-guide.md`](https://github.com/AsahiLinux/docs/blob/main/docs/sw/m1n1-dev-guide.md).

**Warum das für Malum zählt:** Die Frage „welches Register fasst `IONVMeFamily` / `AppleUSBHostController` / `IOMobileFramebuffer` eigentlich an, und in welcher Reihenfolge?“ wird bei Malum aktuell durch Raten und Panic-Logik beantwortet. Ein Guarded-MMIO-Ansatz (Zugriff auf unerwartete Adresse → protokollieren + kontrolliert abbrechen, statt zu hängen) liefert daraus eine Spezifikation statt einer Vermutung.

**Wichtige Grenze:** Malums Produktionsziel ist `HCR_EL2.VM = 0` (reines EL1, kein Stage-2). Ein Proxy-Hypervisor ist bei Malum **ausschließlich Forschungsinstrument**, nie Auslieferungspfad. Die Arbeitsteilung, die Asahi vorlebt, ist: erst mit Tracing messen, dann nativ nachbauen, Shim wieder entfernen.

**Günstigster Einstieg ohne Hardware:** [`arm64/README.md`](../../arm64/README.md) beschreibt ein eigenes QEMU-Modell (Cortex-A76/GICv2/PL011), das den echten Kernel mit 8 GiB und 16-KiB-Seiten bootet. Genau dort lässt sich MMIO-Trapping prototypen, bevor es auf den Pi 5 geht.

---

## 7. Was Asahi *nicht* liefert (und wo eine Falle wäre)

- **ISA/CPU:** Asahi läuft *auf* Apple-Kernen; Malum übersetzt *weg* davon (arm64e → ARMv8.2-A auf Cortex-A76, 64-Byte-Cachelines statt 128). `malum-xlate` hat null Überlappung mit Asahis Arbeit. Einzige Ausnahme: `docs/hw/cpu/apple-instructions.md` als Nachschlagewerk für Apple-spezifische Encodings — schwach, aber existierend.
- **Boot-Kette:** iBoot/m1n1 vs. Pi-Firmware/`tryboot` + TrustCache. Nichts gemeinsam.
- **Linux-Treibercode:** GPL-2.0, Linux-Kernel-API, und die Geräte sind auf dem Pi Broadcom/RP1, nicht Apple-SoCs. Übertragbar ist **Register-/Protokollwissen**, nicht Code.
- **GPU:** AGX ≠ V3D. Verschiedene Mikroarchitekturen, verschiedene Packet-Formate.
- **16-KiB-Seiten:** Haben beide, aber das ist ein Zufall beider Plattformen, kein Asahi-Beitrag.

---

## 8. Lizenz- und Rechtslage (vor jeder Codeübernahme prüfen)

Verifiziert per GitHub-API, Stand 2026-12-19:

| Repo | Lizenz |
|---|---|
| `AsahiLinux/m1n1` | **GPL-2.0** (nicht MIT — häufig falsch angenommen) |
| `AsahiLinux/adt` | **GPL-2.0** |
| `AsahiLinux/linux` | NOASSERTION (GPL-2.0-Baum) |
| `AsahiLinux/docs` | **CC-BY 3.0 Unported** (laut `LICENSE`) |
| `AsahiLinux/asahi-scripts`, `asahi-installer`, `asahi-nvram` | MIT |
| `AsahiLinux/devicetrees` | NOASSERTION |

Konsequenzen für Malum:

1. **Wissen/Protokoll** aus Doku und Quellcode lesen ist unproblematisch; **Code** aus GPL-2.0-Teilen nur mit bewusster Lizenzentscheidung und Provenienz-Eintrag ([`THIRD_PARTY_NOTICES.md`](../../THIRD_PARTY_NOTICES.md)).
2. **Doku-Text** ist CC-BY — Zitieren mit Attribution, nicht 1:1 kopieren.
3. **Rechtslage ist nicht die von Asahi.** Asahi verteilt keine Apple-Binaries und patcht Apples Software nicht; Malum patcht TrustCache/Kernelcache und umgeht Sicherheitsmechanismen. Asahis Clean-Room-Argumentation darf **nicht** als Deckmantel für Malums Boot-Änderungen verwendet werden (AGENTS.md §4 `malum-xlate`, §7).

---

## 9. Risikolandkarte

Asahis dokumentierte Zeitfresser mappt sich fast 1:1 auf Malums offene Punkte:

| Asahi-Erfahrung | Malum-Pendant (offen) |
|---|---|
| Display/DCP war der härteste Teil | HDMI-Audio, Display-Fehlerbehandlung, `malum-air2v3d`-Runtime-Kompilierung |
| USB-C/UCSI/Phy = Sumpf | RP1-USB-Bring-Up, Q8B-USB |
| Audio (MCA/Speaker-DSP) brutal | `IOAudioEngine` über BCM2712-HDMI-Audio ([`ROADMAP.md`](../../ROADMAP.md)) |
| GPU-Jahre, nicht Wochen | V3D-7.1.7-Laufzeitpfad, fremde `.metallib` |
| Firmware-Blobs nicht redistributierbar | Apple-Firmware/Cryptex/TrustCache — nie in den Repo-Stand bringen |

Kalibrierung: „Gegengerichtung“ heißt nicht leichter, nur andere Probleme. Asahi hat dafür Jahre gebraucht.

---

## 10. Konkrete nächste Schritte (reihenfolge nach Aufwand/Nutzen)

1. **ADT-Diff (host-only, ~1 Tag):** `appledt.py`-Ausgabe eines Malum-Bundles gegen `AsahiLinux/adt` parsen; Differenzen dokumentieren. → §3
2. **IOMFB-Semantik-Vergleich (host-only):** `iomfb_pi5.cpp` gegen `drivers/gpu/drm/apple/iomfb_v1*_*.c` und `plane.c`/`connector.c`; Liste der Stellen, wo Malum `kIOReturnUnsupported` melden müsste statt zu simulieren. → §4
3. **Coherency-Checkliste (host-only):** die vier DMA-Stellen aus §5 gegen `apple-dart.c`/Asahi-USB-Pfade abgleichen; Lücken als Issues.
4. **Guarded-MMIO-Prototyp (QEMU, keine Hardware):** im bestehenden Cortex-A76-Modell aus [`arm64/README.md`](../../arm64/README.md) MMIO-Trapping + kontrollierten Abbruch nachbauen; Ziel: erste „was fasst Apple X an“-Spezifikation. → §6
5. **Lizenzprüfung** vor jedem Schritt, der Codenearness nahekommt. → §8

---

## 11. Verifikationsstand

**Geprüft (2026-12-19, read-only):** Verzeichnisstrukturen und Dateinamen von `AsahiLinux/m1n1` (`src/`, `proxyclient/hv/`, `proxyclient/tools/`, `src/dcp/`), `AsahiLinux/linux` (`drivers/gpu/drm/apple/`, `drivers/iommu/`), `torvalds/linux` (`drivers/rtc/rtc-macsmc.c`), `AsahiLinux/docs` (`docs/hw/soc/`, `docs/hw/cpu/`, `docs/sw/`, `docs/fw/`), `AsahiLinux/adt`; Lizenzen via GitHub-API und `LICENSE`-Dateien.

**Nicht geprüft / nicht behauptet:** Inhaltliche Richtigkeit der Asahi-Protokollbeschreibungen, Verhalten von `IONVMeFamily`/`AppleUSBHostController` auf fremder Hardware, jegliche Pi-5- oder Q8B-Hardwareaussage, Lauffähigkeit von `AsahiLinux/adt` auf Malums ADT-Bundles. Die Zuordnungstabelle in §2 ist eine **Arbeitsliste**, keine Befundliste.
