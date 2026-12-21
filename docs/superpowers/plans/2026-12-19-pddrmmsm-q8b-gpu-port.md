# Adreno 690 on Q8B: PDDRMmsm port and validation plan

Status: planning only. No GPU code was changed or built and no Q8B hardware was tested.
Basis: PureDarwin `main` at `6c726b7b339d3bf6b71544f23198d8774e521647` (`src/Kernel/Extensions/PDDRMmsm/`) and Malum `q8b-port` at `2877567`.
Related: `docs/research/2026-12-19-macos-arm64-ecosystem.md`, `docs/superpowers/plans/2026-12-17-q8b-display-gpu.md`, `docs/superpowers/specs/2026-12-17-q8b-a690-bringup.md`.
This plan extends/replaces Stage 3b of the display/GPU plan; Stage 3a (GOP framebuffer display) stays the fallback.

## 1. Decision and path

Use PureDarwin `PDDRMmsm` as the primary hardware-reference and host-tested extraction source for A690 kernel logic. Do not port its DRM/MSM userspace API to stock macOS as the first objective.

Recommended path: **minimal A690 kernel service + user-space runtime, converging later on an Apple-compatible IOGPU/IOAccelerator + Metal plug-in**.

1. Keep the existing GOP `display_q8b` path as a working display fallback, independently of GPU experiments.
2. Prove on physical Q8B that the A690 GMU boots, the CP runs and a bounded PM4 submission writes a sentinel/fence value into GPU-accessible memory, with bounded timeouts and clean failure reporting.
3. Add a narrow kernel service (BO/map/submit/fence/timeout/reset) and user-space A690 PM4/runtime work. Use the existing Pi 5 `IOGPU`/Metal split as an architectural template only; nothing V3D-specific transfers.
4. Add an IOGPU/IOAccelerator-compatible provider and a Metal plug-in bundle for stock WindowServer, with an AIR -> NIR -> IR3 path for A6xx. This is the final destination and the largest integration effort.

Do not start with Route B (keep the Linux MSM/DRM uAPI and turn Metal into Vulkan): stock WindowServer/Metal still needs an Apple-compatible Metal plug-in, and a Metal-to-Vulkan layer would add a second full runtime and licensing risk without removing the private-ABI problem.

**Important correction:** the Q8B kext runs at **EL1 inside XNU**, not at EL2. Only the loader and EL2 stub run at EL2 before XNU starts. The stale "kext at EL2" wording in the display/GPU plan and A690 spec was corrected on 2026-12-19 (P0 status below). Any kext MMIO access to GPU/GMU/gpucc/SMMU registers is an EL1 operation and can fault/panic the kernel on an invalid or unclocked range.

## 2. What transfers from PDDRMmsm

`PDDRMmsm` has ~7,205 LOC across its driver C sources, specs of ~2,759 lines and 69 host tests (68 registered). Source files are mostly `MPL-2.0 OR BSD-2-Clause OR MIT`; `include/uapi/drm/msm_drm.h` is Mesa MIT. `spec/` and `spec/observations/*` have no explicit license statement, so use them as references, not verbatim copied text.

| PDDRMmsm source | Key functions / data | Portability and destination |
|---|---|---|
| `pd_msm_smmu500.c` (597 LOC) | `smmu_bank_gpu`, `smmu_bank_gmu`, `smmu_attach`, `smmu_map`/`unmap`, `smmu_dump_fault`, `pt_new`, `bank_flush` | High-value hardware logic. Port to Malum with page-table/logic tests. The non-cacheable walk TCR (`0x80100010`) is a PDDRMmsm deviation from upstream, not an upstream requirement: upstream uses coherent WBWA/IS walks on SC8280XP because the `gpu_smmu` node is `dma-coherent` (`sc8280xp.dtsi:3568`, `arm-smmu.c:2062`, `io-pgtable-arm.c:1011-1026`); PDDRMmsm chose NC walks after observed GPU faults (FSR `0x80000402`, stale cache lines). Port both variants behind an explicit policy flag, keep PDDRMmsm's comment and the explicit range checks, and decide on Q8B evidence (G9/G11). |
| `pd_msm_gpucc8280.c` (259 LOC) | `cc_set_rate`, `gdsc_on`, `gdsc_xlate` | Port the register values/policies, not PureDarwin's provider registry. Only 200 MHz roots and CX GDSC polling are implemented; `cc_disable` and `gdsc_off` are no-ops. |
| `pd_msm_a6xx_gmu.c` (478 LOC) | `a6xx_gmu_power`, `a6xx_gmu_load`, `a6xx_gmu_start`, `hfi_send`, `a6xx_gmu_oob_gpu`, `gmu_rscc_init` | High-value GMU/HFI sequence and firmware placement logic. Needs Q8B firmware transport, clock assumptions and timeouts verified. `GBIF_SCACHE_CNTL` placement differs from Linux and needs a hardware decision. |
| `pd_msm_a6xx.c` (1,023 LOC) | `a6xx_hw_init`, `a6xx_cp_start`, `a6xx_submit`, `a6xx_completed`, `a6xx_fence_irq`, `a6xx_start`, `a6xx_irq_stop`, `a6xx_zap` | Core CP/ring/PM4/fence logic. Split into cohesive files (<1,000 lines each) before porting. Add a tested zap-less path. |
| `pd_msm_a6xx_regs.h` (182 LOC) | Register windows and bring-up register list | Port as a diffable register database before trusting any sequence. |
| `pd_msm_a6xx_gmu.c` / `pd_msm_smmu500.c` specs | Good X13s observations for GMU/HFI, SMMU-500, clocks and CP | Reference only; no Q8B evidence. X13s addresses/knowledge must be checked against Q8B firmware DTB and readbacks. |
| `pd_msm_drv.c` (667 LOC, `a690_info` lines 42-63), `include/uapi/drm/msm_drm.h` | DRM/MSM uAPI identity, GEM, submitqueues, syncobj | Reference for identity/values and service boundary; do not expose Linux DRM ioctls on stock macOS in the initial route. |
| `pd_msm_gpu.c`, `pd_msm_bo.c`, `pd_msm_vm.c`, `pd_msm_sync.c` | Shared GPU core, GEM/wrap, per-file VA and fences | Useful invariants and state-machine reference. They depend on DRM core/LinuxKPI and allocate page sizes from a host-specific `PAGE_SHIFT_CONST`; port only selective logic into a new service. |
| `sc8280xp_dpu.c`, `sc8280xp_dpu_dt.c`, `pd_msm_fb.c`, `pd_msm_bootfb.cpp` | Display/DPU and PureDarwin framebuffer glue | Display reference only. Only an X13s descriptor exists; Q8B timings and panel/DPU setup are separate future work. PureDarwin's framebuffer/IOKit glue does not replace Malum's `IOMobileFramebufferLegacy` path. |
| `pd_msm_a3xx.c`, `pd_msm_gcc8916.c`, `pd_msm_smmu.c`, `glue.c`, `CMakeLists.txt`, `Info.plist` | MSM8916 generation and PureDarwin build glue | Do not carry into Q8B. |
| `tests/` (3,262 LOC) | 5 host suites: SMMU, page tables, CP ring/PM4, fences, display | Good reference/test ideas; host-only, not hardware evidence. One test (`fence_irq_acks_and_wakes_waiters`) is defined but not registered. The suite runs on Linux with a fake SoC and deliberately tolerates leaks because the driver has no teardown. |

