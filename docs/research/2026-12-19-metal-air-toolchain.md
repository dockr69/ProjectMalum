# Recherchebericht: AIR-Seite des Metal-Shader-Pfads (AIR → NIR → IR3/A6xx)

Herkunft: Multiagent-Recherche-Lauf 2026-12-19 (read-only Agent); Bericht inhaltlich übernommen,
Evidenz-Tags und Quellen wie gerettet. Projekt: Malum, Branch `q8b-port` (Basis `2877567`) ·
**Datum:** 2026-12-19 · **Modus:** Read-only, keine Repo-Änderungen.
**Evidenz-Tags:** `[host]` = Live-Inspektion auf diesem macOS-Host · `[oss]` = Open-Source-Code/Doku ·
`[forum]` = Forum/Blog/Log · `[open]` = offen.

---

## 0. Kurzfazit

1. **AIR-Version:** Die Stock-macOS-27-System-Shaders (direkt auf diesem Host geprüft) sind **AIR 2.9**
   (`air64_v29-apple-macosx27.2.0`, Producer `Apple metal version 32023.922 / metalfe-32023.922.4`)
   `[host]`. `malum-air2v3d` targett genau AIR 2.9 (Function Constants, `{ <4 x float>, i8 }`-Sparse-Tupel)
   und parst über den LLVM-Bitcode-Reader (LLVM 18–23 unterstützt). **Kompatibilität: ja** für den
   relevanten Korpus.
2. **Wiederverwendung für A6xx:** Das AIR-Frontend von `malum-air2v3d` (MTLB-Container,
   Function-Constant-Spezialisierung, Static-Init-Auswertung, strukturierte CFG-Lowering) ist
   Backend-neutral bis auf NIR. Neu für A6xx ist primär das **Backend** (Mesa `ir3`/freedreno statt
   `v3d_backend.cpp`) und das **Binding-ABI** (Descriptor-sets/TMU-Bindings statt V3D-UBO/SSBO/TMU-Slots).
3. **Prior Art:** Neben den bereits notierten Projekten (UniXNU NativeMetal/AirNir, Snapintosh air2ir3,
   HakiOS arcturus) gibt es neuere Stände: **Scion-Project/scion-kernel** (HakiOS-Fork mit deutlich
   ausgebautem AIR→NIR-Status: 321/456 Module NIR-valid, 54 auf GPU ausgeführt) und
   **ry-diffusion/Chlorophyll** (AIR→NIR→ir3 für Adreno 630 = a6xx, aber archiviert; Nachfolger Crimson
   nutzt metal2vulkan/Turnip ohne AIR-Frontend).

---

## 1. Versions-Matrix: Stock-27-AIR vs. `malum-air2v3d`

| Eigenschaft | Stock macOS 27 (dieser Host) | `malum-air2v3d` | Bewertung |
|---|---|---|---|
| AIR-Version der System-Shaders | **AIR 2.9** — Triple `air64_v29-apple-macosx27.2.0`, direkt aus `/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/SkyLightShaders.air64.metallib` gelesen `[host]` | Doku/Code zielt auf AIR 2.9 (`docs/MACOS-27-PI5-PORTING-GUIDE.md` Z. 172; FC-Handling, Sparse-Tupel) `[oss]` | **kompatibel** |
| Metal-Compiler-Version | Producer-String: `Apple metal version 32023.922 (metalfe-32023.922.4)` `[host]` | nicht versioniert; liest Bitcode generisch über LLVM | ok |
| Bitcode-Container | Legacy-Wrapper `DE C0 17 0B` im MTLB; 33 Funktionen, Bitcode-Sektion bei `0x28dc` `[host]` | `extract_metallib_bitcode()` parst MTLB (`MTLB`-Magic, `OFFT`/`MDSZ`/`NAME`-Tags) **und** beide Wrapper (`BC\xC0\xDE` neu, `DEC0170B` alt) + Fallback-Scanner (`air_module.cpp` Z. 75–162) `[oss]` | **kompatibel** |
| LLVM für Parsing | Host: Homebrew **LLVM 23.1.7** `[host]` | `CMakeLists.txt` nimmt `llvm-config` vom PATH; Code hat `LLVM_VERSION_MAJOR >= 23`-Guards; Commits nennen LLVM-18–23-Kompatibilität `[oss]` | ok, aber **nicht gepinnt** → `[open]` |
| `xcrun metal` auf diesem Host | **nicht lauffähig:** Xcode.app vorhanden, aber „missing Metal Toolchain; use: xcodebuild -downloadComponent MetalToolchain" `[host]` | — | Kann auf diesem Host **kein** frisches `.metal`→`.air` erzeugen; `[open]` |

