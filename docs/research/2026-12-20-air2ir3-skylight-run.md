# air2ir3: 33/33 SkyLight shaders → Adreno A690 (FD690) through Mesa ir3

**Date:** 2026-12-20 · **Evidence:** `[host]` only (macOS 27.2, arm64). No board, no GPU run, no check of what
the shaders compute.
**Tool:** `air2ir3` (`malum-air2v3d`, `-DAIR2V3D_WITH_IR3=ON`), Mesa `8deb2050a62` built by
`malum-air2v3d/build_mesa_pin.sh`. Design: `docs/superpowers/specs/2026-12-20-q8b-air-ir3-offline-compiler-design.md`.
**Input:** `/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/SkyLightShaders.air64.metallib`
(571 552 B, 33 functions).

## Result

| Gate (design §Evidence) | Result |
|---|---|
| 1 Coverage | **33/33** entry points compile for FD690 (`gpu_id` 690, `chip_id 0xffff06090000`) |
| 2 Decode | Mesa's standalone `ir3-disasm -c 0x06090000` decodes every instruction slot of all 33 binaries, with no invalid opcode and no decoder error |
| 3 Determinism | two compiles: identical `.ir3` and `.json` for all 33 |
| 4 Golden tests | not done yet (Task 3, needs hand-built AIR fixtures) |
| 5 V3D unchanged | with `AIR2V3D_WITH_IR3=OFF`, all 33 V3D binaries are byte-identical to the baseline built before the change |

`tests/test_air2ir3.py` repeats gates 1 to 3 when `AIR2IR3_BIN` (and `IR3_DISASM` for gate 2) are set; without them
it is skipped.

## Caveats

- **Function constants:** like the V3D run, the CLI compiles with the module's default function constants.
  `UberCompositeFragment` with 3 instructions and `UberResampleLanczosFragmentBGRA` with 5 are the default branches.
  WindowServer specializes them at run time. A function-constant option is Task 3.
- **Binary layout:** `.ir3` is ir3's upload unit. ir3 pads the code to `max(instrlen·16, count + 4)` instructions,
  rounded up to 16, so there are at least 4 `nop`s after `end`. It appends NIR constant data at
  `constant_data_offset` when there is any; there is none in these 33. An early version of the decode check counted
  the padding against `instrlen` and failed; the test now checks the window and decodes only the code part.
- **Preamble:** 6 shaders use an ir3 preamble (`shps`/`getone`/`stc`): it computes uniform-only values once per draw
  into const registers. The command-stream emitter has to enable it (`SP_*_CNTL` preamble fields, as Turnip does).
- **Bindings:** the frontend's binding table (Metal index → slot) is carried into the JSON unchanged. ir3
  consumes the slots as non-bindless UBO, SSBO, texture and sampler indices. Whether this matches the A6xx state
  layout the PM4 emitter will use is open (research §5.3).
- Register pressure is tiny (highest `max_reg` 3, 16 waves): these are 2D compositing shaders.

## Function constants of `UberCompositeFragment` (both backends, `--fc N=true`, one at a time)

All 14 branches compile with V3D and ir3. FC 6 (`enable_cc`) needed `air.sample_texture_1d_array` (three per-channel
LUT lookups, layers 0-2), which the frontend now emits as an array sample with the integer layer as the last float
coordinate (2D arrays the same way); ir3 samples it as a 2D array at `(u, 0.5, layer + 0.5)`
(`tests/test_air2ir3_golden.py`). FC 7 (`enable_pcc`) used to crash:

- 3cd74a7 fixed reading `air.convert` kinds by substring.
- ir3's NIR validation then found a second fault the V3D path had let through: `u2f32` on a 1-bit boolean.
  `uitofp`/`sitofp`/`zext`/`sext` and `air.convert` from `i1` now use `b2f`/`b2i`, with a negation for the signed
  forms, decided in `air_convert.hpp` (host-tested).
- FC 7 now compiles to 104 V3D and 137 ir3 instructions. The 33 default binaries of both backends are
  byte-identical before and after the fix.

## Per shader

