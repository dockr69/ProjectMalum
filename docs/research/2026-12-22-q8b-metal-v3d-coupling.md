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

1. **Graphics.** Only compute kernels were tried here; answered below (D4).
2. **arm64e.** The plug-in is linked as arm64 and converted (`packaging/slice.cpp`). A bundle with Turnip, the
   translator and LLVM goes through the same linker and conversion (43.8 MB, not stripped). Loading the arm64e half into
   a system process is untested.
3. **Both GPUs in one bundle.** Both use the same Mesa version now, but whether one binary can hold V3D and Turnip or
   the Q8B gets its own bundle was open; it now does. A separate bundle keeps the Pi 5 output untouched.
4. **IOSurfaces** as Vulkan memory: answered on the host, see "IOSurfaces as Vulkan memory" below.

## IOSurfaces as Vulkan memory

State: host-tested against the fake GPU, with Turnip from the Mesa pin and from 26.3.2. Mesa line numbers are those of
26.3.2 without our patches.

### The route

1. `drmMalumSurfaceFD(IOSurfaceGetID(s))` (`malum-vk/libdrm_malum.h`) returns a descriptor that stands for the surface.
2. `vkAllocateMemory` with `VkImportMemoryFdInfoKHR` (`DMA_BUF`) and the surface's allocation size. On success Turnip
   closes the descriptor, on failure the caller does.
3. `vkCreateImage` with `VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT`, `DRM_FORMAT_MOD_LINEAR` and the surface's bytes per row
   (and the plane's offset) as explicit layout, then `vkBindImageMemory`.

Turnip's dma-buf import does the rest, including its reference counts. The descriptor is `/dev/null` with the surface id in
its file offset, so it needs no temporary file, no table and no right that Turnip does not need anyway. It has no size
to `lseek` to. That is the only Mesa change (`0003-turnip-import-iosurfaces.patch`): Turnip asks for the size after the
import instead of before.

- **Rights:** the kernel looks the surface up for the task that opened the connection. A descriptor alone gives nothing.
- **The same surface twice** is one buffer with one handle; Turnip counts its users and closes it once. The kernel
  compares the memory, not the id: an import keeps the memory but not the surface, so an id can go to a new surface
  while the old memory is still imported.
- **Lifetime:** the memory stays wired until the last `vkFreeMemory` and the last submission that may use it. The plug-in
  still has to hold its `IOSurfaceRef` and use count, or other processes will consider the surface free.
- **All `VkDevice`s of a process** share one connection (below): the same surface is one buffer at one address for
  them, closed by the last that holds it.

### Client slots

A GPU client is an address space in the kernel (its object table, 170 KB, and page tables). Turnip opens the device
once for the physical device and once per logical device, so every process held two and the 17th GPU program got
none. libdrm_malum now keeps one connection per process (per copy of the library); the kernel has 128 slots and gives
one process at most 8. A refused open says why on stderr and in errno (`ENOSPC`: no slot; `EIO`: the GPU is stopped,
or this process hung it).

### Caches

The CPU mapping is cached and the GPU does not snoop. Nobody orders this automatically after the import:

| When | Who | How |
|---|---|---|
| At every import call | kernel (`open_surface`) | cleans and invalidates the whole surface once |
| CPU wrote, GPU will read or write | plug-in, before the submission | `vkFlushMappedMemoryRanges` |
| GPU wrote, before memory is read by anyone | plug-in, in the command buffer | barrier from the GPU's writes to `HOST` |
| GPU wrote, CPU will read | plug-in, after the fence | `vkInvalidateMappedMemoryRanges` |

- Use the memory type that is `HOST_CACHED` without `HOST_COHERENT`. Turnip accepts every type for an import and
  maps the surface cached all the same, so the coherent type would promise something false.
- Turnip marks imports as cached and non-coherent itself (`tu_knl.cc` 109), but that causes no maintenance. Its flush and
  invalidate calls work on the mapping by address (`tu_device.cc` 4020), so the memory must be mapped. Invalidate is
  clean and invalidate: a line the CPU made dirty while the GPU was writing overwrites the GPU's result.
- CPU writes by other processes need the same clean. Whether `IOSurfaceLock` and `IOSurfaceUnlock` do it on this board
  is unknown; until that is measured the plug-in has to clean before each use of a surface that others write.

### Bytes per row

`fdl6_layout_image` (`fdl/fd6_layout.c` 183-223) refuses an explicit pitch that is not a multiple of:

| Bytes per pixel | Alignment |
|---|---|
| 1, 2, 4 | 64 |
| 8 (`RGBA16Float`) | 128 |
| 16 | 256 |

- 64 is therefore not enough for `RGBA16Float`. `vkCreateImage` then returns
  `VK_ERROR_INVALID_DRM_FORMAT_MODIFIER_PLANE_LAYOUT_EXT`, and the plug-in needs a copy. Mesa's comment gives its GMEM
  store as the reason, so this is Mesa's limit and not necessarily the hardware's.
- An explicit pitch works only for one mip level and depth 1 (`tu_image.cc` 770). Offsets must be multiples of 64
  (`base_align`); Turnip does not check that.
- The layout rounds the height up to 4 rows because the GPU reads that far. **The plug-in must compare the image's
  memory requirement with the surface's size**: Turnip does not, and a surface with, say, 1082 rows can be too small.

### Address space and buffer size

| Limit | Now | Asked for |
|---|---|---|
| Buffer (`kMaxBoBytes`) | 256 MB | Turnip reports 4 GB (`tu_device.cc` 1021, 1198); Vulkan requires at least 1 GB; the plug-in reports 512 MB or 1 GB as `maxBufferLength` |
| Addresses per client (`kVaSize`) | 4 GB | Turnip reports a share of the memory as its heap, without knowing the 4 GB |
| Page tables, all clients | 4096, so at most 8 GB mapped | grows with the two above |

Every desktop surface fits today: 5120 x 2880 at 4 bytes per pixel is 56 MB, 7680 x 4320 at 8 bytes is 253 MB. A
16384 x 16384 texture (1 GB) and large application buffers do not.

**Recommendation: 1 GB per buffer and 16 GB per client, before applications run on it; the desktop can start with today's
limits.** They are unchanged for now because three things belong to it:

1. No buffer may cross a 4 GB boundary. Turnip asks for that for command streams (firmware bug, `tu_device.h`
   `tu_bo_ib_flags`), but with addresses from the kernel the request gets lost. Today's range has no such boundary inside.
2. The table pool (`kMaxChunks`) has to grow with it, and clearing a 1 GB buffer must not hold the user client's lock.
3. Turnip's heap must be limited to the range. Until then, the plug-in should report 256 MB as `maxBufferLength` on the
   A690 and stay below 4 GB in all.

### What only the board can show

`turnip_surface` without `--no-gpu` runs the same steps on a real IOSurface and reads the pixels back. Open until then:
the lookup and mapping of real surfaces, that a surface's memory descriptor stays the same object (otherwise a
second import is a second buffer, which is correct but uses more addresses), the cache rules above, and what bytes per
row macOS picks on this machine.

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

