# Q8B HDMI sound: what the first board logs say, and the first test

Continues `2026-12-22-q8b-hdmi-audio-stack.md`. Evidence: the UART logs of the board day 2026-12-23 (not in the
repository). No audio code has run on the board.

## Shown by the logs

| Precondition | State |
|---|---|
| ADSP | Never started: every loader run says `G1a skipped: no \malum\qebspilaa64.efi, the DSPs stay off`. |
| G9 for the audio stream `0xc01` | Never read. The firmware runs the loader at EL1, so its `apps_smmu` report ends with `not checked`; only the EL2 stub sees the SMMU, and it looks at the USB gadget's stream only. |
| Writes to `apps_smmu` | Work and hold after ExitBootServices: `usb SID 0x820 S2CR[6] TYPE translate -> bypass`. The firmware leaves streams *translated*, so `0xc01` cannot be assumed to bypass. |
| PCIe SMMU | `bypass`. A different SMMU; it says nothing about audio. |
| Picture | GOP 3840x2160 is the only mode offered. The TV shows the macOS desktop, so DP2 is scanning out. |
| Memory for XNU | Starts at `0x140f04000`, above 4 GiB. The DSP takes 32-bit addresses. |

No log has a DP register, a display clock or an SMEM line: neither the display nor the ADSP probe was run.

## Gaps closed offline (host-tested)

1. **No memory the DSP can address.** The kext asked XNU for a buffer below 4 GiB. XNU owns none on this board, so
   `malum_q8b_audio=1` would have ended there. `make_bundle.py --hdmi-audio` now makes the loader reserve 16 KiB
   below 4 GiB and pass it in `/chosen/malum-audio`. An older loader refuses such a bundle (`unknown fixup kind`).
2. **Stream `0xc01`.** The kext reads its route, switches its group to bypass, or claims a free group if none
   matches, reads it back, and refuses to start otherwise.
3. **Clock evidence.** Before the first DisplayPort access the kext walks `GCC_DISP_AHB`, the MDSS power domain and the
   DP2 clocks in the order in which each makes the next readable, and stops at the first that is off.
4. **Link rate.** It was guessed from 60 Hz, wrong for 4K at 30 Hz. The refresh rate is now measured with the DPU's
   frame counter; 60 Hz is only the fallback when the firmware left that counter off.
5. `malum_q8b_audio=2` runs all these checks without writing a register.

## Still assumed

- qebspil can start the ADSP on this firmware, where EL2 appears only during ExitBootServices.
- TCSR mutex 3 and the IPCC block are on. Linux gives neither a clock or a power domain.
- The ADSP accepts the short graph (no volume, MFC or logger modules) and 10 ms periods.
- The CH7218A passes audio on without set-up: Linux drives it as a bridge without configuration.
- The TV accepts 48 kHz 16 bit stereo; the EDID is not read.

## Board test

Use the loader and the bundles built from this branch; keep the working stick or SSD bundle to go back to. TV on and
showing the picture before power-on. Every bundle: the flags of the working desktop bundle plus `--hdmi-audio` and
the `--extra-args` below. A step counts only if its line appears; otherwise stop and keep the log.

| # | `--extra-args` | Go on if the log says | It can stop the board at |
|---|---|---|---|
| 1 | `malum_q8b_audio=2`, without `dsp-stick/` | `HDMI audio buffer 0x...` (loader), every `check:` clock `on`, `check done: display on, buffer present` | the clock reads, then the first `dp2` read; the last line names the register read before |
| 2 | `malum_q8b_audio=2 malum_adsp_probe=1`, with `dsp-stick/` copied to the boot volume | `G1a qebspil resident`, then `probe done: adsp alive` | ExitBootServices (qebspil starts the DSPs there); the probe itself only reads RAM |
| 3 | `malum_q8b_audio=2 malum_adsp_probe=1 malum_adsp_link=1` | `link done: APM ready` and `check done: ... DSP link ready` | the TCSR mutex or IPCC, right after `probe done` |
| 4 | `malum_q8b_audio=1 malum_adsp_probe=1 malum_adsp_link=1` | `G9 stream 0xc01 now: bypass`, `ready for macOS`, `DP audio packets on` | the DP register writes; a wrong value costs picture or sound, not the bus |

After step 4: `system_profiler SPAudioDataType` lists the device, `afplay /System/Library/Sounds/Ping.aiff` plays.

- `refused: unknown link rate`: set `malum_q8b_dp_rate` to 1620, 2700, 5400 or 8100. `check: dp2` has the numbers.
- `refused: main link not up`: the firmware leaves `ready` bit 0 clear; send the `dp2` line.
- The DSP plays (`ready for macOS`) and the TV is silent: the DisplayPort half; send the `dp2` line.
- `failed` with a DSP step name: the graph; the Linux capture (`2026-12-22-q8b-golden-capture.md`) shows the full one.

