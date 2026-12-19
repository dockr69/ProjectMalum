# `malum-air2v3d` — Verifikationslauf: 33/33 `SkyLightShaders.air64.metallib` → V3D 7.1.7 QPU

**Datum:** 2026-12-19
**Ziel/Frage:** Reproduzierbarkeit des Claims „**33/33 (100%)** `SkyLightShaders.air64.metallib` kompilieren cleanly zu V3D 7.1.7 QPU, 4× Occupancy, 0 Spills" (`ROADMAP.md:15`, `README.md:101/144`, `malum-air2v3d/README.md:7`, Porting-Guide Milestone 8) aus dem **aktuellen** Baum — und Auflösung der in [`2026-12-19-windowserver-minimal-shader-set.md`](2026-12-19-windowserver-minimal-shader-set.md) (§ „Wichtige Diskrepanz") als `[open]` markierten Frage: `UberCompositeFragment`s `air.sample_texture_1d_array` ist ein Hard-Reject in `air_to_nir.cpp`, der 33/33-Claim aber besteht durchgehend.
**Methode:** Kompletter Toolchain-Build (Mesa broadcom/v3d-Compiler-Libs + LLVM) auf dem Host, dann `air2v3d-cli` **pro Entry-Point** gegen die echte Stock-Metallib. Read-only-MTLB-Parser (analog `extract_metallib_bitcode()`) zur Enumerierung der 33 Entry-Namen + AIR-Bitcode-Größen.
**Branch/Commit:** `q8b-port` @ `2877567`; Mesa `27.0.0-devel` @ `8deb2050a62` (blobless partial clone, `gitlab.freedesktop.org`).
**Evidenz:** `[host]` — macOS 27.2 (26B118), arm64 (M4 Max), Apple clang 21.0.0 / Homebrew LLVM 23.1.7. **Kein Board, keine GPU-Ausführung, keine semantische Verifikation.**

## Ergebnis

**33/33 Entry-Points kompilieren fehlerfrei** (Exit 0; kein `Unsupported AIR call`, kein anderer Fehler). Die Testsuite `test_air2v3d` besteht **4/4** (inkl. `fs_air29_fc`, das FC-Abhängigkeit belegt: `FC0=0 → 15 Insns`, `FC0=1 → 18 Insns`).

Die in der Vor-Notiz erwartete `sample_texture_1d_array`-Blockade manifestiert **nicht** — alle 33 Shader passieren den Allowlist-Check in `air_to_nir.cpp:823-825` ohne Hard-Reject.

### Vollständige Tabelle (AIR-Bitcode-Größe vs. kompilierte QPU-Insns)