### The second back end is in

`build_malum_metal.py --gpu vulkan` builds the plug-in with Turnip, the Vulkan back end and 64-bit addresses, as a
bundle of its own (`build/malum-metal-vulkan`, arm64 and arm64e, 88 MB). The Pi 5 bundle is byte-identical to before.

- **Two kernel services.** The plug-in's connection leads to the service it was loaded for, which has the display
  (`q8b_cpu_accel.cpp`, boot-arg `malum_ws_cpu=1`). Buffers, surfaces and copies go to the Vulkan back end, whose driver
  opens `MalumA690Accelerator` itself. So the A690 service needs no display calls and no `MetalPluginName`.
- **Without a GPU** every buffer is refused and the plug-in goes on in host memory. The answer is asked for once per
  process: a GPU that comes up later is used by processes started after that.
- **An IOSurface** is imported with its own pages. Its CPU caches are cleaned before and after every job that uses it.
- **The desktop** has no compositor written by hand (`mfws.h` answers "off"): WindowServer's pipelines run from their AIR
  (`RV_GPU_WS_AIR`), and what cannot is drawn by the CPU.
- What differs between the machines is in the two `gpu_device.h` files: names, the direct renderer (off), the depth
  rows of Depth32Float_Stencil8. A test keeps their function names the same.

Checked with `malum-vk/plugin/build_plugin_test.sh`, which drives the whole plug-in through Metal's API on a Mac:

| Run | Result |
|---|---|
| on Lavapipe, compared with this Mac's GPU: compute, heap, blits, mipmaps, depth/stencil copies, a texture kernel, blended textured draws, an IOSurface target | 9 of 9 the same (colours within 1 of 255) |
| `--fake`: real Turnip on the fake A690 | 9 of 9 accepted and ended; nothing is executed there |
| `--bundle`: the finished bundle, no A690 | loads; memory works, a copy and a pipeline are refused with a reason |
| in WindowServer: macOS in QEMU, boot-args for both services, no GPU firmware in the bundle | the GPU service declines, the display service starts; the desktop (menu bar, Finder, Dock) is drawn by the CPU, one WindowServer process for the whole run |

The first WindowServer run crashed at every first commit: WindowServer drops the measurements of a frame
(`mfcs_perf_take(NULL)`), which no application does, so the test above had not shown it. `test/checks.c` has it now.

