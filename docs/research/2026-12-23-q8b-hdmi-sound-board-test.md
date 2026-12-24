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

If step 2 does not get past ExitBootServices, remove `malum\qebspilaa64.efi`: the board then starts as before. On a
volume with a `trial.bin`, name the driver `malum\trial-dsp.efi` instead: it then runs with the trial bundle only, and
the next start is without it.