### Critical findings that change the plan

1. **No zap-less boot path exists in PDDRMmsm.** `a6xx_zap` returns `-ENODEV` when no carve-out/zap image is present, and the driver contains no `RBBM_SECVID_TRUST_CNTL` write. Q8B's EL2 route removes the zap-shader node, so a port fails at `a6xx_start`. Upstream, by contrast, has this fallback as **standard behaviour**: `hw_init` writes `REG_A6XX_RBBM_SECVID_TRUST_CNTL = 0` with a `dev_warn_once` when the zap shader is missing (`a6xx_gpu.c:1499-1520`); PDDRMmsm's hard failure is the deviation. Q8B therefore transcribes the upstream path, gated and logged: the security consequence (CP trusted without a zap shader) must still be disclosed and is not a production integrity-preserving solution, but it is not an experimental invention.
2. **SMMU approach differs from the Malum draft spec.** PDDRMmsm installs stage-1 tables using non-cacheable walks; Malum's current spec discusses bypass for SIDs 0/1/5. Choose after Q8B evidence. Bypass must be treated as a temporary, gated and documented security exception, not the default production design.
3. **No stop/reset/recovery exists.** `a6xx_gmu_power` runs once per boot; `cc_disable`/`gdsc_off` are no-ops; `a6xx_irq_stop` retains resources; SMMU has no off path. Host tests tolerate leaks. Q8B community reports already mention GPU hangs/DeviceLost on Linux, so recovery and reclamation must be designed before claiming a usable driver.
4. **External DRM core dependency.** `CMakeLists.txt` pulls ~85 DRM/dma-buf files from an external `${PD_DRMKMOD_DIR}` tree. Its licensing is asserted only in a CMake comment and it is not in the PureDarwin checkout. Do not import that core into Malum until provenance/licensing is audited. Initial work should only lift/port the clean-room `pd_msm_*` hardware logic.
5. **Hardcoded assumptions.** Firmware names are hardcoded (`a660_sqe.fw`, `a660_gmu.bin`, X13s zap path); HFI bandwidth is 0 and there are no RPMh/interconnect votes; clocks/providers are DT/LinuxKPI names. All need a Q8B-specific contract.

## 3. Phases and exact integration points

### P0 — Correct contracts and complete the bring-up spec (no GPU code)

Status 2026-12-19: Task 1 and Task 3 done — the EL1/EL2 wording is corrected in
`2026-12-17-q8b-display-gpu.md` and `2026-12-17-q8b-a690-bringup.md`, and the chip-ID register read is
replaced by the DT compatible (`qcom,adreno-690.0`). 2026-12-20: Task 2 done (the GMU start, HFI and
`hw_init` tails point at the P1 data modules), Task 5 done (wait budgets table in the bring-up spec, upstream
values adopted in code: HFI ack 1 s, HFI_CTRL_STATUS wait), Task 4 done (approved 2026-12-20: bundle segments
+ `/chosen/malum-gpu-fw` pairs through `FIX_PHYS`, no ABI change; host-tested through the loader harness).
Tasks 6 and 7 need the board.

Files:
- `docs/superpowers/plans/2026-12-17-q8b-display-gpu.md`
- `docs/superpowers/specs/2026-12-17-q8b-a690-bringup.md`

Tasks:
1. Correct "kext at EL2" to EL1; keep EL2 only for loader/stub operations.
2. Complete the GMU firmware-start, HFI, SQE and `hw_init` tails; the current spec defers some lines back to Linux transcription.
3. Remove or replace the Task 4 "read chip ID 0x06090000 from a register" step: per the spec, Linux obtains the identity from DT, not a chip-id register. Verify the actual Q8B source before coding.
4. Define the firmware transport. Prefer managed bundle segment(s)/fixups plus size/physical fields in `/chosen/malum-gpu-fw`; a large DT property is unproven. Update `q8b_abi.h`/builder/layout validation together if ABI changes.
5. Define accepted per-step timeout budgets (GMU/HFI waits need more than a fixed 100 ms total in general; derive from observed/documented values).
6. Record user-run board results and firmware DTB facts: `gpu@3d00000`, `gmu@3d6a000`, `gpucc`, `qcom,adreno-smmu`, actual firmware files/sizes/source rights. G11 comes from the EL2 stub after `ExitBootServices` (P2 Task "stub G11"), not from `probe.txt`: the Q8B probe runs at EL1 under Gunyah and prints `G11 not checked` (§9).
7. Thermal precondition: record whether the fan runs on the EL2 path (port spec G1a, qebspil starts the ADSP); without that evidence the P2 spike runs only with a clock limit.