**Wichtige Host-Inspektionsdetails** `[host]`:

- `sw_vers`: macOS 27.2 (26B118); `xcode-select` zeigt auf CommandLineTools, Xcode.app unter
  `/Applications` aber ohne Metal-Toolchain-Komponente.
- Die geparste `SkyLightShaders.air64.metallib` enthält 33 Funktionen (u. a. `SimpleVertexShadow`,
  `UberCompositeVertex/Fragment`, `UberResampleLanczosFragment*`, `RippleFragment`) — deckungsgleich mit
  der in `docs/MACOS-27-PI5-PORTING-GUIDE.md` und `malum-metal/air/README.md` genannten „33/33
  SkyLight-Shaders"-Aussage.
- Sichtbare AIR-Metadaten im Bitcode: `air.vertex`, `air.fragment`, `air.vertex_input`,
  `air.vertex_output`, `air.texture`, `air.buffer`, `air.sampler_state`, `air.function_constant`,
  `air.position`, `air.location_index`, `air.perspective`, `air.no_perspective`, `air.center`,
  `air.compile.fast_math_enable`, `air.max_*`-Grenzwerte.
- **Zusätzlicher Fund:** `malum-metal/air/` enthält bereits einen **zweiten, unabhängigen AIR-Frontend-Pfad**:
  `airspec.c` nutzt den HakiOS/DarwinTV-Frontend (`nir_air.h`, `air_to_nir()` in C, MIT) direkt gegen
  Mesa-NIR. Das ist für A6xx ggf. der kürzere Weg (ir3-seitig etabliert), während `malum-air2v3d` das
  eigene C++20-Frontend ist. `[oss]`

**Kompatibilitätsurteil:** AIR 2.9 deckt sich auf beiden Seiten. Risiko besteht nur bei (a) künftigen
AIR-Versionen neuerer Xcode-Metal-Toolchains (auf diesem Host nicht prüfbar, `[open]`) und (b) dem
ungepinnten LLVM (`llvm-config` vom PATH).

---

## 2. `malum-air2v3d`-Coverage und A6xx-Lücken

Stand: `src/air_module.cpp` (582 Z.), `src/air_to_nir.cpp` (1554 Z.), `include/air2v3d/air2v3d.h`,
`tests/test_air2v3d.cpp`, `v3d_backend.cpp` `[oss]`.

### 2.1 Was das Frontend schon abdeckt

| Bereich | Coverage in `malum-air2v3d` |
|---|---|
| Container | MTLB-Funktionstabelle (NAME/OFFT/MDSZ), Bitcode-Sektion, Fallback-Scanner; LLVM-Bitcode **und** `.ll`-Text |
| Stages | VS/FS/CS via `!air.vertex`/`!air.fragment`/`!air.kernel`; Fallback: erste nicht-`air.static_init`-Funktion |
| Parameter | `air.buffer` (AS2→UBO, sonst→SSBO), `air.texture` (**nur 2D**), `air.sampler`, vertex/fragment input, vertex_id, instance_id, position, front_facing, sample_id, alle 4 Thread-Position-Semantiken; Function-Constant-Parameter-Metadaten |
| Outputs | position, point_size, render_target (RT-Index), depth, generische Varyings mit `air.location_index` |
| Function Constants | `air.fc_init`-Sektion + `MTL_FC_INIT_<idx>`-Namen, `air.static_init`-Auswertung (`_GLOBAL__sub_I_*`), `air.normalize_function_constant_predicate`-Faltung, Konstanten-Propagation in AS2-Globals, constexpr/`__air_sampler_state`-Globals, dynamische Indizes in Konstant-Arrays (Select-Kette, ≤256 Einträge) |
| CFG | Strukturierte Emission via DominatorTree/PostDominatorTree/LoopInfo; if/else-Regions, Loops (`nir_push_loop`), PHI-Demotion → `nir_lower_vars_to_ssa` |
| Instruktionen | Alle Arithmetik-/Vergleichs-Ops (bis 4 Komponenten; breitere Vektoren werden **abgelehnt**), select, extract/insertelement (nur konstanter Index), shufflevector, insert/extractvalue (1 Index), Casts, GEP (konstant + dynamisch), alloca→local var, load/store (UBO/SSBO/local/const-global), freeze |
| Math-Intrinsics | fma, dot, sqrt, rsqrt, sin, cos, exp2, exp, log2, log, pow, fabs, fmin/fmax, clamp, saturate, floor, ceil, fract, mix, dfdx/dfdy, discard, all/any, sign, round/rint, trunc, step, smoothstep, select, convert (f/s/u), abs, smin/smax/umin/umax, clz, popcount; `air.fast_*`-Präfix-Normalisierung; diverse `llvm.*`-Intrinsics |
| Textur | `air.sample_texture_{1d,2d,3d,cube}.{...}` (+grad, +lod), `air.read_texture_2d`, `air.get_{width,height}_texture_2d`; **AIR-2.9-Sparse-Tupel `{ <4 x float>, i8 }`** wird entpackt (i8-Residency-Flag verworfen) |
| Compute | `air.wg.barrier`; Workgroup-Size aus Compile-Optionen (Default 16×1×1) |

