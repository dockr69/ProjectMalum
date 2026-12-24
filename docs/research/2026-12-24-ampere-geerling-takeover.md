# Jeff Geerlings Ampere-Port und neuer Upstream-Stand: was der Q8B übernehmen kann

Datum: 2026-12-24.
Frage: Was macht Jeff Geerling (`geerlingguy`) rund um Malum, und was davon nützt dem Q8B-Port?
Stand: unser `q8b-board` `f43b109f`, Upstream `Cam396/ProjectMalum` `main` `f216287e` (v0.3.2),
`geerlingguy/macos-on-ampere` `27f4976e`.
Methode: Code und Dokumente gelesen, `git cherry` und `git merge-tree`. **Nichts gebaut, nichts auf dem Board getestet.**
Messwerte und Erfolge aus fremden Repos sind deren Angaben.

## Was er gepostet hat

- Blog (2026-12-24): <https://www.jeffgeerling.com/blog/2026/thelio-astra-hackintosh-with-amd-gpu/>,
  Video: <https://www.youtube.com/watch?v=0pWoH1fNruA>
- Repo: <https://github.com/geerlingguy/macos-on-ampere>. macOS 27.2.1 nativ auf dem System76 Thelio Astra
  (Ampere Altra Max, 128 Kerne), gebaut auf Malum. Eigener UEFI-Loader, liest ACPI und prüft es gegen die
  Werte im Paket; XNU selbst bekommt ein Apple-DeviceTree, kein ACPI.