Acceptance: documents agree on EL1/EL2, firmware delivery, chip-ID source, SMMU policy, failure behavior and security exceptions. No Q8B register access starts before this.

### P1 — Host-testable extraction slices

Status 2026-12-20 `[host]`: slices 1-4 done as KPI-free kext modules (not linked into the kext yet), each ported
from PDDRMmsm @ `6c726b7` under its MIT option with the notice kept, tested by `tests/test_q8b_gpu.py` under
ASan/UBSan and a freestanding compile, mutation-checked:
`gpu_a690_init` (hw_init's 148 writes + CP protect table; sequence hash recomputed from the PDDRMmsm source),
`gpu_smmu` (stage-1 tables, map/unmap, bank setup; walk cacheability a parameter; fails closed on a flush
timeout; privileged/read-only mappings), `gpu_gmu` (firmware block parsing, HFI table/send/ack),
`gpu_ring` (PM4 headers, ring, ME_INIT, submit, TTBR0 switch, wrap-safe fences). Each documents where it is
stricter than the source. Later the same day: `gpu_gmu_boot` (RSCC/PDC, the 25 boot writes, HFI messages,
OOB bits; hash recomputed from the PDDRMmsm source) and `gpu_gpucc` (GCC/GPUCC branches, 200 MHz roots, CX
GDSC). Still open in P1: zap-shader MDT parsing (only needed if SCM PAS works without Gunyah, §9).

Order and source mapping:
1. **A690 register database and policy helpers** from `pd_msm_a6xx_regs.h` and `pd_msm_gpucc8280.c` (`gdsc_on`/rate checks).
2. **GPU SMMU-500** from `pd_msm_smmu500.c` (`smmu_bank_gpu`, `smmu_bank_gmu`, `smmu_attach`, map/unmap) with page-table/stream tests. Keep the explicit range checks; make the walk-cacheability policy explicit (upstream coherent WBWA/IS walks via `dma-coherent` vs PDDRMmsm NC walks, see §8) and decide it from Q8B evidence.
3. **GMU/HFI/firmware parsing** from `pd_msm_a6xx_gmu.c` (`a6xx_gmu_load` 202-256, `hfi_send` 320-383, `a6xx_gmu_start` 385-449, OOB 458-478), including bounded-wait and malformed-segment tests.
4. **CP/ring/PM4/fence policy** from `pd_msm_a6xx.c` (`hw_init` 216-302, `cp_start` 304-350, `submit` 574-607, `fence_irq` 762-796, `start` 822-958), including a zap-less branch and negative tests.
5. Put genuinely shared deterministic helpers in the existing pure C boundary (`malum-xlate/q8b/q8b_layout.c/.h` / `tests/q8b_layout_harness.c`) where loader and tests need them; keep KPI-free kext helpers host-testable through the same pattern. Do not copy DRM core/LinuxKPI glue.
6. Add/update host tests under `tests/` following the existing harness/sanitizer conventions. Port the 12 SMMU + 11 page-table + sync/fence ideas where relevant; include malformed inputs, overflow, timeout, invalid stream/range and cleanup tests.

Acceptance: host tests pass under sanitizers; `--compile-only --synthetic-kpi` passes for any kext files; no hardware claim is made.

### P2 — Gated Q8B board proof (first physical GPU execution gate)

Loader/ABI files:
- `malum-xlate/q8b/q8b_abi.h`, `q8b_bundle.py`, `q8b_layout.c/.h`, `efi_loader.c`, `q8b_dt.py`, `make_bundle.py`, `qemu_xnu.py`
- tests: `tests/test_q8b_stage1b.py`, `tests/test_q8b_loader.py`, `tests/q8b_layout_harness.c`, plus new focused tests.

Tasks:
- **Stub G11 after EBS (first, before any spike):** the EL2 stub reads only the gpucc GDSC words (CX `gds_hw_ctrl` `+0x1540`, GX GDSCR `+0x100c`, `PWR_ON` bit 31; gpucc base from the handoff, default `0x3d90000`) after `ExitBootServices` and prints `[Q8B-EL2] G11 gpucc … CX GDSC=… on|off GX GDSC=… on|off`, like its SMMU reports. Host test for the decode (`mq8b_gdsc_on` exists); Pi 5 and QEMU stubs stay byte-identical (Q8B build only). This is the G11 evidence P0 Task 6 records.
- ~~Bump ABI/fixups for firmware segment physical/size info~~: not needed; firmware segments and `/chosen/malum-gpu-fw` landed in P0 Task 4 without an ABI change. GPU register bases stay constants checked against the firmware DTB (G11), as gpucc does; an ABI bump only if the board shows they move.
- `/chosen/malum-gpu-fw` exists (`make_bundle.py --gpu-fw DIR`, firmware never committed); `/chosen/malum-gpu` only if register bases need to come from the loader.
- Add `malum-kext/gpu_a690_spike.hpp/.cpp`; register nothing globally yet; call from `malum_q8b_before_find_bsd_root` after display/NVMe/USB only when boot-arg `malum_gpu_spike=N` is set.
- Use existing primitives: `MmioRegion`/`kpi_ml_io_map` in `vma2_kpi.hpp`, `UncachedDmaRegion`/`wait_us_until` in `malum_platform.hpp`, `read_property` in `q8b_devtree.hpp`. There is no current interrupt KPI; the spike must be polled with bounded waits and no speculative register reads.
- Add sources to `SOURCES_Q8B` in `build_malum_kext.py`; stay within RX `0x6f000` / RW `0x6000` limits.

Status 2026-12-20 `[host]`: the sequence lives in `malum-kext/gpu_spike.cpp` (KPI-free, register windows
through an Env, host-tested by `tests/test_q8b_gpu.py` `TestGpuSpike`); `gpu_a690_spike.cpp` is the kext side
(boot-args, `/chosen/malum-gpu-fw` through `ml_static_ptovirt`, window mapping) and runs from
`malum_q8b_before_find_bsd_root` after display/NVMe/Ethernet/USB. `malum_gpu_spike=N` is the last step to run;
the cooling gate is boot-arg `malum_gpu_cooled=1` (the user confirms fan or heatsink), without it only the
read-only steps 0-1 run. Built: steps 0-5. Step 3 uses stage-1 tables, not a bypass: the GMU firmware uses
fixed IOVAs (HFI `0x60008000`, `gmu::kRanges`) that must point at kext DMA memory; banks 0 (GPU: TTBR0 empty,
TTBR1 kernel) and 1 (GMU) with non-cacheable walks, SIDs 0x0/0x1/0x5 (mask 0xc00) in SMRs the firmware left
free, sCR0.CLIENTPD cleared. Step 4: 16.6 MiB GMU memory in 1 MiB chunks, RSCC start, `kRscc`, firmware
blocks, HFI table, `kBoot`, CM3 boot poll, HFI start and the five messages, GPU OOB, then GX must read on
(no GPU register read otherwise). Step 5: SQE image (from offset 4) privileged read-only at a kernel-half
IOVA. The host fake GMU reaches HFI through the GMU bank's real tables. Steps 6-9 (built the same day): hw_init's
148 writes, `CP_SQE_INSTR_BASE`, a 32 KiB ring and the memptrs page in the kernel half, `CP_RB_*`,
`CP_SQE_CNTL = 1`, `ME_INIT` drained within 1 s; then the zap-less trust write; then a `CP_MEM_WRITE` of
`0x600d0690` over the CPU's `0xdeadbeef` plus a `CACHE_FLUSH_TS` fence; step 9 waits for the fence and compares.
A timed-out CP wait logs `CP_RB_RPTR`, `RBBM_STATUS`, `CP_HW_FAULT`, `CP_INTERRUPT_STATUS`, `RBBM_INT_0_STATUS`.
The host fake CP reads the ring through the GPU bank's kernel-half tables. Steps 6 and 7 are swapped against
the list below: upstream `a6xx_hw_init` writes `RBBM_SECVID_TRUST_CNTL` only after `a6xx_cp_init`.
The linux-firmware images (`a660_gmu.bin` sha256 `8acab7b4…`, 55252 bytes: 15 blocks, 11 descriptors, ITCM
0x1dc, memory 0xd4c8 at GMU 0x4000, two DTCM blocks; `a660_sqe.fw` `d222f3fe…`, 43292 bytes) pass step 0 and
run through steps 0-9 against the fakes (`Q8B_GPU_FW=<dir>`, test skipped without it).
Page permissions follow upstream: ring and memptrs privileged (`CP_APRIV_CNTL = 0x6e`: RBFETCH, RBPRIVLEVEL,
RBRPWB, CDREAD, CDWRITE), the SQE image read-only but unprivileged (its instruction fetch is not an APRIV
access; `adreno_fw_create_bo` sets no `MSM_BO_MAP_PRIV`). The fake CP refuses to start otherwise.
Step 10 (added 2026-12-20, beyond the original list): a real ir3 compute shader. `cs_iota`
(`malum-air2v3d/tests/air/cs_iota.ll`, `out[i] = i*3+7`) is compiled by air2ir3 and committed as
`malum-kext/gpu_iota_cs.inc` (`gen_gpu_cs.py`; a test regenerates it when `AIR2IR3_BIN` is set). `gpu_a690_cs`
builds the dispatch IB after Mesa's computerator (A6XX with LPAC, FD690 magic registers, driver params and
immediates, one R32_UINT buffer UAV, `CP_EXEC_CS`); `tests/gpu_a690_cs_ref.cpp` compares every word against
Mesa's generated a6xx headers (`MESA_SRC`), which caught `SP_CS_CONST_CONFIG.CONSTLEN` being in units of four
vec4. Shader, descriptors and IB are mapped read-only and unprivileged, the output read-write. The fake CP only
models the plumbing (IB, register writes, descriptor, page rights); the shader cores need the board.
Step 11: `cs_saxpy` (`y[i] = alpha*x[i] + y[i]`, alpha in a Metal constant buffer that ir3 pushes into c4)
exercises float FMA, two UAVs and the pushed-UBO path (indirect `CP_LOAD_STATE6` constants, as
`ir3_emit_user_consts`); x = i, y = 1, alpha = 2.5 keep every result exact, and the kernel builds and checks
them as binary32 bit patterns (no FPU in the kext). On a failed step from 4 on, both SMMU context banks' FSR
(and FAR/FSYNR0 on a fault) are logged.
Step 12: the first draw. `gpu_a690_draw` builds a sysmem IB the way turnip's r3d blit path does on an A6XX
(CCU into sysmem mode, `tu6_sysmem_render_begin`, `r3d_dst_buffer`, `r3d_common`, `r3d_setup`, one RECTLIST of
two auto-index vertices) and ends with `PC_CCU_FLUSH_COLOR_TS` and a wait for idle; `tests/gpu_a690_draw_ref.cpp`
rebuilds every word from Mesa's headers. `vs_rect` (vertex id -> (id*32, id*32, 0, 1), viewport transform and
clipping off) and `fs_green` (constant (0, 1, 0, 1)) come from air2ir3 (`gpu_rect_vs.inc`, `gpu_green_fs.inc`);
the target is 32x32 linear RGBA8 UNORM, so every pixel must read 0xff00ff00 exactly. Shaders and IB are
read-only unprivileged, target and flush timestamp read-write unprivileged. The IB starts with turnip's
one-time `tu_init_hw` / `tu6_init_static_regs` state for FD690 (cache invalidate, all state groups dirty, magic
and fixed registers); left out are the border-color bases (nothing samples) and the draw-state disable (no draw
states are used). On failure the log counts green and untouched pixels and reports the CCU timestamp. The fake models only the plumbing (registers, shader identity, pixels landing at the CCU flush).

