# Metal plug-in: where it depends on the V3D, and which A690 back end to use

Tasks D1, D2 and the first step of D3 of `docs/superpowers/plans/2026-12-22-q8b-gpu-metal-tasks.md`. The map (D1) and
its line numbers show `q8b-next` at a9b0394, before the cut. All of it was read or run on the host; no A690 has
executed anything.

## Short answer

- The plug-in has three ways to the GPU. Two have an interface above the hardware (`mfcs.h`, `mfws.h`); the third,
  `renderer/`, writes V3D packets directly.
- **Cut at `mfcs.h` and `mfws.h`, not at `v3d/mfv3d.h`.** `mfv3d.h` looks like the boundary, but its jobs, tilings and
  program data are the V3D's.
- **Back end: Turnip, linked in and fed with NIR.** The existing AIR translator works for it unchanged, and it yields
  the same shader size as ir3 alone in the four kernels tried.

## D1: the map

| Part | Lines | Role | A690 |
|---|---|---|---|
| `malum-air2v3d/runtime/air2nir.c`, `air2nir_passes.cpp`, `air_stitch.c` | 6,900 | AIR to NIR, function reflection | **keep** |
| `malum-air2v3d/runtime/mfcs.c`, `mfcs/*.inc` | 10,600 | application compute and render passes behind `mfcs.h` | **replace** below `mfcs.h` |
| `malum-metal/compositor/mfws.*` | 6,600 with glue | WindowServer's compositor behind `mfws.h` | **replace** below `mfws.h`, reuse its shader builders |
| `malum-metal/v3d/` | 8,000 | V3D back end: jobs, shaders, buffers, IOKit | **not used** on the A690 |
| `malum-metal/renderer/`, `shaders/` | 1,100 + shaders | older direct V3D renderer | **not used**; its callers need another path |
| `malum-metal/plugin/*.inc` | 18,600 | Metal objects and encoders | **keep**, abstract the places below |

### V3D details above `mfv3d.h`

Line numbers count code only, without comments.

| Detail | Where | Mark |
|---|---|---|
| Shader compiler options | `mf_nir_options`, the only V3D function `air2nir.c` calls | abstract |
| Framebuffer fetch as a tile buffer read | `air2nir.c` 1001; `render_variants.inc` 147, 153, 192; `mfws.c` 1564-1590 | abstract: on Vulkan an input attachment |
| Imageblock size, tile functions as memory access | `air2nir.h` `MF_AIR_IB_PARAM_*`, `MF_AIR_TILE_*` | keep, works on any GPU |
| UIF and raster tilings | `texture_memory.inc` 138; `render_jobs.inc` 68, 378, 803; `render_draw.inc` 167; `shadow_cache.inc` 117, 266, 285, 361; `mfws.c` 123, 4132-4144 | replace |
| TFU copies | `shadow_cache.inc` from 229; `mfws.c` 4140-4145; `blit_encoder.inc` 127, 239; `command_buffer.inc` 1221 | replace with copy commands |
| Control lists, queue numbers | `state.inc` 59-66; `render_jobs.inc` 726, 816; `mfws.c` 2573, 4497; and in the headers `mfcs.h` 562, `mfws.h` 370 | replace; the two header places are done (D3) |
| Program data (threads, spill, QPU count) | `render_variants.inc` 87, 334-403; `compute_dispatch.inc` 257; `mfws.c` 2382, 2528 | replace |
| Workgroup limit `V3D_MAX_WG` and splitting | `compute_pipelines.inc` 341, 345; `coarsen.inc`; `compute_dispatch.inc` 202-300 | not needed, but the limit reported to applications must be the A690's |
| 32-bit GPU addresses | `render_jobs.inc`, `render_draw.inc`, `app_encoder.inc`, `compute_dispatch.inc`, `mfws.c`, texture and buffer objects | abstract. Our A690 address space starts at 4 GB (`gpu_a690_vm.hpp`), so no address fits in 32 bits |

### Kernel calls the plug-in makes itself