| Entry | AIR-Bitcode (B) | QPU-Insns | QPU-Bytes | Status |
|---|---:|---:|---:|---|
| ShadowVerticalBlurRGBAFragment | 120 688 | 17 | 136 | PASS |
| ShadowVerticalBlurFragment | 113 728 | 32 | 256 | PASS |
| ShadowHorizontalBlurFragment | 113 680 | 13 | 104 | PASS |
| UberCompositeFragment | 15 904 | 12 | 96 | PASS |
| BlurComposite | 14 768 | 64 | 512 | PASS |
| UberResampleLanczosFragmentYCbCr | 13 824 | 18 | 144 | PASS |
| UberResampleLanczosFragmentBGRA | 13 408 | 13 | 104 | PASS |
| StyledDebugFillFragment | 7 648 | 14 | 112 | PASS |
| ShadowCompositeFragment | 7 120 | 9 | 72 | PASS |
| RippleFragment | 5 632 | 68 | 544 | PASS |
| SimpleTextureLightingFragment | 4 688 | 24 | 192 | PASS |
| UberCompositeVertex | 4 640 | 33 | 264 | PASS |
| InPlaceColorOrClampEDR | 4 576 | 61 | 488 | PASS |
| GroupFadeTextureFragment | 4 336 | 17 | 136 | PASS |
| SimpleTextureTintFragment | 4 336 | 18 | 144 | PASS |
| SimpleTextureEDRFragment | 4 224 | 13 | 104 | PASS |
| SimpleTextureLightingVertex | 4 128 | 40 | 320 | PASS |
| ColorFillYCbCr | 3 920 | 14 | 112 | PASS |
| ColorFillYCbCr_ChromaOnly | 3 872 | 18 | 144 | PASS |
| SimpleTextureScaleToSDRFragment | 3 872 | 19 | 152 | PASS |
| BlurCompositeVertex | 3 792 | 39 | 312 | PASS |
| SimpleGrayscale | 3 792 | 15 | 120 | PASS |
| SimpleMeshVertex | 3 744 | 40 | 320 | PASS |
| StyledDebugFillVertex | 3 728 | 39 | 312 | PASS |
| InPlaceSover | 3 696 | 19 | 152 | PASS |
| SimpleTextureFragment | 3 680 | 11 | 88 | PASS |
| SimpleVertexShadow | 3 664 | 35 | 280 | PASS |
| SimpleColorVertex | 3 664 | 34 | 272 | PASS |
| AlphaTextureFragment | 3 632 | 9 | 72 | PASS |
| SimpleTextureFragmentUV | 3 632 | 11 | 88 | PASS |
| SimpleVertex | 3 632 | 35 | 280 | PASS |
| InPlaceAlphaUnpremultiply | 3 392 | 17 | 136 | PASS |
| SimpleColorFragment | 3 136 | 9 | 72 | PASS |
| **TOTAL (33)** | **516 176** | **830** | — | **33/33 PASS** |

Ø **15 641 B** AIR-Bitcode pro Shader → Ø **25,2** kompilierte QPU-Insns.

## Auflösung der Diskrepanz

Die Vor-Notiz ließ drei Möglichkeiten offen: (1) der Claim datiert vor einem Refactor, (2) der 1D-Array-Pfad wird vor dem Lowering per FC-Dead-Code-Elimination entfernt, (3) er wurde mit anderem Code gemessen.

**Dieser Lauf bestätigt Möglichkeit (2):** Der Claim ist aus dem aktuellen Baum reproduzierbar, und die `sample_texture_1d_array`-Blockade wird **nicht** ausgelöst, weil der Aufruf in `UberCompositeFragment` (im inline-matierten `ColorCorrectionLUT`-Helfer) in FC-gated Dead-Code liegt, den `specialize_air_module` (`air_module.cpp`, FC-Prädikat-Folding ~Z. 483-489, Dead-Branch-Elimination ~Z. 564) **vor** `air_to_nir` eliminiert. Der Allowlist-Check erreicht den `sample_texture_1d_array`-Call daher nie.

**Beleg:** Der NIR-Dump von `UberCompositeFragment` zeigt nur noch `texcoord laden → 2D-Textur-Sample → fsat → Output` (**12 QPU-Insns**, 96 Bytes) — bei 15 904 B AIR-Bitcode. Der `ColorCorrectionLUT`-/1D-Array-Pfad fehlt in der kompilierten Ausgabe vollständig.

Damit ist der 33/33-Claim **wörtlich wahr und reproduzierbar** (kein veralteter Claim, kein anderer Code). Die Testsuite kompiliert allerdings weiterhin **nie** die echte Metallib (nur synthetische `.ll`-Fixtures) — dieser Lauf schließt diese Lücke empirisch nach.

## Einschränkungen (wichtig für die Einordnung)