Spike order (each step logs `[Q8B-GPU] step N ...` and returns cleanly on failure):
0. Thermal gate: run only if the stub/boot log shows the fan path (G1a) or the bundle sets a clock limit; otherwise log `[Q8B-GPU] skipped: no cooling evidence` and return.
1. G11/readiness gate: only read documented gpucc/GDSC ranges, verify power-state bits; compare with the stub's post-EBS G11 line.
2. CX GDSC enable and poll; clock roots/branch minimum per completed spec.
3. GPU SMMU: choose either validated bypass or ported stage-1 tables; document SID/mask and fault behavior.
4. Load `a660_gmu.bin`, place blocks per GMU memory layout, initialize HFI and start; bounded boot/init polls.
5. Load `a660_sqe.fw` (SQE payload from file offset 4).
6. (Built as step 7, after CP init as upstream.) Secure branch: when no zap carve-out exists on Q8B, apply the reviewed gated `RBBM_SECVID_TRUST_CNTL = 0` fallback (upstream standard zap-less path, `a6xx_gpu.c:1499-1520`) and log that this bypasses the secure-firmware gate.
7. (Built as step 6.) CP initialization, ring setup and SQE/CP start.
8. Submit a minimal PM4 stream that writes a unique sentinel/fence value into a mapped BO.
9. Read back/verify the GPU-written value, confirm B2B ordering/fence ack, then leave the board in a documented state (no teardown guarantee yet).