QEMU's screen is 800x600, and the 1920x1080 desktop is fitted into it: the menu bar 75 pixels down is the black border
of that, not a fault. The wallpaper is missing on purpose: `build_nvme_image.py` disables WallpaperAgent
(`IDLE_AGENTS`).

The Dock's icons were empty because applications got a device that runs no kernel: MetalPerformanceShaders aborts in
iconservicesagent then. Without a GPU only WindowServer gets a device now (`rv_gpu_for_apps`), and applications draw on
the CPU. In QEMU all icons are there.

**Not run:** anything on an A690.

Left:

1. 4x textures, layered rendering, tile and SIMD functions: the back end refuses them. `device.inc` still sizes 4x
   textures as the V3D stores them.
2. Limits reported to applications are the V3D's.
3. Every pass copies its textures into images and back, and waits. Correct, but not fast.
4. Pictures reach the screen by a CPU copy: there is no scanout buffer the GPU can write.
5. Messages still say "V3D" in places, and the device is called Adreno 690 also when no GPU was found.

## What follows for the tasks

- **D3:** the plug-in runs on both back ends; what the second one lacks is listed above.
- **D4:** mostly answered. ir3 comes with Turnip, and one Mesa version serves both. What is left is vertex and fragment
  functions.
- **D6:** done, see "The plug-in's own programs". The four embedded kernels run through the new back end; the fixed
  programs of `renderer/` are not needed.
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
small values. In SkyLight 10 functions have constants, in QuartzCore 9.

| Library | Variants translated | Refused by the translator | Compiled by Turnip |
|---|---|---|---|
| SkyLight | 4901 | 0 | 4901 |
| QuartzCore | 9059 | 213 | 9059 |

All 213 fail with "unsupported constant of type ptr": the variant uses a buffer or texture that another constant
switched off. They are in `fixed_frag_*` (201) and `backdrop_capture_compute_tile_*` (12), and the Pi 5 has the same
limit. Whether the system ever asks for such a set is not known.

## Picture comparison with Apple's Metal

`malum-vk/turnip/build_air_compare.sh` runs the system's own vertex, fragment and compute functions twice, with Apple's Metal
on the Mac's GPU and with `air2nir` -> `air_vk` -> Lavapipe, from the same inputs, and compares every value
(tolerance 0.01 + 1 %). Each library runs with uniform buffers and again with all constant buffers as storage buffers.
Fragment functions run with 3 sets of values, vertex functions with 12, kernels with 6 (3 sets of values, each with
whole threadgroups and with an uneven grid).

| Library | Same | Different | Skipped | Drew nothing |
|---|---|---|---|---|
| SkyLight | 332 | 0 | 4 | 6 |
| QuartzCore | 2058 | 0 | 288 | 120 |

These are runs (function x set x buffer path), not functions. Without any evidence, because nothing is drawn with any
set: `InPlaceColorOrClampEDR`, `fixed_vert_lpf_gen`, `fixed_vert_lph_gen`, `stroke_line_vert_lpf`,
`stroke_line_vert_lph`. Skipped are target types the harness lacks, functions that write an image, and texture type 2.

Exceptions the comparison makes for vertex functions, all in `air_compare.c`:

- Pixels only one side draws are allowed up to 5 % of what is drawn, or 32 values: the rasterisers differ at edges.
- `stroke_arc_instanced_vert_*` passes FLT_MAX on; where Metal shows more than 1e30, inf or NaN is accepted.
- 16-bit arithmetic of vertex functions is widened to 32 bits, because LLVM's AArch64 back end crashes on Lavapipe's
  code for it. Turnip is given the function unchanged, so 16-bit vertex arithmetic is not covered.

Changing the translation on purpose is found: swapped framebuffer channels, a position off by one, and a storage
offset off by 4 (1031 runs differ).

**For the back end:** Metal's clip space has y up. A Metal vertex function needs a Vulkan viewport of negative height.

### Kernels

`air_vk_lower_compute` (`air_vk_compute.c`) needs the dispatch before it can build the pipeline: threads per
threadgroup, imageblock size, lengths of the threadgroup buffers, and whether the grid is uneven. The comparison looks
at every texture (all mip levels) and every buffer the kernel may write.

What the back end has to do:

- One pipeline per kernel **and** those values. An uneven grid (`dispatchThreads:` not a multiple of the group) is a
  separate variant; it rounds the group count up and passes the grid as 12 bytes of push constants.
- An imageblock is shared memory. With an uneven grid it is cleared first: Metal's imageblock is 0 where no thread
  runs, and a slice write copies those pixels too.
- A texture whose mip level the kernel computes takes 16 storage image descriptors, one per level.

