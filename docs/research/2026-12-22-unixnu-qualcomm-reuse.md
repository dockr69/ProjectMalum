# UniXNU: Qualcomm code we can reuse for the Q8B (2026-12-22)

UniXNU (github.com/UniXNU/UniXNU, BSD-2-Clause-Patent, ~3.9k stars, active daily) boots stock iOS/iPadOS and
macOS 27.3 on non-Apple ARM64 hardware through UEFI, mostly Qualcomm Snapdragon tablets and phones (SM7250,
SM8550, SM8650, SM8750). Same approach as our Q8B port (UEFI loader, EL2, kext drivers on stock XNU), same SoC
family as the SC8280XP. Read-only clones for review: `~/Downloads/fremd-unixnu/` (outside the repo, untrusted:
nothing built or run from there). No firmware is in the repositories checked.

Nothing below is copied into Malum yet. Each piece needs a review against the SC8280XP (Linux `sc8280xp.dtsi`,
our golden capture) before it is ported; BSD-2-Clause-Patent needs its copyright notice kept (THIRD_PARTY_NOTICES).

## HDMI audio: the transport we are missing

UniXNU-sheng (SM8550, `package/`) has the whole ADSP audio transport in C/C++, about 2,200 lines:

| File | Lines | What it does | Our gap |
| --- | --- | --- | --- |
| `AdspFirmware.c`, `AdspProbe.cpp` | 182 + 704 | ADSP firmware authentication (PAS over SCM), memory below 4 GiB, start | ADSP bring-up |
| `QcomSmem.c` | 112 | SMEM item lookup | we only probe SMEM read-only (`q8b_adsp_probe.cpp`) |
| `QcomSmp2p.c` | 125 | SMP2P ready/crash notifications | missing |
| `QcomGlink.c` | 453 | GLINK channels and intents over the ADSP mailbox | missing |
| `ShengAudioReach.c/.h`, `ShengGpr.h` | 581 + | GPR framing, APM readiness, graph open/configure/prepare/start/stop/close, memory maps, PRM clocks | missing |
| `ShengAudioService.cpp`, `hal/ShengAudioPlugIn.c` | 175 + | kernel user client and a macOS CoreAudio HAL plug-in | upstream now has an IOAudioFamily engine instead |

Their porting notes (`UniXNU/docs/porting/audio.md`) list the traps: period buffers below 4 GiB with the stream
index in the upper word, streams in SMMU pass-through, PRM clock IDs (not DTS indices), keep granted GLINK intents,
and a 24 MHz CoreAudio timebase (the SC8280XP counter is 19.2 MHz).

For HDMI the endpoint differs: the SC8280XP sends HDMI audio out of `DISPLAY_PORT_RX` (DP controller audio
packets) rather than a codec over SoundWire/I2S. `ShengDp.cpp` (1,875 lines) drives DisplayPort but has no audio
part, so the DP audio registers and the graph for `DISPLAY_PORT_RX_2` come from the golden capture.

Plan: ADSP start + SMEM/SMP2P/GLINK + GPR/APM from sheng, the macOS side from upstream's `hdmi_audio_engine.cpp`
(IOAudioFamily, hardware-independent), the DP-RX graph and DP audio registers from the Radxa Linux capture.

Taken so far (`malum-kext/qcom_unixnu/`, host-tested in `tests/test_qcom_unixnu.py`, not yet in the kext build):
`QcomSmem`, `QcomSmp2p`, `QcomGlink`, `ShengGpr`, with two hardening changes against an ADSP that rewrites shared
memory (GLINK keeps its own FIFO index privately; SMEM bounds the free marks each time). Next, after the board
shows the ADSP alive (gate G1a): the kext glue (map SMEM at 0x80900000, the hardware mutex, the IPCC doorbell),
then `ShengAudioReach` for the graph, cross-checked against caihong's `PadAudioReach.c`.

## Other pieces

- `breezeczz/NativeIOA2Audio`: pure-kernel `IOAudio2Device` for iOS/iPadOS 27 (`audiomxd`). Not for macOS.
- `breezeczz/UniXNU-caihong`: a second AudioReach backend (`PadAudioReach.c`), a cross-check for sheng's.
- `UniXNU/GopFramebuffer`: GOP framebuffer as MobileFramebuffer (we have our own in `display_q8b.cpp`).
- `UniXNU/Adreno740` (MIT): native A740 GPU kext (GMU, CP init, firmware). Newer Adreno than our A690 (A6xx), but
  the GMU/CP bring-up order is a reference for `gpu_*`.
- `UniXNU/DarwinBoot`: their UEFI loader (BSD-2-Clause-Patent).
- `yzddmr6/onepluspad-2pro-macos` (Snapdragon 8 Elite, license NOASSERTION: do not copy without checking).

## Upstream forks (2026-12-22)

All 42 forks of Cam396/ProjectMalum were fetched and compared against every upstream branch. What upstream has
not taken: `geerlingguy/pr/iomfb-skip-unchanged` (Pi 5 IOMFB compositor, not our CPU path) and
`geerlingguy/altra-target` (an Ampere Altra UEFI target, 484 lines, earlier than our Q8B loader). The rest
(daemon diet, NVMe queue, add-on slot, kext flags) is already upstream.

Decisions: the IOMFB skip is not taken (it changes `iomfb_pi5.cpp`, which the Pi 5 build shares, needs the
texture write generation from `fb67fd4` and a lock-seed KPI, and our CPU compositor does not bump the seed; wait
for upstream). From the Altra loader the idea of checking the payload against the firmware was taken: our loader
now logs whether the bundle's GICR range lies inside the firmware DT's (`G8 GICR ... MISMATCH`).
