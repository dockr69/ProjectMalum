# Adreno 6xx GPU hang recovery/reset — upstream Linux, Mesa and community findings

Research snapshot, 2026-12-19. Purpose: inform the Malum kernel GPU service design
(milestone P2/P3 of `../superpowers/plans/2026-12-19-pddrmmsm-q8b-gpu-port.md`) with the
established facts about how Adreno 6xx (specifically A690 on SC8280XP / Radxa Dragon Q8B)
hang detection, recovery and page-fault handling actually work upstream, and what the
userspace (Turnip) contract is. This is a record of desk research, not active guidance and
not hardware evidence.

Method: source reading of torvalds/linux master as of Dec 2026 (commits through
2026-10-29 visible; fetched via git.kernel.org cgit `plain/` URLs), a sparse clone of
Mesa from gitlab.freedesktop.org (vulkan/runtime, src/freedreno), and community/forum
sources. Line numbers cited below are from that Linux master and may drift.

Evidence tags used throughout:

- **[oss]** — established from open source; file/path/commit cited.
- **[forum]** — forum post, mailing-list patch, vendor doc or blog; cited, but not
  independently verified against source or hardware.
- **[open]** — unresolved, uncertain, inferred, or explicitly not verifiable from desk
  research.

No hardware exists for this research. Nothing below is hardware-verified.

## 1. Hang detection: what triggers recovery

### 1.1 The hangcheck timer (the primary, timer-driven trigger)

[oss] `drivers/gpu/drm/msm/msm_gpu.h:237-238`: `DRM_MSM_HANGCHECK_DEFAULT_PERIOD` is
500 ms, halved to 250 ms when a progress callback exists; `DRM_MSM_HANGCHECK_PROGRESS_RETRIES`
is 3.

[oss] `drivers/gpu/drm/msm/msm_gpu.c:654` `hangcheck_handler`: compares the ring's current
memptr/fence against `fctx->last_fence`. If unchanged, calls `made_progress()`, which uses
`gpu->funcs->progress` if set. For A6xx that is `a6xx_progress`
(`drivers/gpu/drm/msm/adreno/a6xx_gpu.c:2416`), which compares IB1/IB2 base/rem and the
ROQ (ring orderer queue) available count — i.e. it checks whether the GPU is consuming
commands, not merely whether a fence fired.

[oss] After `DRM_MSM_HANGCHECK_PROGRESS_RETRIES` consecutive no-progress checks, the
hangcheck timer queues `recover_work`.

[oss] Malum relevance: PDDRMmsm is polling-only (`RBBM_INT_0_MASK=0`, no interrupt KPI;
see `2026-12-19-pddrmmsm-a690-audit.md` §4.6). The hangcheck-timer trigger is the only
detection mechanism directly portable to Malum without new kernel infrastructure.

### 1.2 Interrupt-driven triggers (all three exist upstream; none available to Malum today)

[oss] `RBBM_HANG_DETECT` interrupt → `a6xx_fault_detect_irq`
(`a6xx_gpu.c:1821`). This bails out early if `RBBM_STATUS3.SMMU_STALLED_ON_FAULT` is set
(a stalled GPU is not a hung GPU; see §3).

[oss] GMU watchdog bite (`WDOG_BITE`) → `a6xx_gmu_irq` (`a6xx_gmu.c:38-50`).

[oss] GMU firmware fault, HFI packet `CM3_FAULT` → `a6xx_hfi_irq` (`a6xx_gmu.c:62-77`).

[oss] Both GMU paths call `a6xx_gmu_fault` (`a6xx_gmu.c:22`), which sets `gmu->hung = true`,
deletes the hangcheck timer, and queues `recover_work`.

[open] Whether Malum could poll the equivalent status registers (RBBM hang-detect status
bits, GMU HFI fault status) instead of taking interrupts is an inference, not established
upstream behavior. Upstream uses interrupts for all three; a polling design would need its
own negative tests to confirm the status bits latch correctly without an IRQ handler.

## 2. Recovery/reset sequence

### 2.1 `recover_worker` — the generic orchestrator

[oss] `msm_gpu.c:464-591` `recover_worker`:

1. Finds the hung submit(s) on the ring.
2. Increments `queue->faults` / `vm->faults` and the global `gpu->global_faults` counter.
3. If the VM is user-managed (VM_BIND) and not `vm->managed`, marks the VM unusable
   (`msm_gem_vm_unusable`).