Kernels skipped: the 13 tile functions, and the 8 with SIMD functions (`compute_simd_blur_*`, `compute_apl_fast`),
which are built for 16 lanes while Lavapipe has 4. `backdrop_capture_compute_tile_*` is the same but proves little: it
draws a list of rectangles from an untyped buffer, which the harness leaves out, so it only copies the target.

Changing the lowering on purpose is found: grid from the group count, group size of the last group,
slice rows and columns swapped, imageblock not cleared, threads past the grid writing (12 to 81 runs differ).

Two of QuartzCore's kernels are only defined for some inputs, so the harness keeps to those:
`variable_blur_downsample_compute` has a data race if a threadgroup has an odd width, and
`variable_blur_copy_base_mip_compute` writes level `dst_1_level - 1`.

### Limits

Not covered: function variants other than the ones the harness picks, the code Turnip's compiler
makes, and the A690.

## The back end (`malum-vk/backend/`)

It implements all 69 functions of `mfcs.h` with Vulkan. The Vulkan functions come from the driver it is linked with:
Lavapipe in the test, Turnip on the Q8B. **It is not in the plug-in yet and has never run on an A690.**

| File | What it does |
|---|---|
| `mvk_device.c` | instance, device, buffers by handle, uploads, submission |
| `mvk_format.c`, `mvk_texture.c` | formats; images that copy a texture's rows; views; samplers |
| `mvk_bind.c` | a stage's resources as a descriptor set |
| `mvk_pipeline.c`, `mvk_pass.c` | render pipelines and their variants; passes, draws, barriers, sample counts |
| `mvk_compute.c` | kernels |
| `mvk_order.c` | the functions that have nothing to do while every pass runs at once |

How it works, and what follows from it:

- **Everything is synchronous.** A pass or dispatch has run when its function returns, so tickets and waits are empty.
- **Every texture is copied** into an image before a pass and back after it. That is right on any GPU, but slow:
  using IOSurface memory directly, and keeping images between passes, is still to do.
- **A pass holds its buffers** until it has run. An application may release one as soon as it is encoded.
- **An address says where in a buffer something is.** What an application places in a heap has the heap's handle and an
  address of its own. `mvk_bo_create` gives out addresses from 4 GB up; they are names, not the GPU's own.
- **Nothing uninitialised is shown.** New buffers are 0, and an attachment with load action "don't care" is cleared.
- **sRGB images cannot be written in Vulkan.** The shader encodes, and the image is bound in its linear format.

`malum-vk/backend/build_backend_test.sh` draws 387 scenes with the back end on Lavapipe and with Apple's Metal on the
Mac's GPU. All are the same: pixels within one step of their format or 0.2 % (1 % and 3 steps of a 10-bit channel where
filter weights count), everything else in memory to the byte. Some scenes allow a number of differing pixels at edges
(`edge` in `test/scenes.c`). `test/checks.c` covers what Metal cannot answer: buffers released during a pass, textures
that reach past their buffer, old memory in attachments. Mistakes put in on purpose are found, among them a wrong row
length, a missing store at a barrier, stencil references swapped and an ignored buffer offset.

Refused with a message, not drawn wrongly: 4x multisampling, layered rendering, depth and stencil in two textures,
arrays of combined depth and stencil, tile functions, SIMD-group functions, Y'CbCr formats (240, 241). Not tested,
because Lavapipe lacks them: 8-bit sRGB with one or two channels, and vertex format RGB9E5.

## The plug-in's own programs (D6)

| Program | What for | On the A690 |
|---|---|---|
| `pectin_generate_mip`, `pectin_generate_mip3d` | `generateMipmapsForTexture:` | the same AIR, as a kernel |
| `pectin_fill_buffer` | `fillBuffer:range:value:` | the same AIR, as a kernel |
| `pectin_copy_bytes` | unaligned copies | the same AIR, as a kernel |
| `cs_fill_u32`, `cs_saxpy_f32` | shortcut for three kernel names each | not needed: the application's kernel runs |
| `p3d_*` (lit, texture, sampler) | `MALUM_METAL_APP` test path | not needed: application passes use `mfrp_*` |
| `p2d_solid` | rectangles, clears | `mfrp` pass with a clear, or `vkCmdClearAttachments` |
| `p2d_tex_*`, `p2d_tmu` | WindowServer layers without a pipeline | not needed when QuartzCore's AIR runs through `mfrp_*` |

So no shader has to be written for ir3. The first four are checked with the bytes the plug-in carries, against what
Apple's Metal makes of their source (28 scenes). The callers of the `p2d` and `p3d` programs test
`gDev.hwCtx.initialized`; it has to stay false on the A690, and they then take the CPU path. That has not been tried.
