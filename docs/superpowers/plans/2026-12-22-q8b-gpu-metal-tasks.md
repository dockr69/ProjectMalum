# Q8B GPU and Metal: task list (2026-12-22)

Turns roadmap areas 9-13 and phase P4 of the [GPU plan](2026-12-19-pddrmmsm-q8b-gpu-port.md) into tasks. Background:
[R1-R8 in the roadmap](2026-12-21-q8b-roadmap.md), [plug-in contract](../../research/2026-12-19-metal-plugin-contract.md),
[shader set](../../research/2026-12-19-windowserver-minimal-shader-set.md),
[CPU desktop](../../research/2026-12-22-q8b-windowserver-cpu-path.md).

**Status: nothing has run on a real A690.** "Built" below means host tests against a fake GPU.

- **Where:** `host` can be done now, `board` needs the Q8B.
- A task is done when its "Done when" line is shown by a log or a test, not when the code exists.
- One failed gate stops the tasks behind it; the desktop then stays on the CPU compositor.

## Order

```
A board proof -> B service on the board -> C interrupts, clocks
                          |
D Metal, host part -------+-> E Metal on the board -> F desktop -> G display and polish
```

A and D are independent: D can go on while the board answers A.

## A. First light on the board (bundles are built)

| # | Task | Where | Needs | Done when |
|---|---|---|---|---|
| A1 | `gpu-step1`: firmware check and the three gpucc power words, read-only | board | serial log works | `[Q8B-GPU] step 1` without an error |
| A2 | `gpu-step9`: power, SMMU, GMU, GX, CP | board | A1, cooling | `step 9 GPU wrote 0x600d0690 over the CPU's 0xdeadbeef` |
| A3 | `gpu-step10`, `gpu-step11`: compute shaders | board | A2 | `64 results match`, twice |
| A4 | `gpu-step12`: first draw | board | A3 | `1024 pixels green` |
| A5 | `gpu-irq`: does the fence interrupt reach the GIC (read-only) | board | A2 | `INTID 332 pending after the fence` |
| A6 | If a step fails: record the GMU/CP/SMMU state it logs, compare with Linux's order for that step, fix, repeat | board | A1 | the step passes, or the blocker is written down here |

## B. GPU service under macOS (built)

| # | Task | Where | Needs | Done when |
|---|---|---|---|---|
| B1 | `gpu-accel` with `a690_probe` | board | A2, macOS from NVMe | `PASS a690_probe` |
| B2 | Reset after a deliberate hang | board | B1 | `GPU reset done`, then `PASS a690_probe` again |
| B3 | Turnip: device, buffer fill, compute | board | B1 | `16384 of 16384 words written` |
| B4 | Turnip without `noubwc,sysmem,nolrz`, one flag removed at a time | board | B3 | same results per flag, or the bad flag is named |
| B5 | Build deqp-vk for macOS (`-DDEQP_TARGET=osx`) and fix the test list (`compute`, `draw`, `memory`) | host | - | it runs against the fake GPU as far as that can go |
| B6 | Run that list | board | B3, B5 | raw results kept; failures listed |

## C. Interrupts, clocks, heat

| # | Task | Where | Needs | Done when |
|---|---|---|---|---|
| C1 | Device-tree node for the GPU line and `registerInterrupt` in the service; polling stays as the fallback | host, then board | A5 | fences complete by interrupt; a lost one falls back to polling |
| C2 | GMU performance votes (HFI `GX_BW_PERF_VOTE`), start at the lowest level | host, then board | B1 | the level changes and `a690_probe` still passes |
| C3 | Tie levels to the thermal guard (85/80 C) instead of delaying submissions | host, then board | C2 | GPU temperature falls under load without a hang |
| C4 | Idle power-down and wake | host, then board | C2 | GPU off when idle; first submission after it works |

## D. Metal, the part that needs no board

Decision from R8: port upstream's Pi 5 plug-in (`malum-metal/`), do not write a new one. The Pi 5 build must stay
byte-identical throughout.

