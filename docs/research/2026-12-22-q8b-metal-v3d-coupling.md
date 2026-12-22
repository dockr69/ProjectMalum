# Metal plug-in: where it depends on the V3D, and which A690 back end to use

Tasks D1 and D2 of `docs/superpowers/plans/2026-12-22-q8b-gpu-metal-tasks.md`. State: `q8b-next` at a9b0394. All of it
was read or run on the host; no A690 has executed anything.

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
| Control lists, queue numbers | `state.inc` 59-66; `render_jobs.inc` 726, 816; `mfws.c` 2573, 4497; and in the headers `mfcs.h` 562, `mfws.h` 370 | replace; **the two header places must go before the cut is clean** |
| Program data (threads, spill, QPU count) | `render_variants.inc` 87, 334-403; `compute_dispatch.inc` 257; `mfws.c` 2382, 2528 | replace |
| Workgroup limit `V3D_MAX_WG` and splitting | `compute_pipelines.inc` 341, 345; `coarsen.inc`; `compute_dispatch.inc` 202-300 | not needed, but the limit reported to applications must be the A690's |
| 32-bit GPU addresses | `render_jobs.inc`, `render_draw.inc`, `app_encoder.inc`, `compute_dispatch.inc`, `mfws.c`, texture and buffer objects | abstract. Our A690 address space starts at 4 GB (`gpu_a690_vm.hpp`), so no address fits in 32 bits |

### Kernel calls the plug-in makes itself

Creating, syncing and importing buffers, blits, display swaps and surface registration go straight to the V3D user
client: `buffers.inc` 36-313, `textures.inc` 33-382, `surfaces.inc` 461-472, `blit_encoder.inc` 108-239,
`command_buffer.inc` 534-1048, `desktop_encoder.inc` 1748, 2480, `desktop_air.inc` 709, `compute_encoder.inc` 46, 70,
`device.inc` 146, 729, `objects.inc` 356, `runtime.inc` 65-70. **Abstract** each one. The A690 user client had six calls
(parameter, new, info, close, submit, wait) and now also imports surfaces; everything about the display is missing.
That is task D8.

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

1. **Graphics.** Only compute kernels were tried here; answered below (D4).
2. **arm64e.** The plug-in is linked as arm64 and converted (`packaging/slice.cpp`). A bundle with Turnip, the
   translator and LLVM goes through the same linker and conversion (43.8 MB, not stripped). Loading the arm64e half into
   a system process is untested.
3. **Both GPUs in one bundle.** Both use the same Mesa version now, but whether one binary can hold V3D and Turnip or
   the Q8B gets its own bundle is open. A separate bundle keeps the Pi 5 output untouched.
4. **IOSurfaces** as Vulkan memory: the kernel has the import call now; the way through `malum-vk` into Turnip is missing.

## What follows for the tasks

- **D3:** the interface is `mfcs.h` plus `mfws.h` with the control list types removed, plus a small device layer for the
  kernel calls above. V3D stays the first implementation, without a change in behaviour.
- **D4:** mostly answered. ir3 comes with Turnip, and one Mesa version serves both. What is left is vertex and fragment
  functions.
- **D6:** the four embedded kernels already compile. The fixed programs of `renderer/` are not needed.
- **D7:** Turnip has its own pipeline cache; it is switched off in the probe build.

## Graphics functions through Turnip (D4)

`malum-vk/turnip/air_vk.c` turns the output of the unchanged `air2nir.c` into NIR that Turnip takes as a pipeline
stage. The plug-in's back end can use it as it is. `air_gfx_probe.c` builds one pipeline per function, and
`build_air_probe.sh` runs it over the shader libraries of the Mac it runs on.

| Library (macOS 27.2) | Functions | Compiled by Turnip |
|---|---|---|
| SkyLight | 33 (8 vertex, 25 fragment; 3 read the framebuffer) | 33 |
| QuartzCore `default.metallib` | 240 (39 vertex, 147 fragment, 54 compute; 8 read the framebuffer) | 240 |
| CoreImage `default.metallib` (one run by hand) | 60 compute | 60 |

SkyLight and QuartzCore also compile with 4 samples. All of this is with function constants at their defaults (D5 covers the variants),
with a stand-in for the other stage, and without executing anything: that the code draws the right picture is for
an A690 to show. CoreImage's `ci_filters.metallib` was not covered: `tools/metallib.py` cannot extract it.

What `air_vk.c` changes, and what the back end must do for it:

| In `air2nir.c`'s NIR | For Turnip | The back end must |
|---|---|---|
| buffer, texture, sampler and image numbers | descriptors at fixed bindings, one set per stage | write the descriptors at draw time |
| `load_tlb_color_brcm` (`[[color(n)]]` inputs) | input attachment n | render with `VK_KHR_dynamic_rendering_local_read` and set the raster-order bit in the blend state |
| `[[position]]` as an input variable | `load_frag_coord` | - |
| `load_rasterization_samples_amd` | a constant | build one pipeline per sample count |

Metal's `constant` buffers may be larger than 64 KiB and start at almost any offset. Turnip's uniform buffers end
at 64 KiB and start at multiples of 64 bytes, its storage buffers at multiples of 4. `air_vk.c` therefore reads a
slot as a storage buffer when the function indexes it at run time or reads past 64 KiB, and when the back end asks for
it because the buffer is bound at another offset. Everything else stays a uniform buffer, which ir3 can preload into
constant registers. Both libraries compile either way.

### Function constants (D5)

`air_gfx_probe -c` sets every declared constant to 1, alone and with each other one, and adds 32 fixed random sets of
small values. In SkyLight 10 functions have constants, in QuartzCore 10.

| Library | Variants translated | Refused by the translator | Compiled by Turnip |
|---|---|---|---|
| SkyLight | 4901 | 0 | 4901 |
| QuartzCore | 9059 | 213 | 9059 |

All 213 fail with "unsupported constant of type ptr": the variant uses a buffer or texture that another constant
switched off. They are in `fixed_frag_*` (201) and `backdrop_capture_compute_tile_*` (12), and the Pi 5 has the same
limit. Whether the system ever asks for such a set is not known.