- **Die kompilierte Ausgabe ist minimal.** Ø 25,2 Insns bei Ø 15,6 KB AIR; selbst 120 KB AIR (`ShadowVerticalBlurRGBAFragment`) werden auf 17 Insns reduziert. Das ist konsistent mit FC-Folding auf Defaults, da die CLI **keine Function Constants** liefert (CLI-Optionen: nur `--entry/--stage/--bgra/--dump-nir/--disasm/--out-bin`, kein FC-Flag).
- **Der 33/33-Pfad ist der Default-(FC-gefaltete)-Pfad,** nicht alle FC-Varianten. Würde man FCs bereitstellen (die FC-gated Code reaktivieren), könnten zuvor eliminierte Calls — etwa `sample_texture_1d_array` — wieder auftauchen und auf den Allowlist-Type stoßen. Das ist mit der aktuellen CLI **nicht überprüfbar** (kein FC-Support im CLI).
- **„0 Spills" ist in diesem Lauf nicht verifiziert.** Die CLI reportet kein `spill_size` (das Feld existiert im API-Struct `Air2V3DProgram`, wird aber nicht ausgegeben). Der Claim-Teil „0 Spills" bleibt offen.
- **Semantische Korrektheit und GPU-Ausführung sind nicht verifiziert** (nur `[host]`, kein Board, kein Render). „Kompiliert cleanly" ≠ „produziert korrektes Bild".
- Der Claim „33/33 kompilieren cleanly" ist also **wahr im Compile-Sinn**, aber **nicht** als „alle 33 Shader sind vollständig/treu über alle FC-Varianten kompiliert" zu lesen.

## Build-Workarounds (macOS-Portierbarkeits-Befunde)

Der Build funktionierte nur mit folgenden, dokumentierten Workarounds — das sind echte Portierbarkeits-Lücken im aktuellen Build (das Projekt zielt auf macOS):

**Mesa-Seite (temp, blobless clone):**
- `-Dplatforms=macos` nötig, da `auto` auf darwin zu `['x11','macos','wayland']` expandiert (`meson.build:506`) und wayland fehlt.
- Dediziertes meson-venv (PEP 668 blockiert System-`pip`): `mako` + `packaging` + `pyyaml` installiert; venv-python nach `PATH`, damit meson das venv-python (mit mako) für die Codegen-Skripte einträgt (Homebrew-`python3.14` hatte kein mako; Python 3.14 kennt kein `distutils` mehr → `packaging` nötig).
- `libbroadcom_v3d.a`: Die DRM-Submit-/Util-Units (`v3d_util.c`, `v3d_submit_util.c`, `v3d_device_info.c`, `clif_dump.c`) brauchen `libdrm`/`xf86drm.h`, das auf macOS fehlt. Der Offline-Compiler braucht daraus **nur** die `V3D_DBG`-Symbole `v3d_mesa_debug` + `v3d_debug_flag_for_shader_stage` aus `v3d_debug.c` (libdrm-frei). Archiv therefore auf `v3d_debug.c` reduziert. (Nebenbefund: `link_whole : v3d_libs + per_version_libs` mergt Compiler-Objekte ins Archiv; ld64 dedupliziert beim Link.)

**`malum-air2v3d`-Seite (Repo-CMakeLists/Build-Skript):**
- `-Wl,--start-group`/`--end-group` in `target_link_libraries` ist **GNU-ld-only**; Apple ld64 (27200) lehnt es ab (`ld: unknown options`). Auf macOS entfernt (die 10 Archive haben keine zirkulären Abhängigkeiten, Left-to-right reicht).
- `build_air2v3d.sh` nutzt `nproc` (existiert auf macOS nicht) → manuelles `cmake`+`ninja -j14`.
- `-lzstd`: der Homebrew-Zstd-Pfad ist nicht in ld64s Standardsuchpfad → `-L$(brew --prefix zstd)/lib` nötig.

**Einordnung:** Diese Lücken wurden für den Verifikationslauf in einer **Temp-Kopie** von `malum-air2v3d` behoben (C++-Quellen byte-identisch, `diff -rq` bestätigt); das Repo wurde **nicht** verändert. Für einen reproduzierbaren macOS-Build sollten die Fixes (conditionelle Group-Flags, `nproc`-Ersatz, zstd-Pfad, libdrm-freier `libbroadcom_v3d`-Pfad) **separat und explizit** ins Repo.