Acceptance gate **G-A690**: physical Q8B UART log shows all steps up to 9, GPU-written sentinel/fence value is distinct from CPU-written initialization, timeouts/fault paths are bounded, and repeated runs behave consistently. Without this log/readback, no claim of A690 GPU execution is allowed. QEMU checks only that no `[Q8B-GPU]` string/log occurs without the boot-arg; QEMU has no A690 model. Board failures stop the pipeline and retain GOP fallback.

### P3 — Minimal kernel service and headless user-space runtime

Kernel files (post G-A690):
- New cohesive `malum-kext/gpu_a690_*.{hpp,cpp}` modules (hardware init, firmware/HFI, ring/submit, BO/SMMU, fences, recovery/service), each under 1,000 lines.
- Register classes in `malum_q8b_entry.cpp` before other stages; use `mod_load_begin`/`mod_load_end` and `CustomMetaClass` patterns from `nvme_core.cpp`/`vma2_kpi.hpp`; use existing `IOGPU`/`IOAccelerator` KPI hooks only when the service ABI is defined.
- Keep `display_q8b.cpp` and `iomfb_pi5.cpp` untouched by GPU code (the latter is already over 1,000 lines).

Tasks:
- Define a narrow kernel-user ABI: BO alloc/free/map/IOVA, submit ring/IB, fence wait/query, status/timeout/reset. Validate all handles, offsets, lengths, permissions, ownership and integer overflow; reject stale/invalid requests explicitly.
- Implement bounded waits, cleanup on every failure, no partial leaks, and a documented reset/recovery policy. If interrupts are needed, add a narrowly scoped KPI rather than polling forever; until then keep polling bounded.
- Build a user-space runtime/daemon architecture modeled on Malum's Pi 5 split (`malum-metal/malum_gpu_proto.h`, `malum-metal/rwa`, `malum-metal/drm-xnu` patterns) but with A690-side PM4/source knowledge. Do not copy V3D command or shader tables.
- Shader path: reuse MIT AIR front-end tooling (`malum-metal/air/` and related tools) -> Mesa NIR -> IR3 for A6xx. Handle unsupported AIR/Metal constructs with explicit diagnostics; do not use captured WindowServer shaders as a general compiler. Mesa freedreno/ir3/Turnip's A690 support is a compiler reference; its DRM/MSM userspace dependency is not assumed inside stock macOS. AIR front-end/version facts and the A6xx gap list: [2026-12-19-metal-air-toolchain.md](../../research/2026-12-19-metal-air-toolchain.md). Backend choice (Mesa ir3 / Turnip FD690, userspace daemon, offline-first; `nak` does not exist in Mesa) and integration sketch: [2026-12-19-nir-a6xx-backend.md](../../research/2026-12-19-nir-a6xx-backend.md).
- First offscreen test: compile a small shader/command stream, submit to A690, write results into a BO, copy/read back, and compare pixels/checksums against a software reference. Add negative tests for invalid BO/offset, timeout, forced hang and recovery.

Acceptance gate **G-User**: GPU-produced output differs from CPU-written/stale/zero buffers and matches a software reference over multiple inputs; cleanup/timeout tests pass; no WindowServer claim yet. Cumulative first headless A690 execution/offscreen milestone is an indicative 1-3 person-months of engineering on top of the existing scaffolding (~2-5k new/changed LOC), excluding hardware availability and board-failure loops.