Creating, syncing and importing buffers, blits, display swaps and surface registration go straight to the V3D user
client: `buffers.inc` 36-313, `textures.inc` 33-382, `surfaces.inc` 461-472, `blit_encoder.inc` 108-239,
`command_buffer.inc` 534-1048, `desktop_encoder.inc` 1748, 2480, `desktop_air.inc` 709, `compute_encoder.inc` 46, 70,
`device.inc` 146, 729, `objects.inc` 356, `runtime.inc` 65-70. **Abstract** each one. The A690 user client had six calls
(parameter, new, info, close, submit, wait) and now also imports surfaces; everything about the display is missing.
That is task D8. In the plug-in they now sit behind `plugin/gpu_device.h` (D3).

### Callers of the direct renderer

`desktop_encoder.inc` 2156-2328 (quads, meshes), `compute_encoder.inc` 642 (two fixed kernels), `command_buffer.inc` 275,
`surfaces.inc` 316, 542, `device.inc` 134-140 and 1874, `desktop_gpu.h` 98-106. On the A690 `gDev.hwCtx` must stay
uninitialised, and these places must take the `mfws`/`mfcs` path or the CPU.

## D2: the experiment

`malum-vk/turnip/build_air_probe.sh` builds one program with the plug-in's AIR translator, ir3 and Turnip, all from the
**plug-in's Mesa 26.3.2**. It takes the four kernels embedded in the plug-in from AIR to NIR and compiles each one twice.
Turnip gets the NIR directly (`VkPipelineShaderStageNirCreateInfoMESA`), so no SPIR-V step is needed.

| Kernel | ir3 alone | Turnip |
|---|---|---|
| `pectin_fill_buffer` | 72 instructions | 72, dispatched on the fake GPU |
| `pectin_copy_bytes` | 286 | 286, dispatched on the fake GPU |
| `pectin_generate_mip` (textures) | 38 | 38, pipeline only |
| `pectin_generate_mip3d` (textures) | 47 | 47, pipeline only |

The fake GPU completes submissions without executing them. The experiment shows that the parts fit together, not that
an A690 computes the right values.

| | ir3 plus our own PM4 | Turnip linked in |
|---|---|---|
| Size, stripped, with LLVM and the translator | 23.5 MB | 28.0 MB |
| Extra code between NIR and Turnip | - | about 50 lines that turn Metal slots into descriptors |
| Compute dispatch | `gpu_a690_cs` exists, one fixed layout | done |
| Draw state, GMEM, blits, resolves, UBWC, MSAA, queries | all ours to write; `gpu_a690_draw` covers one fixed draw | done |
| Kernel interface | the user client | the same one, through `malum-vk/` |
| Extra Mesa patches for macOS | none | 0001 applies unchanged; 0002 adds one `#ifndef` |

**Decision: Turnip.** 4.5 MB buys the whole draw and memory side, which would otherwise be the largest part of the work.
Our own PM4 code stays for what it is good at: first contact on the board and tests of the kernel side.

### What the experiment does not answer

1. **Graphics.** Only compute kernels were tried. Vertex and fragment functions need varyings, attributes and
   framebuffer fetch mapped to Vulkan.
2. **arm64e.** The probe is arm64. The plug-in is built as arm64 and arm64e; the second one is untested with Turnip.
3. **Both GPUs in one bundle.** Both use the same Mesa version now, but whether one binary can hold V3D and Turnip or
   the Q8B gets its own bundle is open. A separate bundle keeps the Pi 5 output untouched.
4. **IOSurfaces** as Vulkan memory: the kernel has the import call now; the way through `malum-vk` into Turnip is missing.

## D3: the interface

A back end implements the functions of three headers. The V3D is the only one so far.

| Header | What it covers | State |
|---|---|---|
| `malum-air2v3d/runtime/mfcs.h` | compute and render passes of applications and of QuartzCore's AIR | compiles alone, names no V3D type |
| `malum-metal/compositor/mfws.h` | WindowServer's compositor | the same |
| `malum-metal/plugin/gpu_device.h` | buffers, surface import, linear copies, scanout, two queue switches | the only file in `plugin/` with kernel requests |