## Offene Fragen

- `[done]` **FC-Varianten-Lauf:** erledigt — siehe Addendum unten. FC-Harness über die C-API gebaut (die CLI hat kein FC-Flag). Befund: `enable_cc`-Reaktivierung hard-rejectet in 4 Funktionen sauber (`sample_texture_1d_array`); `enable_pcc` (FC7 von `UberCompositeFragment`) **crasht** (SIGABRT, NIR-Validate-Assert — Robustheits-Defekt). 12/14 FC-Zweige von `UberCompositeFragment` kompilieren bei Reaktivierung clean.
- `[open]` **„0 Spills"-Verifikation:** `spill_size` aus `Air2V3DProgram` reporten (CLI-Erweiterung) oder per Test assertsen.
- `[open]` **Semantik/GPU:** Korrektheit der kompilierten Shader (Render-Vergleich) braucht Board oder V3D-Simulator — beides hier nicht verfügbar.
- `[repo]` **macOS-Portierbarkeits-Fixes** in `malum-air2v3d/CMakeLists.txt` + `build_air2v3d.sh` übernehmen (separater Schritt, s. oben).

## Reproduktion (Methode, ohne Repo-Änderung)

1. Mesa `27.0.0-devel` @ `8deb2050a62` (blobless clone), Sparse-Checkout auf `src` erweitert; `meson setup build -Dplatforms=macos -Dgallium-drivers=v3d -Dvulkan-drivers= -Dglx=disabled -Degl=disabled -Dgbm=disabled -Dglvnd=disabled -Dbuild-tests=false` im meson-venv (mako/packaging/pyyaml, venv-python im PATH).
2. Die für `malum-air2v3d` nötigen Archive via `ninja` (10 Archive; `libbroadcom_v3d.a` auf `v3d_debug.c` reduziert).
3. `malum-air2v3d` in Temp-Kopie (CMakeLists-Fixes s. oben), `cmake -G Ninja` + `ninja -j14` mit `llvm-config` (Homebrew LLVM 23.1.7) im PATH und `-L$(brew --prefix zstd)/lib`.
4. 33 Entry-Namen + AIR-Größen per read-only MTLB-Parser aus `/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/SkyLightShaders.air64.metallib` (571 552 B, `count=33`, Producer `metalfe-32023.922.4`, Triple `air64_v29-apple-macosx27.2.0`).
5. `air2v3d-cli <metallib> --entry <name>` pro Entry; Exit-Code + Ausgabe + NIR/Disasm pro Shader aufgezeichnet.

*Artefakte (Temp, regenerierbar): `results.tsv` (Status/Entry/Ergebniszeile), `ubercomposite_dump.txt` (NIR+Disasm), `skylight_sizes.tsv` (AIR-Größen), Harness `verify_skylight.sh` + `list_metallib.py`.*

---

## Addendum 2026-12-19 (nachträglich): FC-Varianten-Sweep + Metallib-Struktur-Karte

Zwei host-only-Agenten haben den `[open]`-Punkt „FC-Varianten-Lauf" erledigt: (a) einen FC-Harness
über die C-API gebaut (die CLI hat kein FC-Flag; `Air2V3DFunctionConstant` +
`function_constant_count`), (b) die FC-Struktur aller 33 Entry-Points gemappt (jeweils
AIR-Bitcode-Slice extrahiert, mit `llvm-dis` disassembliert, alle `air.*`-Calls gegen die
`air_to_nir.cpp`-Allowlist klassifiziert). Artefakte in der Temp-Umgebung (`fc-verify/`,
`fc-structure/`), Repo unverändert. **Evidenz `[host]`, kein Board.**

### Korrektur: FC0 ist nicht der 1D-Array-Sampler