4. Logs the offending task, captures crashstate/devcoredump.
5. Advances the hung ring's fence by 1 (so waiting fences fire as failed/complete rather
   than hanging forever).
6. Calls `gpu->funcs->recover` (for A6xx: `a6xx_recover`).
7. Retires the submits, then replays remaining submits, skipping IBs that reference
   buffers of unusable VMs.

[oss] Ordering is deliberate and load-bearing:

- Commit `b303e1d528` "Recover HW before retire hung submit": retiring before recovery is
  unsafe because freeing the BOs can cause GPU page faults while the GPU is still running.
- Commit `4876b39165`: replay skips IBs for unusable VMs.
- Commit `01a0d6cd70` "drm/msm: always recover the gpu" (2026-02-10): previously recovery
  could be skipped when the ring looked idle, which left the GPU hung. Recovery must not be
  conditional on apparent liveness.

### 2.2 `a6xx_recover` — the A6xx-specific reset

[oss] `a6xx_gpu.c:1569-1643` `a6xx_recover`:

1. If the GX power domain is on, halt SQE: write `REG_A6XX_CP_SQE_CNTL = 3`.
2. Set `a6xx_gpu->hung = true`; disable autosuspend.
3. `bus_halt` + `sw_reset` **only if** `gmu_wrapper` or RGMU is present. A690 has neither
   (`gmu_is_wrapper=false`; `adreno_has_rgmu` is a612-only), so this branch is skipped on
   the target chip. [oss — catalog/audit facts in `a6xx_catalog.c` and the PDDRMmsm audit]
4. Force the CX power domain to collapse: `dev_pm_genpd_synced_poweroff(gmu->cxpd)` with a
   wait for the `pd_gate` completion; 1 s timeout logs "cx gdsc didn't collapse".
5. `pm_runtime_get_sync`, then `msm_gpu_hw_init` (full re-init), then `hung = false`.

[oss] `msm_gpu_hw_init` (`msm_gpu.c:160`) is gated by `needs_hw_init`; it re-runs the
chip's full `hw_init` (register restore, CP/ring re-setup).