**P3 progress (host-tested; 2026-12-20):** `gpu_a690_vm` (a client's TTBR0 address space:
generation-tagged handles, guard page after every buffer, busy until the address space's last submission,
deferred close, quarantine on flush timeout), `gpu_a690_queue` (all-or-nothing validation, table switch per
client change, bounded waits, fail() after a hang, retire_vm before a client's tables go) and
`gpu_a690_service` (clients, the msm parameter/flag subset Turnip needs at start: GPU_ID 690, CHIP_ID
0x06090000, GMEM 4 MiB at 0, VA range; GEM new/info/close, submit, wait; zombie clients until their table
switch completed). The ABI follows the msm UAPI subset (research A5: Turnip's msm backend needs GET_PARAM
GPU_ID/CHIP_ID/GMEM_SIZE/GMEM_BASE/FAULTS, GEM_NEW/INFO/CLOSE, GEM_SUBMIT, WAIT_FENCE, SUBMITQUEUE_NEW/CLOSE;
relocs are done in user space). Since then in the kext (Q8B build, untested on hardware): `gpu_a690_uc` (the
method table: GET_PARAM, GEM_NEW/INFO/CLOSE, SUBMIT, WAIT; exact argument counts; waits drop the lock between
polls; nothing waits under the lock, a CPU table switch with the GPU busy is kAgain at once), `gpu_a690_accel`
(`MalumA690Accelerator` IOService + `MalumA690UserClient`: one IOLock, buffers as wired
IOBufferMemoryDescriptors mapped by clientMemoryForType(type = handle), write-combined unless CPU-cached,
client page tables from uncached 64 KiB chunks), the spike handoff (`gpu_spike::Handoff`, only from a run that
stopped at step 9: steps 10-12 leave unprivileged buffers in the kernel half), and a watchdog (no fence progress
for 5 s with work outstanding: hang, waiters get kIo; clients with work outstanding are banned, their task may not
reconnect; the queue re-arms if the fence still catches up, at most 3 times, then stays stopped until a reset).
SCM aperture: the Q8B EL2 stub passes on exactly the aperture call and its availability query (`q8b_scm.h`,
encoding from mainline `qcom_scm.h`/`qcom_scm-smc.c`); boot-arg `malum_gpu_cp_switch=1` asks for it and, if
TrustZone accepts, lets the CP switch tables on the ring. Host evidence: spike scenario
`service_on_bringup` (a client IB fetched and run through its own TTBR0 after the fake bring-up; a write into
its read-only IB page faults). Board check: boot-args `malum_gpu_spike=9 malum_gpu_cooled=1 malum_gpu_accel=1`,
then `malum-xlate/q8b/a690_probe` (CP_MEM_WRITE through a client buffer, read back).
Turnip shim (`malum-vk/malum_msm.{h,c}`, IOKit backend `malum_msm_iokit.c`): the msm commands Turnip's msm
backend issues (GET_PARAM with VA_START/VA_SIZE hidden so Turnip keeps kernel addresses, GEM_NEW/INFO/CPU_PREP/
CPU_FINI/MADVISE/close, mmap tokens, GEM_SUBMIT split into ≤16-IB kernel submissions, WAIT_FENCE, submit queues,
binary syncobjs emulated in user space) on this method table; host evidence `tests/malum_msm_driver.cpp` end to end
through the real method table, service and fake CP. Empty submissions (Turnip signals syncobjs with them)
take the newest issued fence. Wired into the real Turnip for macOS: `malum-vk/libdrm_malum.c` is the libdrm
subset Turnip, Mesa's sync provider and the Vulkan runtime call (one render node, `/dev/null`; each open file
description gets its own connection, marked `O_NONBLOCK` so a reused descriptor number is recognised);
`malum-vk/turnip/0001-turnip-on-malum-macos.patch` (Mesa pin 8deb2050) lets libdrm on Darwin, maps buffers
through `drmMalumMap`, drops placed mappings, links weak entrypoints with `-undefined dynamic_lookup`, and reads
the cache line size from `hw.cachelinesize` (XNU traps EL0 reads of CTR_EL0: SIGILL without it);
`malum-vk/turnip/build_turnip_macos.sh` builds it reproducibly (libdrm 2.4.124 headers, sha256-pinned).
Host evidence: `tests/turnip_smoke.c` drives the real Turnip ICD (instance, "Turnip Adreno (TM) 690", device,
allocate/map/remap, empty submit, fence, and a vkCmdFillBuffer command buffer whose IB reaches the fake ring)
through libdrm_malum on the real service/queue/ring code and the fake
CP (`build_turnip_macos.sh --fake`); `tests/libdrm_malum_driver.cpp` covers descriptors and return conventions.
Board check: `turnip_smoke` next to the two dylibs (all three in the gpu-accel bundle's TrustCache); on the
board the fill is read back (16384 words).
GPU reset (host-tested, 2026-12-21): after a declared hang the glue runs the reset under the lock: Service
`reset_begin` (everything after the reached fence is lost: poll/wait report kIo for good, the fault count tells
Turnip its device is lost), the spike's `recover` (`gpu_spike_recover.cpp`: Linux's a6xx_recover/
a6xx_gmu_force_off order for an A690 — SQE halt, GMU keepalive/interrupts off, RPMh TCS idle, AHB fence,
CM3_SYSRESET, GBIF halt, RBBM_SW_RESET_CMD, RSC off, clocks off, CX GDSC collapse with 1 s — then steps 2-9
again on the same DMA memory and the same stream-match registers, the fence word left at the last issued
fence), then `reset_done` (Queue::restart: empty table current, zombies go). At most kMaxRevives resets per
window; a failed reset is final (reboot). With the CP switch the SCM aperture is asked again. Host evidence:
spike scenarios `recovery_after_hang` (a job that never finishes, the reset, the lost fence kIo, the culprit
banned, a new client's IB runs) and `recovery_failure_is_reported` (the GMU does not come back), service
scenario `reset_after_hang`, gpucc `branch_disable`/`gdsc_off`; 16 mutations caught. Not board-verified: a Q8B
Linux user reported the GPU staying dead after a hang. hw_init now writes Linux's UCHE trap/write-through base
and write range max (top of the TTBR1 half; PDDRMmsm's values sat at the top of the TTBR0 half, below every
kernel-half address). After review: each reset's lost fence range is kept (up to 8, oldest merged), and the
spike's handoff stays off the SMMU from the start of a recovery until it succeeded (flush skipped, CPU table
switch refused); no new clients after a failed reset.
After research R1 (answered 2026-12-21, recherche-2/R1-gpu-reset-ANTWORT.md, checked against Linux v7.4-rc7):
the order matched Linux except two points, both changed and host-tested (`recovery_after_hang` checks the order,
`recovery_gx_stuck_on` the GX that does not drop): the core reset line `RBBM_SW_RESET_CMD` is released after its
100 us, and GX is collapsed (GDSCR 0x100c bit 0, PWR_ON gone within 500 us) and clamped (0x1508 bit 0) before CX,
as Linux's gxpd put; the re-run releases the clamp and the collapse vote once CX is up (a6xx_gmu_resume's gxpd
get). R1.3: the GPU SMMU loses all state with CX, which the re-run's step 3 rewrites. R1.6: the Q8B "GPU stays
dead" report (2026-10-02) fails at GMU firmware init and OOB, so a failed reset staying final is the right policy.
Left as refinements: TCS4-9 in the RPMh check, the RSC bit-16 timeout, a CX collapse confirmation.
Open, in order: board evidence (LIESMICH steps 9-12) for bring-up, service, Turnip and the reset; draws and
dispatches through Turnip on the board (research R2: UBWC parameters, MSM_PARAM_TIMESTAMP, protected magic
registers, deqp subset); interrupt-driven fences and fault interrupts (R3); GPU perf votes and GPU thermal instead
of the fixed level 8 (roadmap area 11, R5.4); P4 gets a plan of its own after R4. Roadmap:
[2026-12-21-q8b-roadmap.md](2026-12-21-q8b-roadmap.md). Also open: board evidence for the CP-side switch
(`malum_gpu_cp_switch=1`; the perf-counter clear Linux adds is in the ring sequence since 2026-12-20).

