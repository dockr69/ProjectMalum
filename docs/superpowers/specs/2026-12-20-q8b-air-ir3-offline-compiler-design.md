# AIR → NIR → ir3 offline compiler for the A690 (design)

Status: Tasks 1 and 2 done and the coverage run complete (host only, 2026-12-20,
`docs/research/2026-12-20-air2ir3-skylight-run.md`); Task 3 open. The user delegated the design decisions ("mach wie du willst"); the calls below
are mine and are marked as such. Host-only work: nothing here is proven on an A690 until the GPU path runs
on the board (G-User in the GPU port plan).

## Why

Stock WindowServer needs its Metal shaders on the A690. The shaders are AIR 2.9 (LLVM bitcode in
`.metallib`), and `malum-air2v3d` already translates AIR into Mesa NIR for the Pi 5's V3D. Mesa's `ir3` is
the only serious NIR → Adreno A6xx compiler (MIT, FD690 in its device table;
`docs/research/2026-12-19-nir-a6xx-backend.md`). The first milestone is offline: compile the 33 SkyLight
specializations ahead of time, so ir3 and the later PM4 emission can be validated without a runtime
compiler (research §3.4 option c).

## Goals

1. `air2ir3`: a host tool that compiles one `.metallib` entry point (with function constants) to A690 ISA
   through the existing AIR frontend and Mesa's ir3, and writes the binary plus everything a command-stream
   emitter needs to run it (register footprint, const layout, bindings, IO locations).
2. All 33 SkyLight specializations compile, or fail with an explicit `UNSUPPORTED_IR` that names the
   construct. No silent fallbacks, no fake output.
3. One pinned Mesa commit for both backends (V3D and ir3): NIR's ABI is not stable.

## Non-goals

Runtime compiler daemon, PM4 draw/dispatch emission, VS/FS linkage (`ir3_link_shaders` runs at pipeline
emit time, P3), geometry/tessellation, bindless descriptors, binning-pass variants, a shader cache, and
anything in the kernel. 64-bit integers keep the frontend's current 32-bit mapping (known limitation).

Anti-goal: captured WindowServer GPU binaries used as a "compiler". The output must come from AIR.

## Approaches

| | What | Trade-off |
|---|---|---|
| **A (chosen)** | Second backend in `malum-air2v3d`: `ir3_backend.{hpp,cpp}` next to `v3d_backend.cpp`, own CLI `air2ir3`, CMake option `AIR2V3D_WITH_IR3` | Reuses the frontend unchanged and keeps one Mesa pin; the V3D path stays byte-identical when the option is off |
| B | Fork the frontend into a new `malum-air2ir3` project | Two copies of 1,500 lines of AIR translation drift apart; rejected |
| C | AIR → SPIR-V → Turnip's own `tu_shader` path | Needs Vulkan descriptor semantics and a SPIR-V producer that does not exist; Chlorophyll's successor dropped AIR entirely; rejected |

The public C ABI (`air2v3d.h`, version 1) stays unchanged. The ir3 side gets an internal C++ API plus the
CLI for now. A C ABI follows when the runtime daemon needs one (P3). Decision: mine.

## Design

**Mesa build.** `malum-air2v3d/build_mesa_pin.sh` clones Mesa (partial clone) at the pinned commit
`8deb2050a62` (the tree the backend research inspected; mine) into `$MESA_SRC_DIR` (default
`~/Downloads/mesa-pin`). It then builds natively on the macOS host with Meson, only the static targets:

- `libnir`, `libcompiler`, `libmesa_util` plus blake3 and c11
- `libfreedreno_common`, `libfreedreno_ir3`, `libir3encode`, `libir3decode` (isaspec)
- the Broadcom compiler libraries the V3D backend links today

No Gallium, no Vulkan, no libdrm. The pin lives in one place, and CMake checks it
(`git -C $MESA_SRC_DIR rev-parse HEAD`).

**Compiler setup.** The device is `fd_dev_id{.gpu_id = 690, .chip_id = 0xffff06090000}` →
`fd_dev_info_raw()`. Then `ir3_compiler_create(nullptr, &id, info, &opts)` with `disable_cache = true`.
The `fd_device` is stored but never used in the compiler (research §3.2).

**Pipeline per entry point.**

1. `translate_air_to_nir(entry, opts, ir3_get_compiler_options(compiler), nir)`: the existing frontend,
   unchanged.
2. The same NIR cleanup `v3d_backend.cpp` runs before its backend (vars → SSA, function inlining,
   constant folding).
