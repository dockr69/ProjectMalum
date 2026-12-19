# Minimal-Metal-Shader-Set für einen bootenden Desktop — Scoped-Analyse (Malum / Q8B Adreno 690)

Datum: 2026-12-19. Frage: (A) Welches **minimale** Metal-Shader-Set braucht WindowServer/SkyLight für einen
bootenden Desktop — vs. volle Liquid-Glass-Funktionalität? (B) Was bedeutet das für den
AIR→NIR→IR3-Compiler-Coverage-Aufwand (`malum-air2v3d` + Mesa `ir3`) und die Offline-Meilenstein?
Methode: lokale Repo-Analyse + Host-Inspektion auf macOS 27.2 (26B118, M4 Max) **ohne Metal Toolchain**
(`xcrun metal` unbrauchbar). Verwendet: eigene Python-MTLB-Parser (analog `malum-air2v3d/src/air_module.cpp`),
`llvm-dis` (Homebrew LLVM 23) auf extrahierte AIR-Bitcode-Slices. **Keine Q8B-Hardware**; alle A6xx/ir3-Aussagen
sind Code-/Doku-Analysen.

Evidenz-Tags: **[host]** = auf diesem Host gemessen (Kommando/Output zitiert), **[repo]** = aus Repo-Dateien
(Pfad), **[oss]** = Upstream-Quelle, **[open]** = ungeklärt/abgeleitet/geschätzt.

---

## 1. Vorhandene Artefakte im Repo

**Keine Shader-Binaries sind eingecheckt.** `glob **/*.metallib`, `**/*.air`, `**/*.metal` → repo-weit
**0 Treffer**. Das Pi-5-Capture-Verzeichnis `/private/tmp/malum_shaders` existiert auf diesem Host nicht.
Vorhanden sind Tooling + Vor-Recherche:

| Artefakt | Ort | Inhalt |
|---|---|---|
| AIR-Frontend-Harness | `malum-metal/air/` | HakiOS/DarwinTV AIR→NIR-Frontend (MIT, nicht vendoriert); README hält die Pi-5-Messung vom 2026-12-10 fest `[repo]` |
| WindowServer-Capture/Replay | `malum-metal/rwa/` | `malum_gpud.c`, `rwa_smoke.c`, Manifest-Skripte, `rwa_replay.inc`; konsumiert `/private/tmp/malum_shaders/index.txt` + `frame.txt` — die Captures selbst fehlen |
| Shader-Capture-Plug-in-Code | `malum-metal/MalumV3DMetal.m` (Z. 2130–2194, 2323–2349, 3707–3724) | Dokumentiert, was WindowServer auf Pi-5 verlangt `[repo]` |
| Compiler + Claims | `malum-air2v3d/`, `docs/MACOS-27-PI5-PORTING-GUIDE.md` (Milestone 8), `ROADMAP.md:15` | „33/33 SkyLight → V3D"-Claim; Tests nutzen **nur synthetische `.ll`-Fixtures** |

Wichtige `[repo]`-Fakten aus `malum-metal/air/README.md`: WindowServer lädt 3 Bibliotheken (QuartzCore
`default.metallib` 188 MB fat, `SkyLightShaders.air64.metallib`, MPSImage `default.metallib`) und baut
~105 Render-Pipelines. CoreAnimation-Compositing = zwei Uber-Shader `fixed_vert_lph_{spc,gen}` /
`fixed_frag_lph_{cpf,cph}` mit bis zu 60 Function Constants. Liquid Glass = `glass_background_*_lph` +
`variable_blur_*`/`downsample_*`/`narrow_blur_*`-Kette. Pi-5-Messung: alle 33 distintospezialisierungen, die
WindowServer anfragte, übersetzt (21–103 NIR-Insns für Uber-Varianten, 600–2.600 für Glass-Shader).

---

## 2. Host-Enumerierung ohne Metal Toolchain

Alle folgenden Angaben **live auf diesem Host gemessen** `[host]`.