| Entry | Stage | Instrs (rpt unrolled) | Code slots | max_reg | constlen (vec4) | Preamble | nops | Const data (B) | Bindings | Notable ops |
|---|---|---|---|---|---|---|---|---|---|---|
| AlphaTextureFragment | fs | 5 | 16 | 1 | 0 | 0 | 0 | 0 | 4 | sam |
| BlurComposite | fs | 51 | 34 | 3 | 12 | 9 | 27 | 0 | 14 | kill, ldc, sam, shps, stc |
| BlurCompositeVertex | vs | 9 | 16 | 3 | 8 | 0 | 0 | 0 | 7 |  |
| ColorFillYCbCr | fs | 14 | 17 | 2 | 4 | 0 | 1 | 0 | 4 |  |
| ColorFillYCbCr_ChromaOnly | fs | 11 | 16 | 1 | 4 | 0 | 1 | 0 | 3 |  |
| GroupFadeTextureFragment | fs | 9 | 16 | 2 | 4 | 0 | 0 | 0 | 5 | sam |
| InPlaceAlphaUnpremultiply | fs | 16 | 16 | 1 | 4 | 0 | 6 | 0 | 3 |  |
| InPlaceColorOrClampEDR | fs | 89 | 48 | 3 | 8 | 0 | 44 | 0 | 4 | br, jump, ldc |
| InPlaceSover | fs | 9 | 16 | 2 | 8 | 6 | 0 | 0 | 4 | shps, stc |
| RippleFragment | fs | 109 | 64 | 3 | 12 | 6 | 56 | 0 | 6 | sam, shps, stc |
| ShadowCompositeFragment | fs | 5 | 16 | 1 | 0 | 0 | 0 | 0 | 7 | sam |
| ShadowHorizontalBlurFragment | fs | 5 | 16 | 1 | 4 | 0 | 0 | 0 | 7 | sam |
| ShadowVerticalBlurFragment | fs | 55 | 33 | 2 | 12 | 6 | 37 | 0 | 7 | ldc, sam, shps, stc |
| ShadowVerticalBlurRGBAFragment | fs | 22 | 32 | 3 | 12 | 6 | 10 | 0 | 7 | sam, shps, stc |
| SimpleColorFragment | fs | 5 | 16 | 1 | 0 | 0 | 0 | 0 | 2 |  |
| SimpleColorVertex | vs | 9 | 16 | 3 | 8 | 0 | 0 | 0 | 5 |  |
| SimpleGrayscale | fs | 12 | 16 | 1 | 4 | 0 | 5 | 0 | 4 | sam |
| SimpleMeshVertex | vs | 9 | 16 | 3 | 8 | 0 | 0 | 0 | 7 |  |
| SimpleTextureEDRFragment | fs | 5 | 16 | 1 | 4 | 0 | 0 | 0 | 5 | sam |
| SimpleTextureFragment | fs | 2 | 16 | 1 | 0 | 0 | 0 | 0 | 4 | sam |
| SimpleTextureFragmentUV | fs | 2 | 16 | 0 | 0 | 0 | 0 | 0 | 4 | sam |
| SimpleTextureLightingFragment | fs | 24 | 16 | 2 | 8 | 0 | 10 | 0 | 6 | sam |
| SimpleTextureLightingVertex | vs | 12 | 32 | 3 | 16 | 16 | 0 | 0 | 6 | shps, stc |
| SimpleTextureScaleToSDRFragment | fs | 18 | 16 | 1 | 0 | 0 | 9 | 0 | 4 | sam |
| SimpleTextureTintFragment | fs | 9 | 16 | 2 | 4 | 0 | 0 | 0 | 5 | sam |
| SimpleVertex | vs | 9 | 16 | 2 | 8 | 0 | 0 | 0 | 5 |  |
| SimpleVertexShadow | vs | 9 | 16 | 2 | 8 | 0 | 0 | 0 | 5 |  |
| StyledDebugFillFragment | fs | 8 | 16 | 2 | 4 | 0 | 0 | 0 | 4 |  |
| StyledDebugFillVertex | vs | 9 | 16 | 3 | 8 | 0 | 0 | 0 | 6 |  |
| UberCompositeFragment | fs | 3 | 16 | 1 | 0 | 0 | 0 | 0 | 11 | sam |
| UberCompositeVertex | vs | 11 | 16 | 3 | 8 | 0 | 0 | 0 | 6 |  |
| UberResampleLanczosFragmentBGRA | fs | 5 | 16 | 1 | 4 | 0 | 0 | 0 | 8 | sam |
| UberResampleLanczosFragmentYCbCr | fs | 15 | 18 | 2 | 8 | 0 | 1 | 0 | 10 | sam |

Sum of instructions: 585; highest max_reg: 3; highest constlen: 16; shaders with a preamble: 6; with constant data: 0.
