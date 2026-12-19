# Recherche: Open-Source-NIR→Adreno-A6xx-Compiler als wiederverwendbare Backends für Malum

Herkunft: Multiagent-Recherche-Lauf 2026-12-19 (read-only Agent); Bericht inhaltlich übernommen.
**Stand:** 2026-12-19 · **Malum-Branch:** `q8b-port` @ `2877567` · **Mesa-Referenz:**
`gitlab.freedesktop.org/mesa/mesa` HEAD `8deb2050a62` (2026-12-19, „meson: enable gallium driver and
wayland platform on MacOS", MR 47053), `VERSION` = 27.0.0-devel.
**Methode:** Read-only. Mesa als Partial-Clone (blob:none, volle Commit-Historie bis 2013-12-20) nach
`…/opencode/mesa-src` geklont und direkt inspiziert; Malum-Code/-Docs gelesen; Web-Recherche. Keine
Repo-Änderung, keine Hardware-Tests.
**Evidenz-Tags:** `[oss]` Open-Source-Code/Doku · `[host]` Live-Inspektion auf diesem Host ·
`[forum]` Forum/Blog/Log · `[open]` offen.

---

## 1. Kurzfazit

1. **Es gibt genau einen ernsten Kandidaten: Mesas `ir3`-Compiler** (`src/freedreno/ir3/`). Er ist der
   *aktuelle* (nicht „ältere") NIR→Adreno-Compiler in Mesa und wird von **Turnip** (Vulkan) und dem
   **Gallium-freedreno**-Treiber gemeinsam genutzt. A690-Support ist vorhanden und produktiv (FD690-Eintrag,
   `a6xx_gen4`). Lizenz: MIT.
2. **`nak` ist kein Kandidat — Korrektur der Aufgabenstellung:** Ein Adreno-nak (`src/freedreno/nak/`)
   existierte **nie in Mesa-Mainline**. Verifiziert über die komplette Git-Historie des Clones (bis 2013):
   `git log -- src/freedreno/nak` ist leer. Das aktive „nak" in Mesa ist der **Nouveau/NVK-Rust-Compiler**
   (`src/nouveau/compiler/nak/`, NVIDIA SM50–SM120, gemerged in Mesa 24.0) — thematisch fremd. Ein
   gepflegter Adreno-nak-Fork war nicht auffindbar. `[oss]` `[open]`
3. **Extrahierbarkeit ist gut belegt:** `libfreedreno_ir3` hängt nur an NIR + `libmesa_util` + zwei kleinen
   freigegebenen Libraries (`libfreedreno_common`, `libir3encode`/`libir3decode`); das `fd_device` im
   Compiler wird nur gespeichert, nie benutzt. **Kein Gallium, kein Vulkan, kein LLVM im Backend-Pfad.**
   Malum hat dieses Muster schon zweimal bewiesen: `malum-air2v3d` linkt V3D-Compiler-Libs gegen einen
   vorgebauten Mesa-Baum, `malum-metal/drm-xnu` cross-buildt Mesa 27.0-devel für `arm64-apple-macos`.
   `[host]` `[oss]`
4. **Empfehlung:** Mesa-`ir3` auf einen gepinnten Commit bauen (gleiches Tree wie das AIR-Frontend), via
   `ir3_nir_lower_io` → `ir3_finalize_nir` → `ir3_shader_from_nir` → `ir3_shader_variant` andocken,
   minimale PM4-Emission nach `tu_cs`-Vorbild portieren, Submit über den geplanten P3-Kernel-Service.
   **Userspace-Daemon ist der realistische Pfad**; Kernel-Kext aussortiert; Offline-Compiler als erster
   Meilenstein sinnvoll.

---

## 2. Kandidaten × Bewertung

| | **Mesa Turnip + ir3** | **nak (Adreno)** | **freedreno/ir3 (Gallium-Treiber)** |
|---|---|---|---|
| **A690-Support** | Ja: `GPUId(690)`/`FD690`, `a6xx_gen4`, 4 MiB GMEM, 8 CCU (`freedreno_devices.py:665-695`); Turnip auf A6xx offiziell Vulkan-1.3-konform; Q8B-Linux mit Turnip verifiziert `[oss]` `[forum]` | **Nein — existiert nicht in Mesa.** Nie gemerged (Volle-Historie-Check). Nouveau-nak ist etwas anderes `[oss]` | Ja: gleicher ir3-Compiler wie Turnip; Gallium-Treiber hat FD690-DB-Eintrag `[oss]` |
| **Reife** | Produktionsreif: Turnip ist Default-aarch64-Treiber seit Mesa 25.1; a6xx-gen4-Support seit Mesa 21.2 (2021); aktive Commits (HEAD 2026-12-19) `[oss]` `[forum]` | Entfällt. Kein public Fork gefunden; Iago Toral arbeitet inzwischen am Raspberry-Pi-Stack `[open]` | Produktionsreif, identisch mit Turnip-ir3; Gallium-Treiber existiert weiter (211 Dateien) `[oss]` |
| **Mesa-Kopplung** | `libfreedreno_ir3`: NIR + `libmesa_util` + `libfreedreno_common` + `libir3encode/decode`; `fd_device` unbenutzt → gut extrahierbar `[oss]` | — | Wie links, zusätzlich Gallium-GLue (`ir3_descriptor.c`, `ir3_gallium.c`) — nur Referenz `[oss]` |
| **Lizenz** | MIT (`licenses/MIT`, SPDX-Headers in allen `src/freedreno`-Dateien) `[oss]` | — | MIT `[oss]` |
| **Integrationspfad** | Userspace-Compiler-Lib + portierte PM4-Emission; Turnip-Vulkan-Treiber selbst **nicht** nötig `[oss]` | — | Nur als Referenz für Nicht-Vulkan-IO-Lowering `[oss]` |

---

## 3. Detailbefunde

### 3.1 Q1 — A690-Support

- **Mesa-Gerätedatenbank:** `src/freedreno/common/freedreno_devices.py:665-695` definiert `GPUId(690)`
  plus No-Speedbin-Fallback `GPUId(chip_id=0xffff06090000, name="FD690")` als
  `A6xxGPUInfo(CHIP.A6XX, [a6xx_base, a6xx_gen4, GPUProps(broken_ds_ubwc_quirk=True)])` mit
  `gmem_size=4 MiB`, `num_ccu=8`, `tile_align 64×32`, `cs_shared_mem_size=32 KiB` und A690-spezifischen
  `raw_magic_regs`. `GPUId(690)` ergibt Chip-ID `0x060900ff` (unteres Byte `0xff` = Wildcard,
  `freedreno_dev_info.py:86-108`); die Hardware meldet `0x06090000`. `[oss]`
- **Historie:** Erste a6xx-gen4-Unterstützung („a660, a635") in **Mesa 21.2** (2021-08-04, Release Notes).
  `[oss]`
- **Konformität/Ökosystem:** Turnip auf A6xx offiziell **Vulkan-1.3-konform** (Khronos; Collabora-Blog,
  bereits in `docs/research/2026-12-16-q8b-adreno-research.md` zitiert); Turnip ist Default-aarch64-Mesa-
  Treiber seit **25.1** (Phoronix, ebenda). `[oss]` `[forum]`
- **Q8B-Realbetrieb:** srx-nixos-hardware hat GPU (Vulkan/OpenGL via Turnip) auf dem Q8B verifiziert
  (Kernel 7.3.4); offenes Problem: GPU-Recovery nach Hang. `[forum]` (via Repo-Research-Doc)
- **Kernel/Firmware** (`a660_sqe.fw`, `a660_gmu.bin`, `a690_zap.mdt`, Chip-ID aus DT) sind **nicht** Teil
  des Compiler-Backends — der NIR→A6xx-Pfad ist firmware-unabhängig. A690-Kernel-Support seit Linux 6.5.
  `[oss]`
- **nak:** `git log -- src/freedreno/nak` über die **gesamte** Mainline-Historie (ältester Commit im Clone
  `568a27588d1`, 2013-12-20) → leer. Der Pfad existierte nie. Alle heutigen „nak:"-Commits betreffen
  `src/nouveau/compiler/nak/` (Rust, NVIDIA; z. B. `86fff9f54` 2026-12-18, MR 47578); auch die
  Turnip-Build-Historie von Banners-Turnip listet ausschließlich Nouveau-nak-Commits (sm90+, f16x2 —
  NVIDIA-Termini). `[oss]` `[forum]`
- **Gallium-freedreno:** weiter vorhanden und gebaut (`with_gallium_freedreno`, `meson.options:88`); der
  „alte" Pre-IR3-Compiler wurde bereits ~Mesa 10.6 (2015) entfernt; `ir2` existiert nur noch für
  a2xx/a3xx. `[oss]`

### 3.2 Q2 — Extrahierbarkeit

Belegt am aktuellen Tree: `[oss]`

- **Compiler-Lib:** `libfreedreno_ir3` (`src/freedreno/ir3/meson.build:135-152`):
  `link_with: [libir3encode, libfreedreno_common]`,
  `dependencies: [idep_libir3decode, idep_nir_headers, dep_dl, idep_mesautil]`. **Kein Gallium, kein
  Vulkan, kein LLVM.**
- **`fd_device` ist faktisch nutzlos:** `ir3_compiler_create(struct fd_device *dev, ...)`
  (`ir3_compiler.h:268-271`) speichert `dev` nur (`ir3_compiler.c:241-242`); weiter usage in
  `src/freedreno/ir3/` gibt es nicht. Ein Stub/NULL genügt.
- **Minimal-Set zum Bauen:** `libnir`+`libcompiler` (NIR), `libmesa_util` (+`c11`-Threads, blake3),
  `libfreedreno_common` (Geräte-DB `freedreno_dev_info.c` aus `freedreno_devices.py`, `fd6_pack.h`,
  PM4-Header), `libir3encode`/`libir3decode` (aus `src/freedreno/isa`, XML-generiert), dazu generierte
  Header `freedreno_devices.h`, `a6xx-pack.xml.h`, `adreno-pm4-pack.xml.h` (aus
  `src/freedreno/registers/adreno/*.xml`). `[oss]`
- **Host-Präzedenz:** `malum-air2v3d/CMakeLists.txt` linkt genau dieses Muster für V3D (`libnir`,
  `libcompiler`, `libmesa_util`, blake3, c11) gegen `MESA_SRC_DIR`/`MESA_BUILD_DIR`;
  `malum-metal/drm-xnu/build_mesa_macos.sh` cross-buildt Mesa 27.0-devel (Gallium v3d) für
  `arm64-apple-macos15.0` mit clang+lld+Meson-Cross-File. Die A690-Variante ist dieselbe Baustelle, nur
  mit `libfreedreno_ir3` statt Gallium-v3d. `[host]`
- **Neuer Umstand:** Mesa-HEAD `8deb2050a62` (heute) aktiviert Gallium-Build auf macOS-Hosts upstream
  (MR 47053) — Malums lokale drm-xnu-Patches 0002/0003 (Darwin-libdrm-Lookup) könnten damit teilweise
  obsolet werden. `[oss]` `[open]`

### 3.3 Q3 — Lizenz

- **Mesa: MIT.** `licenses/MIT` (Standardtext) im Root; alle `src/freedreno`-Dateien tragen
  `SPDX-License-Identifier: MIT` (z. B. `ir3/meson.build:1`, `common/meson.build:1`); das
  Gallium-freedreno-Verzeichnis hat eine eigene LICENSE-Datei. Für Malum (MIT-Projekt) unproblematisch;
  Notices erhalten. `[oss]`
- **Linux-msm-Kernel** (`a6xx_gpu.c`): GPL-2.0 — für Malum irrelevant, da der Compiler-Lib nicht im
  Kernel läuft und der Kernel-Service clean-room (PDDRMmsm MPL-2.0/BSD-2/MIT per Plan-Doc) bleibt.
  `[oss]` `[host]`

### 3.4 Q4 — Integrationsoptionen in Malum

| Option | Bewertung | Abhängigkeiten |
|---|---|---|
| **(a) Userspace-Daemon hinter `malum_gpud`/`libdrm-xnu`** | **Realistisch — empfohlen.** Pi-5-Stack ist das Vorbild (Mesa-Compiler in Userspace, IOKit-User-Client statt DRM). Für A690: Mesa-ir3-Libs für arm64-macos bauen (Erweiterung von `build_mesa_macos.sh`), AIR→NIR (vorhanden) → ir3 → `variant->bin`, PM4-Emission (neu, `tu_cs`-Muster portieren), Submit über den P3-Kernel-Service-ABI (BO/Submit/Fence). **Turnip-Vulkan-Treiber und Vulkan-Loader werden nicht benötigt** — nur Compiler + Packet-Emission. | Mesa (MIT, gepinnt), libdrm-xnu-artiger Shim oder eigener Kernel-ABI, kein LLVM im Backend (LLVM nur im AIR-Frontend), kein Gallium |
| **(b) Direkt im Kernel-Kext** | **Unrealistisch.** ir3+NIR = Hunderte C-Dateien mit ralloc/pthread/blake3/C++-Disk-Cache; Kext-Budget RX `0x6f000` (Plan-Doc P2); keine Userland-Allokator/Thread-Infrastruktur. Der Kernel bleibt dünn (Ring/BO/Fence/Reset) wie in P2/P3 geplant. | — |
| **(c) Offline-Compiler** | **Sinnvoll als erster Meilenstein.** Die 33 WindowServer-Spezialisierungen (`malum-metal/air/`, alle bereits AIR→NIR-fähig) offline zu A6xx-Binaries kompilieren und ins Bundle einbetten — validiert ir3+PM4-Emission ohne Runtime-Compiler. Grenze: nur feste Shader, keine App-Shader zur Laufzeit. | wie (a), ohne Kernel-ABI |

### 3.5 Q5 — AIR→NIR-Wiederverwendung (`malum-air2v3d`)

- **Versionsabbild:** `air_to_nir.cpp` (1554 Zeilen) baut NIR direkt via `nir_builder` gegen die Headers
  des `mesa-v3d`-Baums (Mesa 27.0-devel). Die ir3-Backend-Libs **müssen aus demselben Mesa-Commit**
  gebaut werden (NIR-ABI ist nicht stabil); wie bei drm-xnu ein Checkout pinnen, beide Libraries daraus
  erzeugen. `[host]`
- **SSA/Vars:** Das Frontend erzeugt bewusst Pre-SSA-NIR mit `nir_variable` pro PHI und dem V3D-Backend
  überlassen `nir_lower_vars_to_ssa` etc. (`v3d_backend.cpp:139-149`). Für ir3 gilt analog: vars→ssa,
  dann IO-Lowering, dann Backend. `[host]`
- **Address Spaces:** Metal `addrspace(1)`=device→SSBO (`nir_var_mem_ssbo`), `(2)`=constant→UBO
  (`nir_var_mem_ubo`), `(3)`=thread→local/shared — im Frontend bereits als `PtrBinding`/
  `Air2V3DBindingKind` modelliert (`air_to_nir.cpp:83-92`, `air2v3d.h:38-45`). ir3 consumes diese
  Variablen-Modes direkt. `[host]`
- **Andock-Sequenz (belegt aus Gallium-Treiber `ir3_gallium.c:260-295` + Turnip `tu_shader.cc:3720-3770`):**
  1. IO-Lowering: Gallium nutzt `ir3_nir_lower_io_gallium` (`src/gallium/drivers/freedreno/ir3/ir3_descriptor.c:103`),
     Turnip `tu_lower_io` (Vulkan-Descriptor-Sets, `tu_descriptor_set.cc`) + `ir3_finalize_nir`
     (`ir3_nir.c:756`). Der Compiler-Kern bietet zusätzlich `ir3_nir_lower_io` (`ir3_nir.h:77`).
     **Malum ist weder Gallium noch Vulkan** → entweder eigene IO-Lowering (Metal-Bindings → ir3-Slots)
     oder Anpassung eines der beiden Muster. Das ist der Hauptintegrationsaufwand neben Texturbindung.
     `[oss]`
  2. `nir_shader_gather_info` → `ir3_finalize_nir(compiler, &nir_options, nir)` →
     `ir3_shader_from_nir(compiler, nir, &options)` (übernimmt NIR) → `ir3_shader_variant(shader, key, ...)`
     → `variant->bin`. `[oss]`
  3. Zu setzende Optionen: `ir3_shader_options.api_wavesize/real_wavesize` (`IR3_SINGLE_OR_DOUBLE` etc.),
     `ir3_compiler_options` (u. a. `push_ubo_with_preamble`, `disable_cache`). `[oss]`
- **Offener Designpunkt:** Textur-/Sampler-Bindung auf a6xx läuft über den Descriptor-Mechanismus
  (`a6xx_descriptors.xml`, `tu_descriptor_set.cc` / `ir3_descriptor.c`); Malums Metal-Texture/Sampler-
  Modelle müssen darauf gemappt werden. `[oss]` `[open]`

### 3.6 Q6 — PM4-/Machine-Code-Emission

Aufteilung (belegt am Tree): `[oss]`

- **ir3 liefert nur Shader-Machine-Code:** `ir3_shader_variant.bin` (`uint32_t*`, A6xx-ISA-Dwords, Größe
  `info.sizedwords`) plus `const_state`, `constant_data` (`ir3_shader.h:637+`).
- **PM4-Pakete emittert die Treiberebene, nicht ir3.** Turnip (`tu_cs` Packet7-Builder, `tu_cs.h:495-503`)
  emittiert u. a.: `CP_SET_MARKER` (Mode/RB-Zustand, `tu_cmd_buffer.cc:381-414`),
  `CP_DRAW_INDX_OFFSET` (Draws, `:9153+`), `CP_EVENT_WRITE`/`CP_EVENT_WRITE7` (Fences/Timestamps,
  `:108,197-202`), `CP_WAIT_FOR_IDLE`; Draw-State-Gruppen `TU_DRAW_STATE_PROGRAM_CONFIG/VS/FS/…` via
  `tu_cs_emit_draw_state` (`:5899+`).
- **Shader-Binding:** `tu_upload_variant` kopiert `variant->bin` in den Command-Stream-Speicher
  (`tu_shader.cc:3202-3220`).
- **Kernel-Seite:** `a6xx_cp_init` emittiert `CP_ME_INIT` (Type-7, 8 Dwords, „Enable multiple hardware
  contexts"=0x3) (`torvalds/linux` `a6xx_gpu.c:901-928`); Submission über `MSM_SUBMIT`/Submitqueue-IOCTLS
  (`tu_knl_drm_msm.cc:83-96`) bzw. KGSL unter Android (`tu_knl_kgsl.cc`). Malums P2/P3-Kernel-Service
  übernimmt die Ring-Verwaltung analog PDDRMmsm `a6xx_submit`. `[oss]` `[host]`
- **Packet-/Register-Definitionen:** generiert aus `src/freedreno/registers/adreno/*.xml` (`a6xx.xml`,
  `adreno_pm4.xml`, `a6xx_descriptors.xml`) → `a6xx-pack.xml.h`, `adreno-pm4-pack.xml.h` (in `fd6_pack.h`
  eingebunden). Für Malum direkt aus demselben Tree generierbar.
- **„Job-Slot":** Der Begriff taucht weder in Mesa/Turnip noch im geprüften Kernel-a6xx-Code auf;
  nächstes Konzept ist `CP_ME_INIT` „multiple hardware contexts". Likely aus PDDRMmsm-Spec/Adreno-Doku →
  `[open]`.

---

## 4. Empfehlung + Integrationsskizze

**Empfehlung: Mesa `ir3` (Turnip-Geräte-DB FD690), gepinnter Commit, Userspace-Build für arm64-macos.**
`nak` aussortieren (existiert nicht in Mesa); Gallium-freedreno nur als Referenz für Nicht-Vulkan-IO-
Lowering (`ir3_descriptor.c`) und PM4/State-Group-Muster.

Integrationsskizze (folgt Plan-Doc P3/P4):

1. **Tree pinnen:** Ein Mesa-Checkout (z. B. `8deb2050a62` oder neuer) als gemeinsames Fundament für
   AIR-Frontend-Header **und** ir3-Libs (wie `mesa-v3d`/drm-xnu-Muster). `[host]`
2. **Cross-Build erweitern:** `build_mesa_macos.sh` um `libfreedreno_ir3` + `libfreedreno_common` +
   `libir3encode/decode` + generierte Geräte-/PM4-Header ergänzen (Meson-Targets existieren;
   `build_by_default:false` → explizit bauen). `[oss]`
3. **Backend-Analog zu `v3d_backend.cpp`:** neue `a6xx_backend.cpp`: NIR (aus `air_to_nir`) →
   vars→ssa/IO-Lowering (eigenes Metal-Mapping oder adaptiertes `ir3_nir_lower_io`) → `ir3_finalize_nir`
   → `ir3_shader_from_nir` → `ir3_shader_variant` → `variant->bin` + `const_state`/`constant_data` +
   Disasm (`ir3_disasm`). Fehlerpfad: expliziter `UNSUPPORTED`-Return statt Stillschweigens (AGENTS.md).
   `[oss]`
4. **PM4-Emitter (neu, klein):** `tu_cs`-Packet7-Muster + A6xx-Paketdefinitionen portieren
   (CP_SET_MARKER/CP_DRAW_INDX_OFFSET/CP_EVENT_WRITE7/Draw-State-Gruppen); Shader-Bin in BO/Stream legen.
   `[oss]`
5. **Submit:** über P3-Kernel-Service (BO/Submit/Fence/Timeout/Reset) — Ring/CP-Init (`CP_ME_INIT`) bleibt
   im Kernel, wie PDDRMmsm-Referenz. `[oss]` `[host]`
6. **Meilenstein-Reihenfolge:** (c) Offline-Compiler über die 33 WindowServer-Spezialisierungen →
   G-User-Offscreen-Test (Sentinel/Fence-Readback nach P2) → (a) Runtime-Daemon. `[host]`

---

## 5. Offene Fragen

1. `[open]` Existiert ein gepflegter Out-of-Tree-Adreno-nak-Fork (Iago Toral)? Nicht auffindbar (kein
   public Repo, kein Blog-Post; Toral arbeitet am Pi-Stack). Wahrscheinlich tot — vor einer endgültigen
   Absage GitLab-Zugriff (itoral/mesa) nutzen.
2. `[open]` „Job-Slot"-Terminologie: gegen PDDRMmsm-Spec/Adreno-Doku verifizieren (in Mesa/Kernel-a6xx
   nicht vorhanden; nächstes Konzept `CP_ME_INIT`-Hardware-Contexts).
3. `[open]` Textur-/Sampler-Binding-Strategie für Nicht-Vulkan-ir3-Nutzung (Descriptor-Mechanismus vs.
   Gallium-Stil) — Hauptintegrationsaufwand.
4. `[open]` Ir3-Disk-Cache (C++, blake3) unter arm64-macos: bauen oder via
   `ir3_compiler_options.disable_cache` abschalten?
5. `[open]` Macht Mesa-HEAD `8deb2050a62` (Gallium/macOS upstream, MR 47053) Malums drm-xnu-Patches
   0002/0003 obsolet?
6. `[open]` Exakte NIR-ABI-Deckungsgleichheit zwischen Malums `air_to_nir` (gebaut gegen `mesa-v3d`-Tree)
   und dem ir3-Tree — beide auf identischen Commit pinnen und per Test absichern.
7. `[open]` Keine Q8B-Hardware-Evidenz: Kompilierter A6xx-Machine-Code ist bis G-A690/G-User unverifiziert;
   alle A690-Aussagen stammen aus Linux/Q8B-Community-Berichten und Mesa-Code, nicht aus Board-Messungen.

---

## 6. Quellen

**Mesa (Clone `8deb2050a62`, 27.0.0-devel; Original: gitlab.freedesktop.org/mesa/mesa):** `[oss]`
- `src/freedreno/common/freedreno_devices.py:665-695` (FD690/a6xx_gen4), `freedreno_dev_info.py:86-108`
  (GPUId/Chip-ID-Wildcard)
- `src/freedreno/ir3/meson.build:135-152` (`libfreedreno_ir3`), `ir3_compiler.h:268-286`,
  `ir3_compiler.c:241`, `ir3_shader.h:637+`, `ir3_shader.c:1011`, `ir3_nir.c:756`, `ir3_nir.h:77`
- `src/freedreno/common/meson.build:16-47` (`libfreedreno_common`), `src/freedreno/isa/meson.build`
  (`libir3encode/decode`)
- `src/freedreno/vulkan/tu_shader.cc:3720-3770, 3202-3220`, `tu_cmd_buffer.cc:108,197-202,381-414,5899+,9153+`,
  `tu_cs.h:495-509`, `tu_knl_drm_msm.cc:83-96`, `tu_descriptor_set.cc` (`tu_lower_io`)
- `src/gallium/drivers/freedreno/ir3/ir3_gallium.c:260-295`, `ir3_descriptor.c:103`;
  `src/freedreno/meson.build` (kein nak- subdir)
- `licenses/MIT`; `docs/drivers/freedreno.rst`, `docs/drivers/freedreno/ir3-notes.rst`; `meson.options:88`
- Git-Historie-Check: `git log -- src/freedreno/nak` (leer, Historie bis `568a27588d1` 2013-12-20);
  Nouveau-nak: `src/nouveau/compiler/nak/`, Commit `86fff9f54` (MR 47578)

**Web:** `[oss]`/`[forum]`
- Mesa 21.2.0 Release Notes (a6xx gen4 initial): docs.mesa3d.org/relnotes/21.2.0.html
- Collabora, „Mesa on Android: Turnip, SkiaVK, Cuttlefish CI" (A6xx Vulkan-1.3-Konformität): collabora.com
- Phoronix, „Mesa 25.1 Turnip ARM64 Default" (in Repo-Research-Doc zitiert); „Freedreno Driver Drops Its
  Old Shader Compiler" (Mesa 10.6)
- Linux `drivers/gpu/drm/msm/adreno/a6xx_gpu.c:901-928` (`a6xx_cp_init`, `CP_ME_INIT`), torvalds/linux master
- Banners-Turnip Release Notes/Commit-Historie (Turnip v27.0.0-20261218 = Mesa main `8be58d9`; nur
  Nouveau-nak-Commits): github.com/The412Banner/Banners-Turnip
- Iago Toral Blog (kein nak-Beitrag; Pi-Stack-Fokus): blogs.igalia.com/itoral

**Malum-intern (Host):** `[host]`
- `docs/research/2026-12-19-macos-arm64-ecosystem.md`, `docs/research/2026-12-16-q8b-adreno-research.md`,
  `docs/superpowers/plans/2026-12-19-pddrmmsm-q8b-gpu-port.md` (P3 Shader-Pfad)
- `malum-air2v3d/` (`air_to_nir.cpp`, `v3d_backend.cpp`, `CMakeLists.txt`, `include/air2v3d/air2v3d.h`),
  `malum-metal/drm-xnu/` (`build_mesa_macos.sh`, README), `malum-metal/air/README.md`
- Branch `q8b-port` @ `2877567`

*Arbeitsartifact: Mesa-Partial-Clone unter `…/opencode/mesa-src` (für Folge-Inspektion behalten).*