- **Opaque types.** `struct mf_gpu_pass` (a recorded pass, for `mfws_fold`) and `struct mf_gpu_submit` (a job about to be
  queued, for `mfws_wait_queued`) replace `mf_job` and `mf_submit_cl`. The plug-in only hands them on. `v3d/mfv3d.h` has
  the four functions that convert them. `mfcs_init_backend`, used by tests only, moved there as well.
- **Device layer.** Inlined functions, one request each. They read their words from the caller's variables, and two are
  macros. That is less pretty than passing values, but passing values changed the generated code; this way the bundle
  is byte-identical to the one before. `malum_probe_gpu`, `malum_refresh_display` and `malum_display_plane` belong
  to the layer too and stay in their headers.
- **Checks.** `tests/test_metal_backend_interface.py` compiles both headers alone (C and C++), and rejects V3D types in
  them and kernel requests in `plugin/*.inc`. `tests/graphics/test_gpu_device.c` checks selector and arguments of each
  request.

### What remains before a second back end fits

1. **GPU addresses are 32 bits wide**, and an A690 address never fits. Not widened: the plug-in stores and adds them as
   `uint32_t`, so wider fields in the headers alone would hide the truncation instead of removing it. It has to change
   in one step, and that step changes the Pi 5 binary:
   - `mfcs.h`: `va` in `mfcs_buffer`, `mfcs_texture` and `mfrp_attachment`, `resolve_va` in `mfrp_attachment`, the `va`
     argument of `mfrp_ws_lookup`; `mfws.h`: `va` in `mfws_surface`
   - `gpu_device.h`: `va` of `rv_gpu_import_surface`, `src` and `dst` of a copy (`rv_gpu_bo_create` and the scanout
     calls already answer in 64 bits)
   - plug-in objects: `_gpuVa`, `_mirVa`, `_csMirVa`, `_uifGpuVa` (`objects.inc`), the `(uint32_t)` casts of `out3[1]`
     and `out[1]`, the functions that return an address (`malum_tex_ensure_gpu_va`, `rv_tex_reback`, `rv_buf_gpu`,
     `-gpuVa`), `gDisplay.gpuVa` with its `UINT32_MAX` checks, `MalumTfuImage` and `MalumTfuCopy` (`transfer.h`)
2. **The V3D's memory layouts show through `mfcs.h`:** 4x textures (`MFCS_TEX_2D_MS`, rows twice as wide and twice as
   many) and the stencil plane (`mfrp_zs_pitch`, `mfrp_s8_pitch`). `device.inc` sizes textures by them. A second back
   end needs a function that returns size and pitch.
3. **The direct renderer** (`gDev.hwCtx`, the callers listed above) and its tiled sampling copy
   (`malum_tex_ensure_uif_va`, `malum_upload_texture`) are still called from `plugin/`.
4. **Opening the device:** `malum_probe_gpu` accepts only V3D 7.1, and `MalumGpuInfo` is the V3D's answer. Limits and
   names reported to applications are those of the V3D.
5. **Link-time leftovers:** the plug-in declares `mf_waitstat_frame` and `mf_waitstat_set_extra` (statistics,
   `v3d/mfv3d.h`) itself, and `struct mfcs_perf_frame` has counters named after CSD and TFU. Another back end can fill
   or stub them.
6. **Choosing the back end:** `build_malum_metal.py` always links the V3D libraries and includes the V3D's
   `gpu_device.h`. Whether the Q8B gets its own bundle is still open (see above).

## What follows for the tasks

- **D3:** the cut is made; the list above is what is left, with the 64-bit addresses first.
- **D4:** mostly answered. ir3 comes with Turnip, and one Mesa version serves both. What is left is vertex and fragment
  functions.
- **D6:** the four embedded kernels already compile. The fixed programs of `renderer/` are not needed.
- **D7:** Turnip has its own pipeline cache; it is switched off in the probe build.