**SkyLightShaders.air64.metallib** (`/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/`, 571.552 B) — geparst mit Python-MTLB-Parser (analog `air_module.cpp:75-162`):
- **33 Funktionen** (Tabellen-Zählerfeld = 33), Producer `Apple metal version 32023.922 (metalfe-32023.922.4)`, Triple `air64_v29-apple-macosx27.2.0`.
- Familien (alles minimale Compositing-Basis): `Simple*` (Color/Vertex/Texture/Mesh/Grayscale), `Uber*` (Composite/ResampleLanczos), `Blur*`, `Shadow*`, `InPlace*`, `ColorFill*`, `Alpha*`, `GroupFade*`, `Ripple*`, Debug.

**QuartzCore `default.metallib`** (`/System/Library/Frameworks/QuartzCore.framework/Versions/A/Resources/`, 187.944.240 B):
- Fat-Container (`cafebabe`, nfat=21); erster MTLB-Slice bei Offset 432. Scan über alle `MTLB`-Magics:
  **5.674 MTLB-Slices, 16.346 Funktions-Einträge, 523 distintos Namen** (442 „reale" + 81 `Timg*`/`Tmua*`-Labels).
- Jeder gesamplete Slice trägt Triple `air64_v29-apple-macosx27.2.0`.
- Familien-Histogramm der 442 realen Namen: `glass_*` 36, `narrow_blur_*` 24, `path_*` 22, `downsample_*` 19,
  `tile_*` 13, `compute_*` 12, `variable_blur_*` 11, `stroke_*` 10, `fixed_*` 7, `std_*` 6, `sdf_*` 6, dazu
  `asg_*`, `brim/rim/radial/conic/axial`, `chromatic_*`, `buffer/image/alpha/inplace/edr/resolve/attachment/simple/blur/upsample`.

**Metal.framework `default.metallib`** (28.508 B): nur **5 Compute-Kernels** (`object_prefix_sum_kernel`,
`no_object_prefix_sum_kernel`, `mesh_prefix_sum_kernel_1..3`) — Metal-intern, kein WindowServer-Desktop-Rendering.

**MPSImage `default.metallib`**: auf diesem Host unter `MetalPerformanceShaders.framework/.../Resources/`
**nicht gefunden** (die Pi-5-Messung sagt, WindowServer lädt sie dort). `[open]` wo sie auf 27.2 liegt
(dyld cache? on-demand?).

---

## 3. AIR-Disassembly ohne Metal Toolchain

12 repräsentative Slices extrahiert (legacy `DE C0 17 0B`-Wrapper entfernt) und mit Homebrew `llvm-dis`
(LLVM 23) disassembliert — das funktioniert, weil **AIR Standard-LLVM-Bitcode** ist `[host]`:

- `SimpleColorFragment`: buchstäblich `ret %1` — Pass-Through, **null** AIR-Intrinsics.
- `SimpleTextureFragment`: nur `air.sample_texture_2d.v4f32`.
- Alle gesampleten Vertex-Shader (`SimpleVertex`, `UberCompositeVertex`, `fixed_vert_lph_spc`, `std_vert0_lph`):
  **keine AIR-Intrinsics** außer FC-Prädikat-Helfern (`normalize_function_constant_predicate`, `is_function_constant_defined`).
- `UberCompositeFragment`: 2D-**und `sample_texture_1d_array`**-Sampling (in inline-matiertem `ColorCorrectionLUT`-Helfer,
  Konstant-Slice-Indizes 0–5), `dot/mix/fast_*/dfdx/dfdy`, 7 FC-Referenzen.
- `fixed_frag_lph_cph`: **91 distintos AIR-Intrinsics**; `sample_texture_2d.v4f16` (66×), `sample_texture_3d.v4f16`
  (15×, LUTs), `read_texture_2d`, `get_null_texture_3d`, `fwidth.f32` (26×), `is_function_constant_defined` (38×),
  heavy f16+f32 Math, 43 FC-Referenzen.
- `glass_background_all_lph`: f16-lastig (`log2.f16`, `sqrt.f16`, `fma.f16`), 21× `sample_texture_2d.v4f16`, keine FCs.
- `variable_blur_frag_lph`: zusätzlich `get_num_mip_levels_texture_2d`, `get_width/height_texture_2d`.
- `compute_clear`: **Kernel-Stage**; `imageblock_data`, `write_imageblock_slice_to_texture_2d.i16.v4f16`, `wg.barrier`.
- `downsample_4_frag_lph`: nur 5× `sample_texture_2d.v4f16` + `fma.v4f16`.

Zensus: **119 distintos `air.*`-Intrinsics** über die 12-Shader-Stichprobe. **Das ist eine Stichprobe, nicht der
vollständige ~16.400-Funktions-Korpus** `[open]`.

---

## 4. Minimal- vs. Volles Shader-Set

Evidenz-Anker `[repo]`: `MalumV3DMetal.m:3707-3724` — das Pi-5-Plug-in **überspringt** explizit
`glass_background*`, `TmuaBpld` (Backdrop-Blur) und `TdkfBvcm` (SDF-Shadow)-Pässe plus 32×32-Dither-LUTs und
zeichnet trotzdem einen Desktop (mit CPU-Fallback für disconnectete Pässe). Glass ist also empirisch von einem
bootenden Desktop separabel.

**Tier 0 — bootender Desktop** (Best-Effort, `[open]` bzgl. exaktem WindowServer-Verhalten):
- **SkyLight: praktisch die ganze 33er-Bibliothek** — sie ist klein und jede Familie ist minimale
  Compositing-Basis: Solid-Color-Fill (`SimpleColor*`, `ColorFill*`), texturierte Bild-Layer (`SimpleTexture*`,
  `AlphaTextureFragment`, `GroupFadeTextureFragment`), Composite-Pass (`UberComposite*`, `UberResampleLanczos*`),
  Blur-Composite (`BlurComposite*`), Shadows (`Shadow*`, `SimpleVertexShadow`), In-Place-Color-Ops (`InPlace*`),
  plus Debug/Ripple. Es gibt kein „halbes SkyLight" — das Ganze ist minimal.
- **QuartzCore:** `fixed_vert_lph_{spc,gen}` + `fixed_frag_lph_{cpf,cph}` (CoreAnimation-Compositing-Uber-Shader —
  für *jeden* Fenster-Desktop nötig), `std_vert*_lph`, Fill/Blit-Helfer (`buffer_image_blit_vert`,
  `image_rect_blit_vert`, `compute_clear` oder ein Fill-Pass), und die kleinen Familien (`simple`, `alpha`,
  `inplace`, `edr`, `resolve`, `attachment`, `read`, `apply`).

**Tier 1 — Liquid Glass / fortgeschritten (nicht zum Booten nötig):** `glass_*` (36), `variable_blur_*` (11),
`downsample_*` (19), `narrow_blur_*` (24), `compute_simd_blur_*` (7), `asg_*` (8), `sdf_*` (6),
`brim/rim/radial/conic/axial` (Gradient-Deko), `chromatic_*`, `displacement_*`, `backdrop_*`, `Vfx*`, `Kbds*`.

**Tier 2 — unklar:** `path_*` (22) + `stroke_*` (10) — Pfad-Rendering; plausibel für Cursor/Text/Vektor-UI,
`[open]` ob WindowServer diese Pipelines beim Boot baut. `tile_*` (13) — Tiling-Pass, `[open]`.

---

## 5. Compiler-Coverage-Mapping

Verifiziert gegen `malum-air2v3d/src/air_to_nir.cpp` (unbekannte AIR-Calls sind ein **Hard-Fehler**,
`"Unsupported AIR call"`, `air_to_nir.cpp:918`).

**Heute abgedeckt:** 2D/1D/3D/Cube-Sampling (+grad/lod), `read_texture_2d`, `get_width/height_texture_2d`,
`wg.barrier`, die volle Mathe-Intrinsic-Tabelle inkl. `fast_`-Präfix-Stripping (Z. 532-534), FC-Spezialisierung +
`normalize_function_constant_predicate`-Folding (`air_module.cpp:483-489`), f16 → `GLSL_TYPE_FLOAT16`-Mapping
(Z. 50), strukturierte CFG, statische Init.

**Lücken, die der Zensus findet (je ein Hard-Reject im aktuellen Stand):**

| Fehlende Intrinsic | Verwendet von | Auswirkung auf Minimal-Set |
|---|---|---|
| `air.sample_texture_1d_array.*` | SkyLight `UberCompositeFragment` (ColorCorrectionLUT) | **Blockiert Tier 0**, falls FC-Spezialisierung sie nicht per Dead-Code-Elimination entfernt — `[open]`, braucht einen Compile-Lauf |
| `air.fwidth.*` | `fixed_frag_lph_cph` (26×) | **Blockiert Tier 0** (CoreAnimation-Uber-Frag). Kleiner Fix: `nir_ddx/ddy`-Paar |
| `air.is_function_constant_defined` | `fixed_frag_lph_cph` (38×), `fixed_vert_lph_spc` (5×) | **Blockiert Tier 0**. Kleiner Fix: konstant true/false nach FC-Spezialisierung |
| `air.get_null_texture_2d/3d` | `fixed_frag_lph_cph` | **Blockiert Tier 0**. Kleiner Fix: Zero/Undefined-Textur |
| `air.get_num_mip_levels_texture_2d`, `air.get_read_sampler` | `variable_blur_*` (Tier 1) | Nur Tier 1 |
| `air.imageblock_data`, `air.write_imageblock_slice_to_texture_2d` | `compute_clear` (Kernel) | Nur wenn WindowServer beim Boot via Compute clearet; umgehbar mit Fill-Render-Pass `[open]` |
| `air.fmax3.*`, `air.atan2` (`fast_atan2`) | `fixed_frag_lph_cph`-Stichprobe | Triviale Lowerings |

**Wichtige Diskrepanz `[open]` — Verifikationslauf nötig:** `ROADMAP.md:15`, `README.md:101/144`,
`malum-air2v3d/README.md:7` und der Porting-Guide (Milestone 8) behaupten durchgehend „**33/33 (100%)**
SkyLightShaders.air64.metallib → V3D 7.1.7 QPU, 4× Occupancy, 0 Spills". Das aktuelle `air_to_nir.cpp` rejectet
aber `UberCompositeFragment`s `sample_texture_1d_array` (Hard-Fehler), und die Testsuite kompiliert **nie** das
echte metallib (nur synthetische Fixtures — `tests/test_air2v3d.cpp` kompiliert `kAir29BlurComposite`, nicht das
echte metallib). Entweder datiert der Claim vor einem Refactor, wird der 1D-Array-Pfad vor dem Lowering per
FC-Dead-Code-Elimination entfernt, oder er wurde mit anderem Code gemessen. **Aus dem aktuellen Baum nicht
reproduzierbar** — diese Notizlegt den Claim **nicht** als falsch fest, sondern markiert ihn als
verifikationsbedürftig. Ein Compile-Lauf des aktuellen `malum-air2v3d` gegen das echte
`SkyLightShaders.air64.metallib` (LLVM 23 ist auf diesem Host verfügbar) sollte den Sachveralt klären, bevor man
eine Meilenstein-Baseline darauf aufbaut.

**Was das Minimal-Set sprachlich auslöst:** VS = reines LLVM-Arithmetik + Positions-/Varying-Outputs (keine
Intrinsics); FS = 2D-Sampling (f32 *und* f16), FC-Spezialisierung mit 40+ Konstanten, Derivate, 3D-Textur-LUT-
Sampling, 1D-Array-LUT-Sampling. Das ist ein *schmales* Feature-Fenster — **keine Atomics, keine Subgroup-Ops,
kein Threadgroup-Memory, kein Bindless, keine indirekten Calls** in den gesampleten Minimal-Shadern. Die
Glass-Kette fügt **keine neuen Sprach-Features** hinzu, die `fixed_frag_lph_cph` nicht schon nutzt (f16-Math,
2D/3D-Sampling, log2) — sie ist ein *Volumen*-Problem (600–2.600 NIR-Insns, viele FC-Varianten), kein
Feature-Problem `[open: Best-Effort aus der 12-Shader-Stichprobe]`.

**ir3/A6xx-Seite:** 3D-Texturen, Textur-Arrays, natives f16 und Derivate kann ir3/a6xx alles `[oss]`; die
tatsächlich neue Arbeit laut Research-Doku ist die ir3-Backend-Verdrahtung, das Binding-/Descriptor-ABI und das
Textur-Format-Mapping — keine exotischen Sprach-Features. Die bekannte 64-Bit-Int→32-Bit-Mapping-Frage `[open]`
gilt für Adressarithmetik in allen Tiers.

---

## 6. Tooling-Limitationen

- `xcrun metal` unbrauchbar (Metal-Toolchain-Komponente fehlt) — konsistent zur Vor-Recherche bestätigt. Es wurden
  nur verwendet: eigene Python-MTLB-Parser (Repo-Code analog), `strings`-artige Regex-Scans und Homebrew
  `llvm-dis` auf extrahiertem Bitcode. **Keine Apple-Tooling aufgerufen.**
- Der 12-Shader-AIR-Zensus ist eine **Stichprobe** von ~16.400 QuartzCore- + 33 SkyLight-Funktionen; der
  Vollkorpus-Intrinsic-Satz könnte mehr Ops enthalten `[open]`.
- Welche der ~105 Pipelines WindowServer beim Boot tatsächlich baut, ist auf diesem Host **nicht verifizierbar**
  (kein Q8B/Pi-5-Run; Captures fehlen). Tier-Zuordnungen sind Best-Effort aus Repo-Evidenz + Bibliotheksinhalten.
- MPSImage `default.metallib` auf diesem Host nicht lokalisiert `[open]`.
- Keine Q8B-Hardware; alle A6xx/ir3-Aussagen sind Code-/Doku-Analysen.

---

## Minimal-Set (Scoped-Schätzung)

`[open]` — geschätzt, nicht auf Q8B gemessen:
- **SkyLight: alle 33 Funktionen** (die Bibliothek ist inhärent minimal; keine Teilmenge ist sinnvoll kleiner).
- **QuartzCore: ~10–15 Basisfunktionen** — `fixed_vert_lph_{spc,gen}`, `fixed_frag_lph_{cpf,cph}`,
  `std_vert{0,1,2}_lph`, `compute_clear` (oder Fill-Pass-Ersatz), Blit-Helfer (`buffer_image_blit_vert`,
  `image_rect_blit_vert`), plus kleine Familien (`simple/alpha/inplace/edr/resolve/attachment`).
- **Ausgeschlossen für den Boot:** die ~110 Glass-/Blur-/Downsample-/Narrow-Blur-/SDF-/ASG-Funktionen und
  Gradient-Deko-Familien (Tier 1); `path_*`/`stroke_*`/`tile_*` unklar (Tier 2).
- Netto etwa **45–50 distintos Funktionen** aus ~16.400 Einträgen / 523 distintos Namen — aber sie enthalten die
  zwei härtesten Shader des Korpus (`fixed_frag_lph_cph`: 91 distintos Intrinsics, 43 FCs;
  `UberCompositeFragment`: 1D-Array-LUT-Sampling).

## Compiler-Coverage-Auswirkung für die Offline-Meilenstein

`[open]` — Scoped-Schätzung:
1. **Die Meilenstein „33 WindowServer-Shader AIR→NIR→ir3→A6xx kompilieren" ist fast eine
   Frontend-Vollständigkeits-, keine Backend-Meilenstein.** Das Minimal-Set braucht ~7 kleine Intrinsic-Lowers in
   `air_to_nir.cpp` (`fwidth`, `is_function_constant_defined`, `get_null_texture_2d/3d`,
   `sample_texture_1d_array`, `fmax3`, `atan2`, optional `get_num_mip_levels`/`get_read_sampler`/imageblock), jeder
   ein lokalisiertes NIR-Lowering; FC-Spezialisierung und strukturierte CFG sind schon da.
2. **Erstes Action-Item:** aktuelles `malum-air2v3d` gegen das echte `SkyLightShaders.air64.metallib` auf diesem
   Host laufen lassen (LLVM 23 verfügbar), um den 33/33-Claim vs. den `sample_texture_1d_array`-Reject aufzuklären —
   die Meilenstein-Baseline hängt daran.
3. **Liquid Glass ist aufgeschobenes Volumen, keine aufgeschobenen Features:** sobald `fixed_frag_lph_cph`
   kompiliert, übt die Glass-Kette dieselbe Instruktion-Hülle bei 600–2.600 NIR-Insns pro Variante; die marginale
   Compiler-Arbeit ist FC-Varianten-Durchsatz und ir3-Registerdruck, keine neue Sprach-Coverage.
4. Das ir3/A6xx-Backend + Binding-ABI bleibt der kritische Pfad unabhängig vom Tier (laut
   `docs/research/2026-12-19-metal-air-toolchain.md` §2.2); das Minimal-Set braucht **keine** Atomics,
   Threadgroup-Memory, Subgroup-Ops oder Bindless — die können aus der Boot-Meilenstein bleiben.

---

## Offene Fragen / nächste Schritte

- `[open]` **Verifikationslauf:** aktuelles `malum-air2v3d` gegen das echte SkyLight-metallib (klärt 33/33-Claim +
  `sample_texture_1d_array`). Höchste Priorität, weil die Meilenstein-Baseline darauf sitzt.
- `[open]` Welche ~105 Pipelines baut WindowServer beim Boot? (Braucht einen Q8B/Pi-5-Run oder Captures.)
- `[open]` Wo liegt MPSImage `default.metallib` auf 27.2?
- `[open]` `path_*`/`stroke_*`/`tile_*`: zum Booten nötig oder nicht?
- `[open]` Vollkorpus-Intrinsic-Zensus über alle ~16.400 Funktionen (nicht nur 12er-Stichprobe).

---

## Addendum 2026-12-19 (nachträglich, ohne Überschreiben des Standes oben)

Der `[open]`-Verifikationslauf ist erledigt: siehe
[`2026-12-19-air2v3d-skylight-verification-run.md`](2026-12-19-air2v3d-skylight-verification-run.md).

Kurzbefund: **33/33 kompilieren fehlerfrei** `[host]` (Mesa `8deb2050a62` + LLVM 23.1.7, `q8b-port` @ `2877567`).
Die `sample_texture_1d_array`-Blockade in `UberCompositeFragment` manifestiert nicht — der Call liegt in
FC-gated Dead-Code und wird von `specialize_air_module` vor `air_to_nir` eliminiert (Möglichkeit (2) aus
§ „Wichtige Diskrepanz" bestätigt; der Claim ist aus dem aktuellen Baum reproduzierbar).

Wichtige Caveat, die den oben stehenden Stand **verschärft** statt entschärft: Die kompilierte Ausgabe ist
minimal (Ø 25,2 QPU-Insns bei Ø 15,6 KB AIR; `UberCompositeFragment` = 12-Insns-Stub
`tex → fsat → output`). „33/33 kompilieren cleanly" gilt nur für den Default-(FC-gefalteten)-Pfad; reaktivierte
FC-Varianten könnten eliminierte Calls (inkl. `sample_texture_1d_array`) wieder sichtbar machen. „0 Spills"
ist ungeprüft (CLI reportet kein `spill_size`), Semantik/GPU unverifiziert.