### P4 — Stock macOS Metal/WindowServer endpoint

Host-verified plug-in contract (IOGPU/IOAccelerator discovery incl. the `AppleParavirtGPU` platform-device precedent, `_MTLDevice` vs `IOGPUMetalDevice` integration modes, Tier-1 feature gating, `AIRNT*` compiler-plug-in path, headless `MTLCopyAllDevices` milestone chain): [2026-12-19-metal-plugin-contract.md](../../research/2026-12-19-metal-plugin-contract.md).

Tasks:
- Provide an IOGPU/IOAccelerator-compatible service publishing `MetalPluginName`/`MetalPluginClassName`/`IOAcceleratorTypes`, using Malum's Pi 5 stack as the template (`malum-kext/malum_v3d_service.cpp`, `malum-metal/MalumV3DMetal.m`, `build_metal_bundle.py`, `malum-xlate/trustcache.py`). These are architectural templates; V3D code does not transfer.
- Build an A690 Metal plug-in bundle and trust-cache entry; never replace Apple's stock Metal/WindowServer binaries.
- Implement enough A690 resource/render/compute/blit/scanout behaviour for stock WindowServer and a minimal set of real apps. Keep unsupported features as explicit errors, not silent zero output or a fake compiler.
- Integrate Q8B display scanout only after a working GPU path. PureDarwin's `sc8280xp_dpu.c`/display spec is reference for inherited scanout and register experiments; X13s timings are not Q8B timings and DPU/mode-setting remains a separate bring-up.
- Measure performance only against a defined baseline and retain raw results; do not call a displayed image or a single app "full Metal support".

Acceptance gate **G-Metal**: physical Q8B logs show stock WindowServer discovering/loading the plug-in, A690 executing its commands, pixels matching expected content across multiple WindowServer/app cases, unsupported features reported, and repeatable boot/stress tests. Until then the honest status is headless/GOP only.

## 4. Effort estimate (indicative, not commitments)

| Milestone | Rough effort | Main uncertainty |
|---|---|---|
| P0 contracts/spec fixes | 1-3 days | Correctness of existing G11/spec facts |
| P1 host-tested SMMU/GMU/PM4 extraction | 2-4 weeks | Ability to isolate PureDarwin logic from DRM/LinuxKPI |
| P2 board ABI/firmware + gated spike to sentinel/fence | 2-4 person-months incl. board debug loops | Q8B power/clock/SMMU/GMU unknowns and hang behavior |
| P3 minimal service + headless offscreen shader/readback | cumulative roughly 4-10 person-months | Recovery, timeouts, AIR->NIR->IR3 coverage |
| P4 usable stock WindowServer/Metal desktop | roughly 10-25+ person-months, ~15-40k+ LOC; full route A comparable to 12-30+ person-months | Private IOGPU/Metal SPI, compiler coverage, display/DPU, stability |

All ranges assume physical Q8B access and working firmware. They are not schedule promises; failure at G11 or G-A690 stops the plan at the fallback with the blocking step recorded.

## 5. Risks, decisions and licensing boundaries

- **Q8B hardware gate:** no GPU evidence exists. G11 and G-A690 must be user-run board evidence; X13s specs, host tests and QEMU never establish GPU execution.
- **EL2 vs Gunyah (decided):** Malum needs EL2 (port spec G1); the loader leaves Gunyah itself if the firmware keeps EL1. Kext code runs at EL1. Consequences to handle: the ADSP/fan needs qebspil (G1a), and whether the zap shader can be loaded through SCM PAS without Gunyah is open, so the gated upstream zap-less path is the plan until then.
- **Thermal:** no GPU load without cooling evidence (fan via ADSP, G1a) or a clock limit; see spike step 0.
- **Security-sensitive bypasses:** `RBBM_SECVID_TRUST_CNTL=0` strips firmware integrity enforcement; SMMU bypass removes translation/protection. Both require explicit disclosure, boot-arg gates, failure returns and later removal/replacement criteria.
- **Power/bandwidth:** who votes CX/GX rails and bus bandwidth on Q8B is unresolved; HFI bandwidth 0 may work only because the bootloader left bandwidth on, or may hang/throttle. Test under sustained load.
- **Recovery:** no reset/reclaim path exists yet; design timeout, fault decoding, cleanup and recovery before exposing the driver to apps. Upstream Linux/Mesa findings and a recommended polling-only minimal design: [2026-12-19-gpu-hang-recovery-research.md](../research/2026-12-19-gpu-hang-recovery-research.md).
- **Private Metal stack:** IOGPU/IOAccelerator/Metal SPIs are private and macOS-version-specific; third-party plug-ins are possible but require signing/trust cache. A general A690 shader compiler/bridge is still required, not just captured WindowServer shaders.
- **Provenance:** preserve `MPL-2.0 OR BSD-2-Clause OR MIT` notices for copied PDDRMmsm files and record source commit/paths. Do not copy unlicensed specs verbatim, external drm-kmod code with unverified provenance, Linux GPL kernel code, GPL Adreno tables or undistributed KDK headers. Qualcomm/linux-firmware blobs are external user inputs and must never enter the repository.