FC0 ist `enable_bright`, nicht der Sampler. Die `air.sample_texture_1d_array.v4f32`-Calls liegen im
inline-matierten `ColorCorrectionLUT`-Helfer und hinter **`enable_cc`** gated.

### Struktur des gesamten Metallib

- **Genau ein verweigerter Intrinsic** im ganzen Metallib: `air.sample_texture_1d_array.v4f32`
  (6 Call-Sites, alle im `ColorCorrectionLUT`-Helfer). Alles andere ist allowlisted.
- **23/33 Funktionen haben keine FCs**; 10 haben welche (Blur-Familie: Radius-/Rim-FCs; Debug-Fill: 6;
  UberComposite-Familie: gemeinsamer Namespace). Alle FCs sind i8-Booleans.
- Nur **4 Funktionen** referenzieren den verweigerten Intrinsic, alle hinter `enable_cc` gated:

| Funktion | FC-Gate | Reaktivierung |
|---|---|---|
| `UberCompositeFragment` | FC **6** (`enable_cc`) | `UNSUPPORTED_IR: sample_texture_1d_array` (sauber) |
| `BlurComposite` | FC **5** (`enable_cc`) | dito |
| `UberResampleLanczosFragmentBGRA` | FC **6** (`enable_cc`) | dito |
| `UberResampleLanczosFragmentYCbCr` | FC **6** (`enable_cc`) | dito |

### FC-Sweep `UberCompositeFragment` (jeweils einzelner FC = 1)

12/14 FC-Zweige kompilieren bei Reaktivierung clean. Ausnahmen:
- **FC6 (`enable_cc`) = 1 → sauberer Hard-Reject** (`UNSUPPORTED_IR`, `air_to_nir.cpp:918`). Der
  Default-Pfad verbirgt den echten 33/33-Gap per FC-Faltung.
- **FC7 (`enable_pcc`) = 1 → SIGABRT-Crash** (Exit 134), **kein** sauberer Fehler. Mesas
  `nir_validate_shader` assertet auf `f2f32` mit ungültiger Source-Bitgröße
  (`nir_validate.c:328`: `src_bit_size == 16 || 32 || 64`); der Übersetzer emittiert ein `f2f32` aus
  einer nicht-16/32/64-Bit-Quelle im `ColorCorrectionParametric`-Pfad. Das verletzt den Vertrag
  „reale Fehler propagieren / nie auf malformed Input asserten" — **Robustheits-Defekt, separat zu beheben.**

### Fazit

Der 33/33-Claim (Default-Optionen) bleibt **wahr**, hängt aber real daran, dass die FC-Faltung den
`enable_cc`-Pfad (mit `sample_texture_1d_array`) eliminiert. Reaktiviert man `enable_cc` in den
4 Funktionen, hard-rejectet der Compiler sauber. Zusätzlich crashed `enable_pcc` (FC7) — ein
Robustheits-Defekt jenseits des Allowlist-Gaps. „33/33 cleanly" darf nicht als „alle FC-Varianten
aller 33 Shader kompilieren" gelesen werden.

### Nebenbefunde

- Die echte AIR nutzt die Section `"air.fc_initializer"`, während `specialize_air_module`
  `"air.fc_init"` prüft — es funktioniert nur über den name-basierten `parse_fc_index()`-Fallback.
- Metallib-Bitcode-Slices tragen einen 20-Byte-Wrapper-Header (`DE C0 17 0B`), den LLVM 23s
  `parseBitcodeFile` direkt akzeptiert.
- Empfohlene Regressions-Fixtures (die einzigen 4 Kombinationen, die den Hard-Reject reaktivieren):
  `(UberCompositeFragment,6,1)`, `(BlurComposite,5,1)`, `(UberResampleLanczosFragmentBGRA,6,1)`,
  `(UberResampleLanczosFragmentYCbCr,6,1)` — erfordern die C-API oder ein neues CLI-Flag.