| # | Task | Where | Needs | Done when |
|---|---|---|---|---|
| D1 | **Done:** map of the V3D coupling, each place marked keep / abstract / replace: [coupling map](../../research/2026-12-22-q8b-metal-v3d-coupling.md) | host | - | the list is a document with file and line |
| D2 | **Done:** back end chosen: **Turnip linked into the plug-in, fed with NIR** ([experiment](../../research/2026-12-22-q8b-metal-v3d-coupling.md), `malum-vk/turnip/build_air_probe.sh`). 4 compute kernels only; graphics, arm64e and IOSurface import are open | host | D1 | one compute kernel builds both ways; size, symbols and missing pieces compared; decision written here |
| D3 | **Done on the host:** back-end interface at `mfcs.h` and `mfws.h`, two device layers (`malum-metal/plugin/gpu_device.h`, `malum-vk/plugin/gpu_device.h`), `build_malum_metal.py --gpu vulkan` links Turnip and `malum-vk/backend/` into a bundle of its own. The whole plug-in gives the same results as Apple's Metal in 9 of 9 tests on Lavapipe, and Turnip takes the same jobs on the fake A690; Pi 5 bundle byte-identical. Left: MSAA, layers, tile and SIMD functions, limits, speed ([list](../../research/2026-12-22-q8b-metal-v3d-coupling.md#the-second-back-end-is-in)) | host | D1, D2 | the Pi 5 plug-in still passes its tests, and a second back end links without changes in `plugin/` |
| D4 | **Done on the host:** AIR -> NIR -> Turnip for vertex, fragment and compute functions ([result](../../research/2026-12-22-q8b-metal-v3d-coupling.md), `malum-vk/turnip/air_vk.c`, `air_gfx_probe.c`). Compiled for the A690 only; executed on Lavapipe and compared with Apple's Metal | host | D2 | the 33 SkyLight functions compile inside the plug-in |
| D5 | Function constants: **surveyed** ([result](../../research/2026-12-22-q8b-metal-v3d-coupling.md)): 13960 of 14173 variants of SkyLight and QuartzCore translate and all of those compile. Left: the sets WindowServer really asks for, recorded from a running system | host | D4 | a list of variants, each compiled or named as failing |
| D6 | **Done on the host:** the plug-in's own fixed programs ([list](../../research/2026-12-22-q8b-metal-v3d-coupling.md)): four kernels run as they are, the V3D's others are not needed | host | D4 | all build; count and names listed |
| D7 | Persistent shader cache keyed by GPU and compiler version | host | D4 | second start compiles nothing; an old cache is ignored |
| D8 | A690 user client: **partly done:** IOSurface import (selector 6) and 4096 buffers per client instead of 256, host-tested, glue compiled only; surfaces reach Turnip as `VkDeviceMemory` through `malum-vk` (`tests/turnip_surface.c`, on the fake GPU). Left: scanout and display swaps, queue state, 16 GB of addresses and 1 GB per buffer (what that takes: coupling document) | host | D1 | host tests per call, including malformed input |
| D9 | **Not needed for now:** the plug-in is loaded for the display service (`malum_ws_cpu=1`) and finds `MalumA690Accelerator` through Turnip. Left: a kernel bundle with both services on | host | D3, D8 | both services are published in one boot |

## E. Metal on the A690, headless

| # | Task | Where | Needs | Done when |
|---|---|---|---|---|
| E1 | `MTLCopyAllDevices` lists the A690 | board | B1, D9 | its name from a command-line program |
| E2 | Buffer copy and fill | board | E1, D6 | readback matches |
| E3 | One compute kernel (saxpy) through the public Metal API | board | E2, D4 | readback matches the CPU |
| E4 | Offscreen triangle, then a textured quad with blending | board | E3 | pixels match a reference within a stated tolerance |
| E5 | Unsupported features return errors; feature queries report only what works | host, board | E1 | a test per refused feature |
| E6 | Hang, reset and process exit under Metal | board | B2, E3 | other clients keep working; no memory leak |

## F. WindowServer on the GPU

| # | Task | Where | Needs | Done when |
|---|---|---|---|---|
| F1 | **Measure the CPU desktop first:** frame rate and CPU load at 1080p, idle and with AirPlay mirroring | board | desktop on the board | numbers recorded; they decide how urgent F is |
| F2 | WindowServer composites on the A690 into the UEFI framebuffer; CPU compositor stays as the fallback | board | E4, E6, D5 | login screen and desktop match the CPU version |
| F3 | Blur, shadows and glass shaders | board | F2 | screenshots compared; wrong ones listed |
| F4 | AirPlay full-screen video through the GPU | board | F2 | dropped frames and CPU load against F1 |
| F5 | One hour of desktop and mirroring | board | F4, C3 | no hang, no unbounded memory growth, temperature logged |

## G. Display and polish

| # | Task | Where | Needs | Done when |
|---|---|---|---|---|
| G1 | `disp-probe`: read what UEFI left in DP2 and the display controller | board | - | dump saved |
| G2 | Page flip at vertical blank instead of copying into the visible framebuffer | host, then board | G1, F2 | no tearing in a moving test pattern |
| G3 | Mode set and hotplug through the CH7218A bridge | host, then board | G1 | 1080p60 set by us; unplug and replug works |
| G4 | Video decoding: measure software decoding on the board, then decide whether the hardware decoder is worth its own plan | board | F1 | numbers and a decision |

## What to do first

1. Board: A1, G1, then A2 onwards; F1 as soon as the CPU desktop runs.
2. Host, meanwhile: D8 and B5, then the rest of D3 and D4 (D1 and D2 are done).

For the AirPlay goal only A1-A2 (is the GPU usable at all), F1 and G4 are needed early. If F1 shows smooth
mirroring on the CPU, D-F improve the desktop but no longer block the goal.

## Effort

Research R8 estimates 4-8 person-months to compute and draw through Metal on the board and 7-14 to a desktop, for
people. The largest unknowns are D2 (back end), D5 (shader variants) and whatever A2 finds.