[oss] `a6xx_gpu_sw_reset` (`a6xx_gpu.c:2122`): writes `REG_A6XX_RBBM_SW_RESET_CMD` with
write+readback and a 100 µs assert; skipped for A610/A8xx ("11nm chips have hw issues with
the reset line"). Applies to A690.

### 2.3 GMU restart

[oss] `a6xx_gmu_stop` (`a6xx_gmu.c:1513`): if `gmu->hung`, take `a6xx_gmu_force_off`;
otherwise graceful shutdown.

[oss] `a6xx_gmu_force_off` (`a6xx_gmu.c:1145`): keepalive off, `hfi_stop`, disable GMU
IRQs, SPTP disable, gemnoc workaround, `rpmh_off`, fence status clear, `CM3_SYSRESET = 1`,
`bus_halt`, `sw_reset`, `rpmh_stop`.

[oss] `a6xx_gmu_resume` (`a6xx_gmu.c:1332`): `hung = false`; clocks to known rates (core
200 MHz / hub 150 MHz); secure init; initial bandwidth vote; GMU IRQs; **always
`GMU_COLD_BOOT` for non-legacy A6xx** — the code comment states "Warm boot path does not
work on newer A6xx GPUs"; then `a6xx_gmu_fw_start`, `a6xx_hfi_start`, enable HFI fault
IRQ, set frequency, clear boot bandwidth.

[oss] `a6xx_gmu_fw_start`: pulses `CM3_SYSRESET`, then polls
`REG_A6XX_GMU_CM3_FW_INIT_RESULT` at 100 µs intervals with a 100 ms timeout. Commit
`ba970587a0` raised this from 10 ms to 100 ms; Rob Clark's commit message notes kgsl uses
100 ms "from which point things go south" — i.e. a GMU firmware init timeout is treated as
catastrophic/unrecoverable, not retryable.

[open] The exact runtime-PM callback wiring that invokes `funcs->pm_resume`
(`a6xx_gmu_pm_resume`) for a6xx was not traced: the only caller of `funcs->pm_resume`
found in the fetched sources is `adreno_recover` (legacy a2xx–a5xx, `adreno_gpu.c:717-732`).
For a6xx the sequence goes through `pm_runtime_get_sync(&gpu->pdev->dev)` inside
`a6xx_recover`. The sequence above is established; the precise callback registration is not.

### 2.4 Idle detection (used by recovery and teardown)

[oss] `_a6xx_check_idle` (`a6xx_gpu.c:118-153`): GPU is idle iff GMU reports idle
(non-wrapper), `RBBM_STATUS.CP_AHB_BUSY_CX_MASTER` is clear, and `RBBM_HANG_DETECT` is not
set in `INT_0_STATUS`.

## 3. A6xx page-fault handling (SMMU faults)

### 3.1 Fault path

[oss] SMMU fault → IOMMU fault handler → `msm_gpu_fault_handler`
(`drivers/gpu/drm/msm/msm_iommu.c:641`) → `adreno_smmu->get_fault_info`
(`qcom_adreno_smmu_get_fault_info`, `drivers/iommu/arm/arm-smmu/arm-smmu-qcom.c:125`:
reads FSR/FSYNR0/FSYNR1/FAR/TTBR0/CONTEXTIDR) → `a6xx_fault_handler`
(`a6xx_gpu.c:1760`, registered via `msm_mmu_set_fault_handler` at `a6xx_gpu.c:2785`) →
`a6xx_fault_block`, which decodes the faulting client from `mid` (0=CP, 4=CCU,
6=CDP Prefetch, 7=GMU; otherwise UCHE client via `REG_A6XX_UCHE_CLIENT_PF`).

[oss] `adreno_fault_handler` (`drivers/gpu/drm/msm/adreno/adreno_gpu.c:283`): on a fault,
disables stall-on-fault (`mmu->funcs->set_stall(false)`) and starts a 500 ms cooldown
(`stall_reenable_time`) so a fault storm does not livelock;
`adreno_check_and_reenable_stall` (`adreno_gpu.c:255`) re-enables stall later. Logs
ttbr0/iova/dir/type/source plus CP scratch registers. If `FSR.SS` (transaction stalled)
and no crashstate yet: captures devcoredump (`timer_delete` hangcheck,
`reinit_completion(fault_coredump_done)`, `msm_gpu_fault_crashstate_capture`,
`complete_all`). Returns 0, so the SMMU resumes the stalled transaction.

[oss] Stall implementation: `qcom_adreno_smmu_write_sctlr`
(`arm-smmu-qcom.c:108-123`) always sets HUPCF and sets CFCFG when stall is enabled;
`set_stall` toggles `SCTLR.CFCFG` (`arm-smmu-qcom.c:141`). Stall is enabled at attach
(`msm_iommu.c:820-822`).

### 3.2 Key structural fact

[oss] **Page faults do not directly trigger `recover_work`.** With stall-on-fault, the GPU
transaction stalls and is resumed after the handler returns (recoverable). Without stall
(HUPCF semantics), the GPU proceeds with a bus error. `RBBM_STATUS3.SMMU_STALLED_ON_FAULT`
suppresses hang-detect recovery while a fault is stalled (§1.2). Fault accounting still
increments the fault counters consumed by userspace (§4).

[oss] Malum relevance: PDDRMmsm's SMMU policy (bypass vs ported stage-1 tables, audit §8 /
plan P2 step 3) determines whether this machinery exists at all. In bypass mode there is no
translation, hence no SMMU faults, hence none of this path; a bad access becomes a raw bus
error. Any Malum fault handling must be designed around the chosen SMMU policy, not copied
from the stall-on-fault design.

## 4. Turnip / userspace recovery split

### 4.1 Turnip does no recovery

[oss] Turnip performs no GPU recovery itself. The Vulkan common runtime contract
(`src/vulkan/runtime/vk_device.h`): the `vk_device.check_status` hook is "called before
`vk_queue::driver_submit` and after every non-trivial wait operation"; the driver MUST call
`vk_device_set_lost()` if the kernel reports the device lost.

[oss] Turnip's msm backend: `msm_device_check_status`
(`src/freedreno/vulkan/tu_knl_drm_msm.cc:139-151`) reads `MSM_PARAM_FAULTS`. Kernel side
(`adreno_gpu.c:415-420`): that parameter is `gpu->global_faults + vm->faults`. Turnip
records the counter at device creation (`tu_knl_drm_msm.cc:101`); if it changed since, the
device is marked lost with "GPU faulted or hung".

[oss] A failed submit ioctl also marks the device lost ("submit failed: %m",
`tu_knl_drm_msm.cc:1286`).

