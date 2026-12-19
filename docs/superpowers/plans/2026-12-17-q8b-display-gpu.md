# Q8B Display (GOP Desktop) and Adreno 690 Spike Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give WindowServer a working display on the Q8B by reusing Malum's `IOMobileFramebufferLegacy` driver on the firmware's GOP framebuffer (Stage 3a). Then run a bounded board spike that answers whether Malum can bring the Adreno 690 up from a kext at EL1 (Stage 3b).

**Architecture:**
- **3a:** Swap the two VideoCore calls in `iomfb_pi5.cpp`, the vsync wait and screen blanking, for hooks in its `Scanout` descriptor. A new `display_q8b.cpp` then feeds it the GOP framebuffer that the loader already reports, through a new `/chosen/malum-fb` DT node, with clock-paced frames and no mode setting.
- **3b:** First document the Linux power-up sequence and test it against what the probe reads on the board. Only then does a gated kext spike try to boot the GMU and the CP. It uses no zap shader: the EL2 overlay only deletes the zap-shader node from the DT; the kext at EL1
writes `RBBM_SECVID_TRUST_CNTL = 0` itself (upstream `hw_init`'s `-ENODEV` fallback).

**Tech Stack:** C++20 freestanding `malum-kext`, C11 loader, Python `unittest`, QEMU `virt` + edk2 `ramfb` (3a only). 3b is board-only: QEMU has no Adreno.

**Spec:** `docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md` (Stage 3) and `docs/research/2026-12-16-q8b-adreno-research.md`.

**Depends on:** `docs/superpowers/plans/2026-12-17-q8b-smmu-nvme.md`. Task 4 there provides the q8b kext target (`build_malum_kext.py --target q8b`, `make_bundle.py --kext`, entry `malum_q8b_before_find_bsd_root`). A full WindowServer test additionally needs a root filesystem, which is a follow-up to that plan.

## Global Constraints

- `AGENTS.md` applies: no fake success, bounded waits, files under 1000 lines, no unverified hardware claims, keep host, emulator and board evidence apart. `iomfb_pi5.cpp` is already 1157 lines: this plan must not make it longer.
- The Pi build stays behaviourally identical. Its `Scanout` hooks are the existing `mbox::wait_vsync` and `mbox::blank_screen`, with the same clock fallback.
- Commits carry the user's git identity, with no Claude/Anthropic mention and no trailers. Push only on request, to the `fork` remote.
- Board facts (firmware DTB):
  - `gpu@3d00000`, `qcom,adreno-690.0`: `kgsl_3d0_reg_memory` `0x3d00000`/`0x40000`, `cx_mem` `0x3d9e000`/`0x1000`, `cx_dbgc` `0x3d61000`/`0x800`.
  - `gmu@3d6a000`, `qcom,adreno-gmu-690.0`: `gmu` `0x3d6a000`/`0x34000`, `rscc` `0x3de0000`/`0x10000`, `gmu_pdc` `0xb290000`/`0x10000`. Power domains `cx` and `gx`.
  - `gpucc` (`qcom,sc8280xp-gpucc`) at `0x3d90000`/`0x9000`.
  - GPU SMMU (`qcom,adreno-smmu`, SMMU-500) at `0x3da0000`/`0x20000`. Stream IDs: GPU `0x0` and `0x1`, GMU `0x5`, mask `0xc00`.
  - MDSS0 `0xae00000`, with DP controllers `ae90000`, `ae98000` and `ae9a000` enabled.
- EL2 facts:
  - slbounce `sc8280xp-el2.dtso` disables `gpu@3d00000/zap-shader` ("We can't and don't need to use zap shader in EL2").
  - Upstream `a6xx_gpu.c` `hw_init` treats a missing zap shader (`-ENODEV`) by writing `REG_A6XX_RBBM_SECVID_TRUST_CNTL = 0x0`.
  - Remoteprocs (ADSP/CDSP) do not run at EL2 without qebspil, so USB-C DP alt-mode (pmic-glink) is unavailable.
- Firmware blobs (`a660_sqe.fw`, the GMU firmware) come from linux-firmware at build time under its Qualcomm licence. They are never committed.

## Review Focus

1. **The GOP buffer is not 32 bpp, or is absent** (headless boot, or a monitor attached later). `display_q8b` must log `[Q8B-DISP] no usable GOP framebuffer` and register nothing. WindowServer then runs headless, as on the Pi without HDMI. Task 2 adds `test_dt_malum_fb_zero_without_gop`, and the QEMU run without `ramfb` asserts the log line.
2. **The GOP stride is wider than width × 4** (common on real firmware). Every copy uses `stride`, never `width * 4`. Task 2's DT test uses stride 7680 for width 1800.
3. **Firmware DP scanout stops after `ExitBootServices`** (gate G6). 3a then shows a black screen with no error. The Q8B display start logs the first word of the framebuffer before and after a test write, so the UART shows the buffer is live memory. Only a person can confirm what the monitor shows, and the board checklist says so.
4. **Clock pacing drifts against the monitor's real refresh:** tearing, but no hang. `refresh_mhz` is 60000 unless the GOP mode says otherwise. Task 1 keeps the Pi's existing `fast_vsyncs` fallback logic for both platforms.
5. **The spike touches a GPU block whose clocks are off** and raises an external abort. Task 4 reads only the registers that Task 3's probe showed readable on this board, and every write step is gated by the boot-arg `malum_gpu_spike=N`, which stops after step N.

---

### Task 1: Hardware hooks in the IOMFB driver (Pi behaviour unchanged)

**Files:**
- Modify: `malum-kext/iomfb_pi5.hpp`. `Scanout` gains `bool (*wait_vsync)() noexcept;` (null means clock pacing only) and `bool (*blank)(bool off) noexcept;` (null means no-op).
- Modify: `malum-kext/iomfb_pi5.cpp`. It drops `#include "vc_mailbox.hpp"` and calls the hooks; it may not grow in lines.
- Modify: `malum-kext/display_bcm2712.cpp`. It fills the hooks with `mbox::wait_vsync` and `mbox::blank_screen`.

**Interfaces:**
- Produces: the two `Scanout` hook fields above, which Task 2 relies on.

- [ ] **Step 1:** Make the change.
- [ ] **Step 2: Verify:**
  - `python3 malum-kext/build_malum_kext.py --compile-only --synthetic-kpi` succeeds.
  - `grep -c mbox:: malum-kext/iomfb_pi5.cpp` gives `0`.
  - `wc -l malum-kext/iomfb_pi5.cpp` is ≤ 1157.
  - `python3 -m unittest discover -s tests` passes.
- [ ] **Step 3: Commit** `kext: IOMFB takes vsync and blank hooks from its display driver`.

### Task 2: GOP desktop driver for the Q8B (3a), proven under QEMU

**Files:**
- Modify: `malum-xlate/q8b/q8b_dt.py`. Add node `/chosen/malum-fb` with properties `reg` (`<base64 size64>`), `stride`, `width`, `height` and `depth`. They are filled by the existing `FIX_FB_BASE/SIZE/STRIDE/WIDTH/HEIGHT/DEPTH` fixups, so no ABI change is needed.
- Create: `malum-kext/display_q8b.cpp`, `display_q8b.hpp`
- Modify: `malum-kext/malum_q8b_entry.cpp` (calls the display stage after NVMe), `build_malum_kext.py` (`SOURCES_Q8B += ["display_q8b.cpp", "iomfb_pi5.cpp"]`)
- Test: `tests/test_q8b_stage1b.py` (`TestDt`)

**Interfaces:**
- Consumes: Task 1's hooks, and the q8b target from the NVMe plan's Task 4.
- Produces: `bool ravyn::display_q8b::register_display() noexcept`. It reads `/chosen/malum-fb` through the same IORegistry path as `nvme_q8b`, and refuses a zero base, a depth other than 32 or a stride below width × 4. It maps the buffer write-combined, attaches `IOBootFramebuffer` the way `display_bcm2712.cpp` does, and calls `iomfb::start`. The arguments are `double_buffered = false`, `flip = nullptr`, `wait_vsync = nullptr`, `blank = nullptr` and `refresh_mhz = 60000`. Physical size comes from a 96 dpi estimate. The manufacturer is `"QCM"` and there is no EDID.

- [ ] **Step 1: Write failing tests:**
  - `test_dt_has_malum_fb_node`: fixups land in `reg`/`stride`/`width`/`height`/`depth`, with stride 7680 for width 1800.
  - `test_dt_malum_fb_zero_without_gop`.
- [ ] **Step 2: Run them** (FAIL), implement the DT node, and run them again (PASS).
- [ ] **Step 3: Implement** `display_q8b.cpp` and the entry call.
- [ ] **Step 4: Run QEMU** with `qemu_xnu.py … --kext --cpus 1`. The default run has `ramfb`, so the GOP is present. Expected, in order:
  - `[Q8B-DISP] GOP <w>x<h> stride <s> @ <base>`;
  - `IOBootFramebuffer attached`;
  - `[MALUM-IOMFB]` start line;
  - the root-device wait, with 0 panics.

  Then run once with `ramfb` removed (new `qemu_xnu.py --no-gop`) and expect `no usable GOP framebuffer`.
- [ ] **Step 5: Docs.** Add a README board-checklist line ("after Stage 2 root: the desktop appears at the GOP resolution, CPU-rendered"). Update the spec's Stage 3a to "built, QEMU-tested up to service start; WindowServer needs the NVMe root".
- [ ] **Step 6: Commit** `q8b: GOP framebuffer as the IOMobileFramebuffer scanout (Stage 3a)`.

### Task 3: A690 bring-up write-up and gate G11 (read-only GPU state in the probe)

**Files:**
- Create: `docs/superpowers/specs/2026-12-17-q8b-a690-bringup.md`
- Modify: `malum-xlate/q8b/efi_loader.c` (`report_gpu`, probe mode only, after G9 and a log save), `q8b_layout.c` (pure decoder)
- Test: `tests/test_q8b_loader.py` (`TestGpuState`), `tests/q8b_layout_harness.c` (`gdsc` command)

**Interfaces:**
- Produces:
  - The write-up: an ordered list of register writes and polls that power the GPU from the state G11 reports to "GMU booted, CP running". Each entry cites the file and function in upstream Linux.
  - `uint32_t mq8b_gdsc_on(uint32_t gdscr)`: 1 when `PWR_ON` (bit 31) is set.

- [ ] **Step 1: Write the bring-up document** from these upstream Linux sources, recording the master commit used:
  - `drivers/gpu/drm/msm/adreno/a6xx_catalog.c`: the a690 entry, with exact firmware file names (SQE, GMU), `gmu_cgc_mode` and registers.
  - `a6xx_gmu.c`: `a6xx_gmu_resume`, `a6xx_gmu_fw_start`, `a6xx_rpmh_start`, HFI init.
  - `a6xx_gpu.c`: `hw_init`, the SQE load and the `-ENODEV` zap path.
  - `drivers/clk/qcom/gpucc-sc8280xp.c`: CX and GX GDSC offsets and the clocks the GMU needs.

  List every RPMh, interconnect or cmd-db dependency: who votes for the CX/GX rails and the bus bandwidth when Linux does it through `rpmh`/`interconnect`, and whether the GMU's own RSCC/PDC covers that. Each one becomes a named open question. Check whether PureDarwin's `PDDRMmsm/spec/a690-sc8280xp-bringup.md` is publicly readable; if so, compare and note its licence before quoting anything.
- [ ] **Step 2: Write a failing test**, `test_gdsc_on_bit` (`0x80000000` gives 1, `0x00000001` gives 0). Implement until it passes.
- [ ] **Step 3: Implement `report_gpu`.** At EL2 with a firmware DTB, read only the gpucc GDSC registers named in Step 1 and print `[Q8B] G11 gpucc CX GDSC=… on|off GX GDSC=… on|off`. Identity comes from the firmware DTB compatible (`qcom,adreno-690.0`), which is printed as well; no
chip-ID register is read (the spec's "GPU power state" section: upstream Linux reads none). Save
`probe.txt` before and after.
- [ ] **Step 4: Verify:** `qemu_smoke.py` gives `ALL PASSED`, with QEMU expecting `G11 not checked: no Adreno in the firmware DTB`. Unit tests pass.
- [ ] **Step 5: Commit** `q8b: A690 bring-up notes and gate G11 for the GPU power state`. Add the spec gate row and a README probe line.

### Task 4: Gated GPU spike in the kext (board only; decision gate)

Run this only after Task 3's G11 results from the board are in the spec.

**Files:**
- Create: `malum-kext/gpu_a690_spike.cpp`, `gpu_a690_spike.hpp` (q8b target only)
- Modify: `malum-kext/malum_q8b_entry.cpp` (runs only with `malum_gpu_spike=N`, N ≥ 1), `make_bundle.py` (`--gpu-fw DIR` puts `a660_sqe.fw` and the GMU firmware into a DT data node, with sizes checked against the Task 3 document)

**Interfaces:**
- Consumes: Task 3's ordered sequence.
- Produces: `void ravyn::gpu_spike::run(uint32_t last_step) noexcept`. Each numbered step logs `[Q8B-GPU] step N <name>: ok|FAIL <reason>` and stops at the first failure or at `last_step`. Every poll is bounded at 100 ms.

- [ ] **Step 1: Implement the steps from the Task 3 document, in this order:**
  1. CX GDSC and GMU clocks.
  2. GPU SMMU: `S2CR` `TYPE` = bypass for SIDs `0x0`, `0x1` and `0x5`, only if G9/G11 show them translating or faulting.
  3. GMU firmware load and start.
  4. HFI init acknowledged.
  5. GX power through a GMU out-of-band request.
  6. Confirm identity from the DT compatible `qcom,adreno-690.0`; no chip-ID register read (spec:
     upstream Linux reads none; the `0x06090000` value is a catalog constant written to `GMU_HFI_SFR_ADDR`).
  7. `RBBM_SECVID_TRUST_CNTL = 0`.
  8. SQE load and CP start.
  9. A one-packet ring that writes a fence value to memory, with the readback compared.
- [ ] **Step 2: Build check:** `build_malum_kext.py --target q8b --compile-only --synthetic-kpi` succeeds. The spike is not reachable without the boot-arg: `strings` on the built image shows the gate argument, and a QEMU run without it shows no `[Q8B-GPU]` line.
- [ ] **Step 3: Board runs**, done by the user, with `malum_gpu_spike=1` up to `=9`. Record each run's log in the spec's Stage 3b section, marked as board evidence.
- [ ] **Step 4: Decision, recorded in the spec.** If step 9 passes, write a separate plan for the full driver: a msm-compatible GEM/submit/fence ABI for `libdrm-xnu`, Mesa freedreno behind `malum_gpud`, and AIR → NIR → ir3, studied against PureDarwin `PDDRMmsm`. If it fails, record the failing step and the open question from Task 3 it maps to, and keep 3a as the display path.
- [ ] **Step 5: Commit** `q8b: Adreno 690 bring-up spike behind malum_gpu_spike (board evidence)`.

---

## Not in this plan

- **DPU/DP mode setting**, hotplug and a second display: 3a keeps the firmware's mode.
- **The full msm-style GPU driver**, the Mesa freedreno/turnip port and Metal on Adreno: a separate plan after Task 4's decision.
- **Video engine** (Venus needs the hypervisor or a proprietary `qcvss8280.mbn`), USB-C DP alt-mode (needs pmic-glink remoteprocs) and GPU frequency scaling.