## 6. Verification boundaries

| Environment | What it can prove | What it cannot prove |
|---|---|---|
| Host tests/sanitizers | parsing, PM4/register encoding, SMMU table math, BO/fence state machines, error paths | Any GPU register access, GMU boot, pixels, timing |
| `--compile-only --synthetic-kpi` | Kext compiles under `-Werror` and fits size budgets | Runtime behavior |
| QEMU `qemu_xnu.py` | Gate absent/present logging policy, DT fixups, no GPU strings without boot-arg | Any A690 execution (no GPU model) |
| Physical Q8B board | G11 state, GMU/HFI boot, CP sentinel/fence readback, timeouts, offscreen pixels, WindowServer output | Only the tested board/firmware/OS build |
| X13s/PureDarwin evidence | Hardware hints and reference sequences | Q8B execution, stock macOS Metal |

No claim of GPU support may be based on host tests, QEMU, X13s logs, or a screenshot alone.

## 7. First actions

1. Apply P0 corrections to the Q8B plan/spec and record the security/SMMU/firmware-transport decisions.
2. Start P1 with SMMU-500 page-table logic and register/PM4 helpers under host tests; do not touch Q8B hardware until the spec is complete.
3. Have the user run/record G11 + `probe.txt`/firmware DTB facts on Q8B, then implement P2 behind `malum_gpu_spike`.

## 8. Addendum 2026-12-19: PDDRMmsm audit against upstream (dated snapshot)

Audit note: [2026-12-19-pddrmmsm-a690-audit.md](../../research/2026-12-19-pddrmmsm-a690-audit.md)
(read-only verification against PureDarwin commit `6c726b7` and torvalds/linux master). Result:

- **Confirmed:** GMU start sequence value-for-value (`CM3_BOOT_CONFIG=2`, `HFI_SFR_ADDR=0x06090000`,
  GBIF_QSB = `a640_gbif`), RSCC/PDC init, `sProtect[32]`+extra decode exactly to `a690_protect_regs`,
  CP halt ≙ `bus_halt`, SQE 4-byte skip, chip identity from DT/platform data (not a register read),
  GMU memory layout, absence of any recovery path.
- **Correction 1:** `a6xx_rm.c` no longer exists upstream; its content lives in `a6xx_gpu.c`,
  `a6xx_gmu.c` and `a6xx.h`.
- **Correction 2:** the GPU SMMU-500 (`qcom,sc8280xp-smmu-500`) is handled by `arm-smmu.c` +
  `arm-smmu-qcom.c` (`qcom_adreno_smmu_500_impl`), not by `arm-smmu-v3.c`.
- **Correction 3:** the `RBBM_SECVID_TRUST_CNTL = 0` zap-less fallback is upstream **standard** behaviour
  (`a6xx_gpu.c:1499-1520`), not an experimental PDDRMmsm trick; PDDRMmsm's hard failure is the deviation.
  The security-disclosure obligation remains.
- **Correction 4:** PDDRMmsm's non-cacheable SMMU walks (TCR `0x80100010`) deviate **from** upstream:
  upstream uses coherent WBWA/IS walks on SC8280XP because `gpu_smmu` is `dma-coherent`; PDDRMmsm's NC
  choice was justified by observed FSR `0x80000402` faults and must stay documented as a
  hardware-observed deviation.
- Remaining deltas (documented, not correctness issues): OOB XML bits 18/26 stale (code uses 30/31),
  PDC sequencer ucode/sleep-wake TCS omitted, hardcoded GBIF_SCACHE/firmware/`PWR_COL_CP_MSG` values
  (X13s path), no RPMh/ICC votes, polling instead of interrupts.

The inline edits in §2/§3/P1 implement corrections 3 and 4; corrections 1 and 2 are reference fixes for
future work.

## 9. Addendum 2026-12-19 (later): review against the built boot path

Checked against `q8b-port` @ `8b104be` and upstream `a6xx_catalog.c` `[oss]`. No GPU code changed.

- **Firmware names confirmed `[oss]`:** upstream's A690 entry uses `a660_sqe.fw` (SQE), `a660_gmu.bin` (GMU)
  and `a690_zap.mdt` (zap), with `ADRENO_QUIRK_HAS_CACHED_COHERENT | ADRENO_QUIRK_HAS_HW_APRIV`. The cached-coherent
  quirk supports correction 4 (coherent walks are upstream's default).
- **G11 is not measured by the probe on the Q8B.** The loader reads the gpucc GDSC words only at `CurrentEL == 2`.
  Since `ad5061a` the Q8B's UEFI is known to run at EL1 under Gunyah (EL2 only after `ExitBootServices`), so the
  probe prints `G11 not checked` (the same holds for the probe's G8/G9 reads). P0 Task 6 therefore cannot take G11
  from `probe.txt`. The state that matters is the one after `ExitBootServices` anyway, because the firmware may
  drop GPU rails or bandwidth votes there. Proposed: read the gpucc GDSC words (CX `+0x1540`, GX `+0x100c`, nothing
  else) in the EL2 stub after `ExitBootServices`, like its SMMU reports, before any GPU spike.
- **Thermal gate for the spike.** On the EL2 path the fan service runs only if qebspil starts the ADSP (port spec
  G1a). `malum_gpu_spike` must run only with G1a confirmed on the board, or with a CPU/GPU clock limit, never
  unattended without cooling evidence.
- **"EL2 vs Gunyah" (§5) is decided:** the Malum design needs EL2 (port spec G1); the loader leaves Gunyah itself
  if the firmware keeps EL1. Still open: whether the zap shader can be loaded through SCM PAS without Gunyah. Until
  that is known, the gated upstream zap-less path (`RBBM_SECVID_TRUST_CNTL = 0`) remains the plan.
- **Kext size:** the q8b kext is ~61 KB today, well inside the RX `0x6f000` budget named in P2/P3.