[oss] Once lost: `tu_GetEventStatus` / `tu_GetQueryPoolResults` return
`VK_ERROR_DEVICE_LOST` (`tu_event.cc:81`, `tu_query_pool.cc:806`). The application must
recreate the logical device (per Vulkan spec, a lost `VkDevice` stays lost; the physical
device may be unaffected).

### 4.2 The kernel-side contract

[oss] For user-managed (VM_BIND) memory, an unusable VM makes
`msm_ioctl_vm_bind` return `-EPIPE` ("context is unusable",
`drivers/gpu/drm/msm/msm_gem_vma.c:1461-1462`). The design comment at
`drivers/gpu/drm/msm/msm_gem.h:140-155` is explicit: "We don't try to recover from such
failures... mapped to a VK_ERROR_DEVICE_LOST situation, where the logical device needs to
be re-created."

[oss] Contrast with KGSL: `kgsl_device_check_status` queries `KGSL_PROP_GPU_RESET_STAT`
per queue (`tu_knl_kgsl.cc:1953-1983`) — KGSL has per-context reset status. Upstream msm
exposes only the global fault counter. [oss]

[oss] The freedreno DRM/OpenGL frontend has no fault/lost handling at all. [oss]

[oss] `tu_cs_breadcrumbs.cc`: Igalia's 2022 debug-only UDP breadcrumb tool, described as a
"last resort when debugging unrecoverable hangs". [oss]

### 4.3 Summary of the split

[oss] Upstream design: kernel recovers the hardware and keeps the driver alive; userspace
detects "something faulted" via a monotonic counter, declares the logical device lost, and
the application recreates it. There is no transparent in-place recovery of a Vulkan
context. This is the single most important architectural fact for Malum's kernel-user ABI
design.

## 5. Known hard problems and limitations

### 5.1 Q8B: "GPU stays dead after a GPU hang" (hardware-tested, unresolved)