3. Malum's IO lowering, written for Metal and modelled on Gallium's `ir3_descriptor.c` (MIT):
   - Metal constant buffer N → UBO block N.
   - Device buffer N → SSBO N.
   - `texture2d` N → texture slot N. Sampler N → sampler slot N. Both use the non-bindless a6xx
     texture/sampler state.
   - Stage-in → `VERT_ATTRIB_GENERIC0 + location`. Render target N → `FRAG_RESULT_DATA0 + N`.

   Each mapping goes into the binding table. A Metal construct with no mapping returns `UNSUPPORTED_IR`.
4. `ir3_finalize_nir` → `ir3_shader_from_nir` → `ir3_shader_variant(shader, key = {}, false, debug)`, with
   one variant per stage and no binning variant.
5. Collect the outputs:
   - `variant->bin` (`info.size` bytes).
   - The register footprint: `info.max_reg`, `info.max_half_reg`, `branchstack`, `instrlen`, `constlen`,
     `info.double_threadsize`, `mergedregs`.
   - The const layout: `const_state` offsets for UBO ranges, immediates and driver params, plus the
     immediate values.
   - `constant_data`.
   - IO locations: VS outputs with their slots, FS inputs.
   - The binding table.

**Output.** Per entry point: `<name>.<stage>.ir3` and `<name>.<stage>.json`. The `.ir3` file is ir3's
upload unit: the code, padded to at least 4 `nop`s after `end` and to a multiple of 16 instructions, then the
NIR constant data at `constant_data_offset` if there is any. The JSON has `"format": 1`, the Mesa pin, the
device `FD690`, the fields above, `constant_data_offset` and ir3's statistics (instruction count, `nops`,
`sstall`/`ss`/`sy` counts, `max_reg`). As built, the JSON carries no hash: the tests compare files
directly. A disassembly
`<name>.<stage>.dis` comes from ir3's own disassembler. JSON is easy to check in tests and easy for the
later PM4 emitter to read. Decision: mine.

## Evidence (all `[host]`)

1. **Coverage gate:** all 33 SkyLight specializations (the list from
   `docs/research/2026-12-19-air2v3d-skylight-verification-run.md`) compile. A table of per-shader
   statistics is committed as a research note.
2. **Decode gate:** ir3's disassembler decodes every binary without an invalid opcode, and the decoded
   instruction count matches `instrlen`.
3. **Determinism:** two compiles give identical bytes.
4. **Golden tests:** small hand-built AIR modules (constant colour, UBO read, SSBO write in compute,
   `sample_texture_2d`) produce the expected instruction classes in the disassembly (`sam`, `ldc`/`ldg`,
   `stib`/`stg`, `end`) and the expected binding table.
5. **Frontend unchanged:** the V3D build with `AIR2V3D_WITH_IR3=OFF` produces byte-identical output for
   the 33 shaders before and after.

Functional correctness (does the A690 compute the right pixels?) is **not** provable on the host. It needs
the P2/P3 command path on the board. The notes and the HANDOFF say this outright.

## Risks

- **Mesa's freedreno libraries on a macOS host.** Upstream builds Gallium on macOS since `8deb2050a62`, but
  the ir3 targets are `build_by_default: false`. Task 1 is a build spike before any backend code.
- **ir3 expects GL/Vulkan IO intrinsics.** The lowering in step 3 is the main work. Texture state for
  non-bindless a6xx is the open design point from the research (§5.3). Starting with the Gallium mapping
  keeps it small.
- **Chlorophyll** (archived AIR → ir3 attempt on A630): read its README and history for why it stopped
  before Task 3.

## Tasks

1. **Done.** Pin and build Mesa (`build_mesa_pin.sh`); the V3D backend builds and links against it, and its
   33-shader run is byte-identical.
2. **Done.** `ir3_backend` plus the `air2ir3` CLI: compiler creation for FD690, JSON and disassembly output,
   `tests/test_air2ir3.py` (coverage, decode, determinism). The frontend's explicit `load_ubo`/`load_ssbo`/
   `tex` indices needed no extra IO lowering for the 33 SkyLight shaders: the variables go through ir3's own
   `ir3_nir_lower_io_vars_to_temporaries` and `ir3_nir_lower_io`.
3. **Open.** Function-constant input on the CLI, golden tests from hand-built AIR (constant colour, UBO read,
   SSBO write in compute, `sample_texture_2d`), and a compute shader (SkyLight has none).
4. **Done.** The 33-shader coverage run and the statistics note; HANDOFF.