### 2.2 Lücken — allgemein und speziell für A6xx

| Lücke | Status bei V3D | Relevanz für A6xx |
|---|---|---|
| **Backend** | `v3d_backend.cpp` (V3D 7.1.7 QPU) | **Komplett neu:** Mesa `ir3` (freedreno) als Backend; A6xx (a630/a660) wird von ir3 unterstützt |
| **Binding-ABI** | V3D-Slots: UBO/SSBO/TMU/Sampler-Indizes direkt | **Neu:** ir3-Descriptor-Set-Zuordnung, TMU-Bindings, Buffer-Device-Table (Vergleich: Snapintosh air2ir3 „BINDING-ABI", HakiOS `air_resource_kind` mit `THREADGROUP_BUFFER`/`IMAGE`) |
| **Threadgroup-Speicher** | `alloca`→lokale NIR-Variable; Barrier nennt `nir_var_mem_shared`, aber es gibt **keinen** expliziten Shared-Memory-Zuweisungspfad | Für Compute mit `threadgroup`-Speicher nötig (ir3: shared/local memory) |
| **Atomics** | nicht implementiert (`air.atomic_*` fehlt) | Compute-Korrektheit; ir3 kann `nir_atomic_*` |
| **Subgroup-/Baryzentrik** | keine `air.subgroup_*`, keine Baryzentrik-Intrinsics; `air.position` wird als Varying-Load emuliert | Metal `[[barycentric]]`, simdgroup_ops — für einfaches Rendering verzichtbar |
| **Texturen** | nur 2D-Float-Sampling; keine Texture-Arrays, MSAA, Depth-Texture-Sampling, Storage-Images/Imageblocks, Bindless, Framebuffer-Fetch | WindowServer-Korpus braucht v. a. 2D; MPS/Compute kann mehr brauchen |
| **Argument buffers / Tier-2** | indirekte Calls werden abgelehnt | Später nötig; Snapintosh/HakiOS lösen über Driver-Table |
| **`air.visible`/Library-Funktionen** | nicht behandelt (kein Linken von Helpern über Entry-Funktionen hinaus außer Inlining) | HakiOS-Frontend hat `library_wrapper`/`linked` — Referenz |
| **64-Bit-Ganzzahl** | auf 32 Bit gemappt (`llvm_scalar_bits`) | korrektheitskritisch für Addressarithmetik auf A6xx prüfen |
| **Vektoren > 4** | Ablehnung (dokumentiert, gut) | ir3 kann breiter; zunächst ok |
| **Dynam. extract/insertelement** | abgelehnt | ggf. für Swizzles nötig |
| **Threadgroup-Size** | nur aus Compile-Optionen, nicht aus AIR | Zur Laufzeit vom API-Dispatch kommen; ABI-Klärung nötig |

**Was A6xx-spezifisch neu ist vs. Wiederverwendung:** Das Frontend (MTLB, FC-Spezialisierung,
Static-Init, CFG, Intrinsic-Tabelle) ist bis auf NIR-Hilfsfunktionen geräteneutral und wiederverwendbar.
Neu sind: ir3-Backend-Anbindung, Binding-/Descriptor-ABI, PM4-Command-Stream (außerhalb dieses
Auftrags), Texture-Format-Mapping und die Frage, ob `malum-air2v3d` oder das HakiOS/DarwinTV-Frontend
(bereits in `malum-metal/air` verdrahtet, MIT) als Basis dient.

---

## 3. Minimal-Feature-Set

### (a) Headless-Compute
1. `!air.kernel`-Stage-Erkennung + Workgroup-Size (aus Dispatch-API, nicht aus AIR).
2. Device-Buffer als SSBO (Load/Store, konstante + dynamische Offsets) — vorhanden.
3. Threadgroup-Speicher + `air.wg.barrier` — **Lücke** (siehe 2.2).
4. Basis-Arithmetik, Konvertierungen, Kontrollfluss — vorhanden.
5. Function Constants optional (Vorfaltung reicht für Bruchloos).
6. SSBO-Reflection/Ausgabe für das Binding-ABI — vorhanden, aber V3D-Slot-Schema muss auf ir3-ABI mappt.

### (b) Einfaches Rendering (VS/FS mit Textur)
1. VS: `air.position`-Output, generische Varyings mit `air.location_index` — vorhanden.
2. FS: `air.sample_texture_2d` + Sampler + `air.render_target`-Output — vorhanden.
3. UBO (`air.buffer` AS2) für Uniforms — vorhanden.
4. BGRA/Format-Swap und RT-Maske — in `Air2V3DCompileOptions` vorhanden, muss auf A6xx-Formatmapping
   übersetzt werden.
5. Für WindowServer-Kompositing zusätzlich: Multi-Textur-Sampling (mehrere `air.texture`-Argumente) —
   strukturell vorhanden (Slot-Zählung), aber Binding-ABI neu.

---

## 4. Prior-Art-Check

Bereits notiert in `docs/research/2026-12-19-macos-arm64-ecosystem.md` (Abschnitt 6): UniXNU
**NativeMetal** (AIR 2.4–2.9→NIR→IR3→PM4, nur A740/A750), UniXNU **AirNir** (AIR 2.6, schmal),
Snapintosh **air2ir3** (a8xx, „Refuse statt Silent Fallback"), HakiOS **arcturus** (A6xx/A7xx, MIT,
Mesa ir3). `[oss]`

**Neu bzw. aktualisierender Befund:**

| Projekt | Befund | Quelle |
|---|---|---|
| **Scion-Project/scion-kernel** (HakiOS-Fork, ~4500 Commits, aktiv Nov/Dez 2026) | `docs/air.md` (4990 Z.): eigener Bitcode-Reader-Entscheid (LLVM-Reader wegen AIR-Versions-Upgrades), Korpus-Tooling über 456 System-`.metallib`-Module: **456 gelesen, 321 NIR-valid + ir3-kompiliert, 255 numerisch identisch zu LLVM, 54 auf echter Adreno-GPU ausgeführt** (7 drawn, 23/47 kernels). Das ist eine **deutlich weitere Entwicklung** als der im Ökosystem-Doku notierte Stand „arcturus: README-Status `gpu=0`". Für A6xx-Relevanz: läuft auf Exynos 9810 (Mali) bzw. SC7280/Adreno-SoCs der HakiOS-Line; die AIR→NIR-Schicht ist geräteunabhängig. Lizenz: HakiOS-Regeln (MIT für `tools/gpu/air`-Ebene; Einzelprüfung nötig). | github.com/Scion-Project/scion-kernel, `docs/air.md` `[oss]` |
| **ry-diffusion/Chlorophyll** (Bergamota, Adreno 630 = **a6xx**) | AIR→NIR→ir3-Frontend + Metal-API über freedreno, iOS 18. **Archiviert 2026-11-26**; Nachfolger **Crimson** (`ry-diffusion/Crimson`) nutzt metal2vulkan auf Turnip, „Mesa 26.2.5 **without the AIR frontend**". Damit: letzter direkter AIR→ir3-Versuch auf a6xx ist archiviert; der Nachfolger gibt die AIR-Strecke auf. | github.com/ry-diffusion/Chlorophyll README `[oss]` |
| **elkir0/darwintv** `tools/gpu/air/` | Bereits in Malum nutzbar: `malum-metal/air/build_air_host.sh` pinnt den DarwinTV-Port des HakiOS-Frontends (MIT) + `air2nir`; `airspec.c`/`spec_batch.py` bauen darauf. | `malum-metal/air/README.md` `[oss]` |

**Einordnung:** Für Malums Q8B/A690-Ziel ist die wertvollste neue Information, dass (1) das
HakiOS/Scion-Frontend einen messbaren, korpus-getesteten Stand mit GPU-Ausführung erreicht hat und
(2) ein a6xx-spezifischer AIR→ir3-Versuch (Chlorophyll) existierte und archiviert wurde — die
Lücken/Gründe dafür (falls dokumentiert) sind vor einer Neuentwicklung zu lesen. `[open]`

---

## 5. Offene Fragen

- `[open]` **Welche AIR-Version erzeugt die Xcode-27-Metal-Toolchain beim Kompilieren?** Auf diesem Host
  nicht prüfbar (Metal-Toolchain-Komponente fehlt: `xcodebuild -downloadComponent MetalToolchain`). Die
  System-Shaders sind AIR 2.9 `[host]`; ein frisch kompilierter `.metal`-Testshader würde das
  bestätigen/präzisieren.
- `[open]` **LLVM-Pinning:** `malum-air2v3d` nimmt `llvm-config` vom PATH (Host: 23.1.7 `[host]`);
  AIR-Versionen zukünftiger Toolchains könnten neuere Bitcode-Features bringen. Pinnen oder
  Versionsmatrix dokumentieren.
- `[open]` **Frontend-Wahl:** Eigenes `malum-air2v3d`-Frontend vs. HakiOS/DarwinTV-Frontend (bereits in
  `malum-metal/air` verdrahtet, Korpus-Tooling, GPU-belegter Stand bei Scion). Kriterien: Lizenz (beide
  MIT), AIR-2.9-Abdeckung, ir3-NIR-Optionen, Testkultur.
- `[open]` **Chlorophyll-Archivgründe:** Warum wurde der a6xx-AIR→ir3-Pfad eingestellt (Qualität? Aufwand?
  Turnip-Wechsel)? Nur aus README ableitbar; `docs/FIXES.md`/Commits nicht geprüft.
- `[open]` **Threadgroup-Size-Quelle:** AIR enthält die Dispatch-Größe nicht; das Binding-ABI (wer
  liefert `threadgroup_size`?) muss mit dem künftigen A6xx-Command-Stream geklärt werden.
- `[open]` **64-Bit-Ints:** Current mapping auf 32 Bit — für Pointer-/Offsets-Arithmetik auf A6xx ggf.
  korrektheitskritisch; Verifikation aussteht.
- `[open]` **Keine Hardware-Aussagen:** Alle A6xx-Bezüge in diesem Bericht sind Code-/Doku-Analysen; es
  gab keinen Q8B-/A690-Lauf.

---

## 6. Quellen

**Host-Inspektion (dieser Rechner, macOS 27.2 / 26B118):**
- `/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/SkyLightShaders.air64.metallib`
  — MTLB-Header, 33 Funktionen, Producer `Apple metal version 32023.922 (metalfe-32023.922.4)`, Triple
  `air64_v29-apple-macosx27.2.0` (Python-Struktur-Parser, nur lesend).
- `xcrun metal --version` / `DEVELOPER_DIR=/Applications/Xcode.app/...` → „missing Metal Toolchain";
  `sw_vers`; `llvm-config --version` → 23.1.7 (Homebrew).

**Repo-intern (Commit-Stand `2877567`+):**
- `malum-air2v3d/src/air_module.cpp`, `src/air_to_nir.cpp`, `include/air2v3d/air2v3d.h`,
  `tests/test_air2v3d.cpp`, `CMakeLists.txt`, `README.md`.
- `malum-metal/air/airspec.c`, `malum-metal/air/README.md` (WindowServer-Messung macOS 27.2.1,
  2026-12-10, Pi).
- `docs/MACOS-27-PI5-PORTING-GUIDE.md` (Z. 108–125, 172: AIR-2.9-Fakten, 33/33 SkyLight).
- `docs/research/2026-12-19-macos-arm64-ecosystem.md` (Abschnitt 6: bestehende Prior Art).
- Git-Historie `malum-air2v3d`: LLVM-18–23-Kompatibilitäts-Commits (`30b4c08`, `32dba4e`, `ea9783e`),
  `c2ff90c` (Function-Constant-Capture + AIR-Tools).

**Extern (Web, abgerufen 2026-12-19):**
- https://github.com/Scion-Project/scion-kernel — `docs/air.md` (456-Modul-Korpus, 321 NIR, 54 GPU),
  README (HakiOS-Fork, Galaxy S9/Pixel 10).
- https://github.com/ry-diffusion/Chlorophyll — README (Adreno 630, AIR→NIR→ir3, archiviert 2026-11-26,
  Nachfolger Crimson).
- https://github.com/Snapintosh/air2ir3 — README (BINDING-ABI, COVERAGE, a8xx) — nur zur Einordnung
  bereits bekannt.
- https://github.com/oosexgang/hakios-xnu-kernel — `graphics/arcturus/tools/mesa/air/nir_air.h`,
  `air_to_nir.c` (Frontend-Referenz, MIT).