## Step 2 on the board (2026-12-24)

qebspil printed `Starting remoteproc` for the ADSP and the CDSP and no error; the probe said `no slave-kernel entry`
for both, unchanged for 10 s. That is not "not booted" (`no SMP2P item`): both items 443 and 94 carry `$SMP`, so
both DSPs most likely ran as far as SMP2P. Nobody had written the apps side (items 429/432), which Linux's `smp2p`
driver creates; a DSP speaking SMP2P version 1 adds its entries only after that (`smp2p.c`: only version 2 lets an
early-started processor write them before). Assumed, not shown: the version, and that nothing but the DSPs writes
items 443 and 94.

Facts from qebspil's source (commit 8e4d9e6):

- It never reads the SCM results, only the protocol's status, so a TrustZone refusal would be silent.
- It does not wait after `auth and reset` (the stall is on an error path it cannot reach).
- It votes through the firmware's PIL proxy protocols when it loads and never drops the vote.
- The stick's driver starts remoteprocs without `qcom,broken-reset`, which `dsp.dtb` does not set.

ExitBootServices is called twice (stale map key); qebspil's start ran once, in the second call. The ADSP file on the
stick is linux-firmware's (build of 2026-08-19); Radxa's image ships a newer one (2026-09-16). Both are ELF32 `.mbn`
with 32 MiB of relocatable segments for the 32 MiB carve-out.

## Next board test

New kext (this branch), same loader, same `dsp-stick/`. The probe now logs each DSP's SMP2P item and crash reason,
and with `malum_adsp_smp2p=1` it writes item 429 and rings the ADSP before it waits.

| # | `--extra-args` | Expected | It can stop the board at |
|---|---|---|---|
| 2a | `malum_q8b_audio=2 malum_adsp_probe=1 malum_adsp_smp2p=1` | `adsp smp2p item: version 1 ..., 0 of 16 entries`, `smp2p: item 429 written, ADSP rung`, `entry "slave-kernel" 0x00000006` or `adsp at N ms: ready`, `probe done: adsp alive, cdsp not up` | the first TCSR mutex or IPCC access, after the line `smp2p: writing item 429 ...` |
| 3, 4 | as above (`malum_adsp_link=1` includes the SMP2P step) | as above | |

- `no SMP2P item (not booted)`: the DSP did not start; build qebspil with its SCM results printed.
- `crash reason: ...`: it started and crashed; the text says where.
- Item there, 429 written, still no entry and no crash reason: send the `smp2p item` lines (version, pids, flags).
- Control, if the first line is in doubt: the same bundle without `qebspilaa64.efi` must say `no SMP2P item`.

If step 2 does not get past ExitBootServices, remove `malum\qebspilaa64.efi`: the board then starts as before. On a
volume with a `trial.bin`, name the driver `malum\trial-dsp.efi` instead: it then runs with the trial bundle only, and
the next start is without it.

## Steps 2a, 3 and 4 on the board (2026-12-25)

qebspil was built with its SCM results printed. Each step started once as a trial; the next start was the usual one.

- **SCM:** all three calls for both DSPs return `Success, results 0x1 0x0 0x0`. The ADSP runs after that, so a first
  result of 1 is not a refusal here; the note on the diagnostic patch that any nonzero value is one is wrong.
- **2a:** both DSPs speak SMP2P version 1, features 0x1, with no entry. After item 429 and the doorbell the ADSP had
  `ready handover` (0x00000006) within 500 ms and three entries (`smp2p`, `rdbg`, `slave-kernel`). It was waiting for the
  apps side. The CDSP, which got no item 432, stays without an entry.
- `crash reason: SFR Init: wdog or kernel error suspected.` stands there for the running ADSP too: not a crash.
- **3:** `link done: APM ready` after 200 ms, one query, one answer.
- **4:** `start device graph` came back with status 1, three runs out of three, while the DisplayPort controller's audio
  was only switched on once the graph played. Linux switches it on in prepare, before the start. In that order:
  `DP audio packets on (rate 8100 ...)`, `playing`, `ready for macOS`; macOS lists HDMI as its default output at
  48 kHz, and `afplay` returns 0.

Open: who runs the fan while the ADSP is up, and how it is with the ADSP's fan service; sound over a longer time.

### Videos in Safari did not play

Safari asks for buffers of 4096 frames (85 ms). coreaudiod then wants a real-time thread with a computation of 1,200,000
ticks, 50 ms at 24 MHz but 62.5 ms at this board's 19.2 MHz, and XNU's limit is 50 ms: measured, 960,000 ticks are
accepted and 960,001 are not. The kext now raises that limit at boot (`malum-kext/rt_quantum.hpp`; the variable is
found by `malum-kext/kpi_rt_quantum.py`). After that a device test with 512, 2048 and 4096 frames started each time.