- GPU-Treiber für AMD-Karten: <https://github.com/geerlingguy/windfall>.
- Laut README: Desktop, NVMe, USB, Intel-I210-Ethernet, Rosetta, bis 126 Kerne, AMD-GPU mit Metal.
  Kein HDMI-Ton über die Karte (windfall#46, offen), kein WLAN-Treiber gefunden.
- Im Upstream-Repo: viele Pi-5-PRs (#4 bis #19, #23 bis #31), NVMe (#38), Emulationstests (#40), Add-on-Slot (#46),
  Display-Freigabe (#49), lskdd (#45). Zum Altra: #44 (Rosetta hängt), von Cam396 angelegt, dort noch offen,
  in `macos-on-ampere/docs/ROSETTA.md` als gelöst beschrieben.
- Die Altra-Unterstützung ist **nicht** im Upstream-`main`. Er will Cam396 erst fragen (`docs/UPSTREAM.md`).

## Kandidaten, nach Nutzen

### 1. NVMe: mehrere Kommandos gleichzeitig (größter Posten)

- Bei uns: `nvme_block.cpp:150` und `:222` halten `g_nvme->lock` bzw. `d.lock` um die Anfrage,
  `submit_io_cmd_locked` wartet darin synchron. Es läuft also ein Kommando gleichzeitig.
- Upstream: `nvme_io_slots.hpp` mit 63 Slots und `malum_nvme_pollers` (`648eb025`, `e3d80821`, `ed068ef8`,
  `812f9a82`), bei uns schon im Baum, aber nur von `nvme_bcm2712.cpp` benutzt.
- Seine Messung auf dem Altra (PCIe Gen3 x1, 4K zufällig lesen, 32 Threads): 8 300 auf 167 796 IOPS.
  Mit einem Thread bringt es wenig. Für den Q8B nicht gemessen.
- Zu tun: Slots in `nvme_core` einbauen, inklusive Reset- und Timeout-Weg. Berührt den Branch
  `q8b-nvme-timeout` (`aae9fd78`), vorher klären.
- Prüfen mit `bench/io/disk.c` aus seinem Repo (Modus `verify`, schreibt und liest zurück; **nur auf einer
  Wegwerf-Partition**). Die Datei ist GPL-3.0-or-later: benutzen, nicht in unseren Baum kopieren.
- `malum_nvme_pollers`: Standard 1 passt zu wenigen Kernen; auf dem Q8B (8 Kerne) messen.

### 2. Upstream-Commits (cherry-pick, nicht mergen)

| Commit | Was | Einschätzung |
|---|---|---|
| `97724211`, `f5f417bb` | mfcs: Barriere in Teil-Threadgruppen | prüfen, ob der Weg auf der A690 läuft; `mfcs` kollidiert |
| `a0f0b1cd` | Mesa: Clamp bei immer-NaN behalten | klein, prüfen |
| `bfb5183b` | air2nir: bool und 8-Bit an den Fragment-Shader | prüfen |
| `48d730cf`, `add1e853` | WindowServer: mehrere Farbziele, Y'CbCr-Ziele | prüfen |
| `d8267e90`, `c937243f`, `95266cec` | Rosetta: Genauigkeit und Tempo | erst sinnvoll, wenn Rosetta auf dem Q8B läuft |

Schon bei uns (patchgleich): `41ff4656` (EL1-Shim lässt Code von Fremd-Apps), `4fe6fe56` (nur Teile der Puffer
cleanen), `471a211f` (fairplayd aus), `df8423b9`, `7522d7be`, `1f9a41bf`, `96161b3c`, `b49a1953`.

Von 107 neuen Upstream-Commits fehlen uns laut `git cherry` 72, viele davon Installer und README.
Ein Merge hätte 24 Konfliktdateien, darunter `build_malum_kext.py`, `request_memory.hpp`, `malum_pack.py`,
`inject_el1_shim.py`, `build_nvme_image.py`, `mfcs.h`, `mfcs/render_jobs.inc`, `MalumV3DMetal.m` und mehrere
`plugin/*.inc`. Darum einzeln übernehmen.

### 3. Rosetta: Idee ja, Code nicht direkt

- Rosetta verlangt 24 MHz Zählertakt. Er patcht die Seiten im Speicher nach der Signaturprüfung
  (`malum/malum-xlate/rosetta_timebase.h`, MIT).
- Der Q8B hat laut Spec 19,2 MHz. `rosetta_timebase_fix()` nimmt nur Takte mit ganzzahligem 3e9/hz;
  3e9/19,2e6 = 156,25. **Unverändert tut die Funktion beim Q8B nichts.** Nötig wäre eine andere
  Umrechnung (625/12 ns je Tick), also auch die Divisionsfolge patchen.
- Die Datei-Offsets gelten nur für Build 26B131.
- Sein zweiter Fehler (40-Bit-Adressgrenze für 4-KB-Seiten) betrifft uns nur, falls wir die Grenze anheben.

### 4. Zum Nachschlagen

- XNU mappt den Framebuffer write-combining; auf dem Altra gab das falsche Pixel, er erzwingt Device-Mapping
  (`SCREEN_PATCHES`). Merken, falls bei uns Pixelfehler im Textmodus auftauchen.
- PCIe-Interrupts kommen bei ihm nicht bei XNU an; er setzt sie von Hand (`docs/HARDWARE.md`, Frage 8,
  `docs/I210.md`). Vergleichsfall für unser Polling.
- Apples DriverKit-Ethernet brauchte `skmem_drv_buf_seg_size=16384`, weil die Puffer physisch nicht
  zusammenhängen (`docs/I210.md`). Nur relevant, falls wir einen Apple-Netztreiber nutzen.

## Nicht übernehmen

- UEFI-Loader: unserer prüft schon die Firmware-Angaben, wiederholt `ExitBootServices` und cleant den ganzen
  verwalteten Bereich. Seiner steht unter GPL-3.0-or-later.
- `VTTBR_EL2` auf 0: haben wir schon (`malum_el2.c:669`).
- CPU-Patches über 32 Kerne, AMD-GPU (Windfall), I210-Treiber: andere Hardware.
- GPU, WLAN, TC956x-Ethernet, HDMI-Ton der A690: bei ihm nichts Passendes gefunden.

## Lizenz

`macos-on-ampere` ist GPL-3.0-or-later; Code, der in Kernel oder Apple-Prozesse gelinkt wird, ist MIT
(`LICENSING.md`). Vor jeder Übernahme die SPDX-Zeile der Datei prüfen und die Herkunft nennen.

## Vorschlag zur Reihenfolge

1. NVMe-Slots.
2. Die kleinen Metal-, mfcs- und Mesa-Commits einzeln prüfen.
3. Rosetta erst, wenn es auf der Wunschliste steht.