[forum] srx-nixos-hardware Q8B page
(https://srx.pages.srx.digital/srx-nixos-hardware/devices/radxa-dragon-q8b.html), tested
on hardware 2026-10-02: after a GPU fault on the Q8B, the GMU does not restart. Every
subsequent GPU job logs "GMU firmware initialization timed out" followed by "Timeout
waiting for GMU OOB set GPU_SET" until reboot. The upstream 10 ms → 100 ms GMU start
timeout change (since kernel 7.3) does not fix it. The observed trigger was a rusticl
sampler-less image read with Mesa 26.2.2; Mesa 26.3 a6xx/rusticl fixes prevent the
triggering fault. Their roadmap item: "find the upstream a6xx GMU recovery work for
SC8280XP".

[open] This is the most important single data point for Malum: on this exact board, the
upstream GMU-cold-boot recovery path has a documented failure mode where recovery does not
restore the GPU. Whether the root cause is GMU firmware, CX power-domain state, or the
fault itself is not established. Malum's recovery design must treat "recovery fails, board
needs reboot" as a documented, testable outcome, not an anomaly.

### 5.2 SC8280XP SMMU IRQ wiring claim (unverified, internally inconsistent)

[forum] gaokun-android vendor doc
(https://github.com/vahiru/gaokun-android/blob/main/docs/dev/gpu-turnip.md) claims the
SC8280XP `gpu_smmu` device-tree context IRQs (SPI 678/679) do not match the hardware
(claimed SPI 675/680, INTID 707/712 — the two claimed sets are internally inconsistent
under the standard SPI→INTID +16 mapping), producing a stall-on-fault deadlock: the SMMU
stalls the GPU transaction, no IRQ fires, the handler never runs, the CX master bus stays
blocked, the GMU cannot idle, and the recovery workqueue wedges. Claimed workaround:
clear CFCFG / set HUPCF. The doc also claims `gpu_smmu` reports NUMCB=8/16 in IDR1 but
only 2 context banks are implemented (accessing CB2+ raises a synchronous external abort).

[oss] Upstream `arch/arm64/boot/dts/qcom/sc8280xp.dtsi:3531-3569` declares `gpu_smmu`
with `#global-interrupts=2`, global SPI 672/673, context SPI 678-689 (14 context banks),
`dma-coherent`, power domain `GPU_CC_CX_GDSC`.

[open] The hardware-wiring claim cannot be verified from desk research and the source is
internally inconsistent. Treat as an unverified risk signal only. If true, it would mean
stall-on-fault is unusable on this SoC — which independently argues for Malum not
depending on stall-on-fault recovery.

### 5.3 Recovery/fault deadlock class (active upstream patch, Nov 2026)

[forum] lkml patch "[PATCH 1/4] drm/msm: don't wait for a fault devcoredump during GPU
recovery" (2026-11-01, https://lkml.iu.edu/2611.0/00588.html): `recover_worker` holds
`gpu->lock`; the fault handler does `reinit_completion(fault_coredump_done)` and then
blocks on `gpu->lock` for devcoredump capture; GMU wait loops in recovery wait unbounded
on `fault_coredump_done` → deadlock. Reported 3/3 stuck recoveries on OnePlus Pad 3
(Adreno 830) with a CP page fault within 2 s of "hangcheck recover!". Fix adds a
`recovery_in_progress` flag; `Fixes: 50a0b122cfc8`.

[oss] Related established code: `a6xx_gmu_set_oob` (`a6xx_gmu.c:412-474`) polls the
GMU2HOST_INTR_INFO ack at 100 µs / 10 ms; on timeout it waits on `fault_coredump_done` and
retries — the comment notes the GMU can be "temporarily wedged from pending faults...
taking a devcoredump". This unbounded-on-fault wait is the deadlock surface.

[oss] Lesson for Malum: recovery must never wait unboundedly on a completion that another
path can reset, and must not hold a lock across such waits. Every wait bounded, every
failure path documented.

### 5.4 IRQ storm during recovery

[oss] Commit `bc024d325e` "Fix IRQ storm during msm_recovery test": an error IRQ stays
asserted after a hang; the resulting storm can block the CPU core running hangcheck and
trigger the CPU watchdog. Fix masks error IRQs during recovery
(`priv->disable_err_irq`; debugfs knobs `disable_err_irq` and `hangcheck_period_ms`,
`drivers/gpu/drm/msm/msm_debugfs.c:369-373`).

[oss] Malum relevance: with polling-only there is no IRQ storm risk today, but this is a
concrete hazard to record for any future interrupt-KPI work.

### 5.5 Power-state loss between recovery attempts

[forum] Hibernation-restore RFC (Abel Vesa, 2026-11-03, kernelthread.org): after a power
cycle the GMU's RSC/PDC/secure-init/zap state is lost; resume must restart the GMU exactly
as after probe (see commit `491412dbdff3` "drm/msm/a6xx: Reset the GMU state when
restoring from hibernation").

[oss] Established code fact behind it: `a6xx_recover` forces a CX GDSC collapse/enable
cycle (§2.2), and GMU restart is always a cold boot (§2.3). Any Malum design that powers
down the GPU between uses must re-run the full GMU boot, not a partial resume.

### 5.6 What upstream does NOT have

[oss] No per-context/per-queue reset status on msm (that is KGSL; §4.2). [oss]
No preemption on A6xx (preemption is a7xx+; Turnip checks `chip >= 7 && has_preemption`).
[oss] No transparent context recovery — the contract is device-lost + recreate (§4).
[oss] No guarantee recovery succeeds on real hardware (§5.1). [oss]

## 6. Implications for Malum P2/P3

### 6.1 Recommended minimal recovery design (polling-only, A690)

Inference from the established facts above; not upstream code.

1. **Detection — fence-stall timeout via progress polling.** Mirror the hangcheck design:
   on every fence wait, compare ring progress (memptr/IB base/rem, ROQ avail — the
   `a6xx_progress` signals) against the last observed value; after N consecutive
   no-progress checks with a bounded deadline, declare a hang. This is the only trigger
   portable to polling-only (§1.1). Optionally also poll the RBBM hang-detect status bit
   and GMU fault status, but mark that as new, untested behavior (§1.2, [open]).
2. **Recovery sequence — mirror the upstream A690 path with bounded waits everywhere:**
   halt SQE (`CP_SQE_CNTL=3`) → GMU force-off (`CM3_SYSRESET=1`, bus_halt, sw_reset via
   `RBBM_SW_RESET_CMD` write+readback+assert) → CX GDSC collapse/enable (PDDRMmsm already
   has `gdsc_on` in `pd_msm_gpucc8280.c`) → full GMU cold boot (clocks to known rates,
   secure init, bandwidth, `a660_gmu.bin` load + `CM3_FW_INIT_RESULT` poll with a bounded
   ~100 ms timeout, HFI start) → full `hw_init` → ring/fence re-init. Skip the
   wrapper/RGMU branches (A690 has neither). Never attempt warm GMU boot (§2.3).
3. **Ordering and in-flight jobs.** Recover hardware before retiring/failing hung submits
   (commit `b303e1d528` rationale: freeing BOs under a running GPU causes faults). For
   Malum P3, do not replay anything: fail all outstanding submits with an explicit error,
   advance their fences so waiters do not block forever, and let userspace decide. There
   is no VM_BIND-equivalent to reason about; the simplest correct policy is "recovery
   kills all in-flight work".
4. **Userspace contract — monotonic fault counter + device-lost status.** Mirror
   `MSM_PARAM_FAULTS` semantics in the narrow kernel-user ABI the plan already requires
   (status/timeout/reset): a monotonically increasing fault counter plus a
   "recovery in progress / device lost" status. The runtime marks the context dead and
   recreates it; no transparent in-place recovery (§4.3). This matches the upstream
   philosophy quote in `msm_gem.h:140-155`.
5. **Deadlock hygiene.** Single-threaded recovery; no lock held across any wait; every
   wait bounded with a named timeout constant; recovery-failure path returns an explicit
   error and leaves the board in a documented state (§5.3, §5.4).
6. **SMMU policy interaction.** If P2 chooses SMMU bypass, there are no SMMU faults and
   none of the §3 machinery applies — a bad access is a raw bus error, detected only by
   the fence-stall timeout. If stage-1 tables are ported, a faulting job is a failed job:
   count it, fail it, do not attempt stall-on-fault recovery (§3.2, §5.2).

### 6.2 Explicit unsupported list for P2/P3

- Interrupt-driven hang/fault detection (no interrupt KPI; polling only). [oss basis]
- SMMU stall-on-fault recovery and devcoredump/crashstate capture. [oss basis]
- Per-context/per-queue reset status (KGSL-only feature). [oss basis]
- Preemption (a7xx+; A690 has none). [oss basis]
- GMU wrapper and RGMU reset paths (A690 has neither). [oss basis]
- Warm GMU boot (explicitly broken on newer A6xx upstream). [oss basis]
- Hibernation/suspend-resume GPU state restore. [forum basis]
- Submit replay after recovery. [design choice, §6.1.3]
- Any claim that recovery succeeds on Q8B hardware until board-tested (§5.1).

### 6.3 Risks carried into the design

1. **Q8B GMU-restart failure precedent (§5.1).** The single most likely failure mode:
   recovery runs, GMU firmware init times out, GPU stays dead. Design for it: bounded
   retries (or none), explicit "recovery failed — reboot required" outcome, and a negative
   test that forces a hang and observes the failure path. Do not present recovery as
   guaranteed.
2. **Recovery/fault deadlock class (§5.3).** Upstream is still patching this in Nov 2026.
   Malum avoids the specific bug by not having devcoredump, but the general rule stands:
   bounded waits, no unbounded completion waits, no locks across waits.
3. **Unverified SMMU IRQ wiring (§5.2).** If the gaokun claim is ever substantiated, it
   confirms stall-on-fault is unusable on SC8280XP; until then it is only a risk signal.
   Either way Malum should not depend on stall-on-fault.
4. **No RPMh/ICC votes in PDDRMmsm (audit §4.4).** Upstream recovery manipulates rpmh
   bandwidth/clock votes during GMU restart. Malum must keep clocks/bandwidth statically
   enabled (or implement its own votes) and document that assumption; the plan already
   flags HFI bandwidth 0 as an open risk.
5. **EL1 polling constraints.** All detection and recovery waits are polling loops in a
   kext; they must be bounded, must not spin unboundedly at DISPATCH_LEVEL, and must be
   testable via the plan's forced-hang/timeout/recovery negative tests (plan P3).

### 6.4 Honest verification statement

- No hardware was used. All [oss] claims are source-reading of Linux master (Dec 2026)
  and Mesa; they describe upstream code, not Q8B behavior.
- The SC8280XP SMMU IRQ-mismatch claim (§5.2) is unverified and internally inconsistent.
- The runtime-PM callback wiring for a6xx GMU restart was not fully traced (§2.3, [open]).
- The Q8B "GPU stays dead" report (§5.1) is hardware-tested by a third party but was not
  reproduced here; the deadlock patch (§5.3) and hibernation RFC (§5.5) are mailing-list
  items, not merged facts.
- Nothing in this document constitutes a hardware-verified recovery design; §6.1 is
  inference to be validated by the plan's board gates (G-A690, G-User) and negative tests.