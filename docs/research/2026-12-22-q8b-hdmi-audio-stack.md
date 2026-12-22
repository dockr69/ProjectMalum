# Q8B HDMI audio: the stack between macOS and the TV (scoping, 2026-12-22)

HDMI sound on the Q8B leaves the SoC through DisplayPort controller 2 and the CH7218A DP-to-HDMI bridge. The
audio samples reach the DP controller only through the LPASS audio DMA, which the SC8280XP gives to the ADSP:
`sc8280xp.dtsi` has no `lpass-cpu` node, and Linux drives HDMI audio as the AudioReach port
`DISPLAY_PORT_RX` (104) inside the ADSP (research R11). So every layer below runs before the first sample plays.
Line counts are Linux's (mainline in `recherche-2/work/linux`), as a size guide only; nothing here is copied.

| # | Layer | Linux reference | Lines | Host-testable | Board evidence needed |
|---|-------|-----------------|------:|---------------|-----------------------|
| 0 | ADSP running (qebspil at ExitBootServices) | `remoteproc/qcom_q6v5_pas.c` | - | yes (q8b_smem, done) | `[Q8B-ADSP] probe done: adsp alive` |
| 1 | IPCC doorbell to/from LPASS (polling first) | `mailbox/qcom-ipcc.c` | 380 | register model | doorbell reaches the ADSP |
| 2 | SMEM allocation of items 478/479 (APPS side) | `soc/qcom/smem.c` `qcom_smem_alloc` | ~150 of 1306 | yes, extends q8b_smem | partition accepts the items |
| 3 | GLINK over SMEM: FIFOs, version, channel open, intents | `rpmsg/qcom_glink_smem.c`, `qcom_glink_native.c` | 385 + 1986 | yes, scripted remote | channel `adsp_apps`/GPR opens |
| 4 | GPR packet router (AudioReach) | `soc/qcom/apr.c` (GPR half) | ~350 of 722 | yes | APM answers a ping/version |
| 5 | PRM: LPASS clock and power votes for DP audio | `qdsp6/q6prm.c` | 255 | yes | clocks granted |
| 6 | APM graph: DISPLAY_PORT_RX path from the board topology | `qdsp6/q6apm.c`, `audioreach.c`, `topology.c` | 1052 + 1626 + 1466 | yes (parse `SC8280XP-Radxa-Dragon-Q8B-tplg.bin`) | graph opens and starts |
| 7 | DP controller audio block (SDP/infoframe, audio enable) | `gpu/drm/msm/dp/dp_audio.c` | 377 | register model | TV reports a PCM stream |
| 8 | macOS side: IOAudioEngine kext over the APM shared-memory buffer | upstream `malum_hdmi_audio` (Pi 5) as the template | - | engine logic | sound from the TV |

Estimated own code: 4,000-5,000 lines, most of it host-testable against a scripted ADSP before the board answers.

## State (2026-12-22, evening): layers 2-4, 6 and 7 written, host-tested only

- `malum-kext/q8b_adsp_link.*`: SMEM items, GLINK, GPR, APM readiness. Wired to `malum_adsp_link=1`.
- `malum-kext/q8b_dp_play.*`: opens, configures, maps, prepares and starts the graph, feeds a ring of buffers and
  takes everything down again. Called by layer 8 (below) with `malum_q8b_audio=1`. No board has run it.
- Layer 5 is not needed for HDMI: in Linux only the analogue codec macros request PRM clocks
  (`sc8280xp.dtsi`, users of `q6prmcc`); the DisplayPort route has none.

The route in Radxa's topology file (facts read from it; the file is not in this repo):

| Subgraph / container | Direction | Capability | Modules (instance) |
|---|---|---|---|
| `0x4004` MultiMedia4 | 2 | 2 | shared memory `0x6030`, PCM decoder `0x6031`, PCM converter `0x6032`, volume `0x6033`, MFC `0x6034`, logger `0x6035` |
| `0x4014` DISPLAY_PORT_RX_2 | 1 | 3 | logger `0x6140`, DisplayPort sink `0x6141` (module `0x07001069`) |

`q8b_dp_play` leaves out volume, MFC and loggers and connects the converter straight to the sink. If the DSP
refuses that on the board, add them back in this order; the golden capture shows Linux's full version.

### Layer 7: `malum-kext/q8b_dp_audio.*`

`enable(bus, channels, lane_mbps)` sets up the five audio packet types (stream, timestamp, infoframe, copy
management, ISRC), the ACR rate select and the safe-to-exit level, then sets the audio enable bit; `disable(bus)`
clears that bit. `q8b_audio_kext.cpp` calls both when the DSP's graph starts and stops. Offsets, values and order are Linux's
(`dp_reg.h`, `dp_audio.c`, `dp_utils.*`); the link region `0x0ae9a400` is the third `reg` entry of
`displayport-controller@ae9a000`. It writes nothing unless the main link is enabled, out of reset and ready for
video.

- **Lane count:** read from the controller (`CONFIGURATION_CTRL` 0x008, bits 5:4 = lanes - 1).
- **Link rate:** a parameter. No register in `dp_reg.h` states it; MVID/NVID (0x010/0x018) is the pixel clock divided
  by the link clock, so it gives the rate only once the pixel clock is known. `rate_at_60hz()` takes the rate at which the
  running mode has 60 Hz. That is an inference: 30 Hz at 2700 looks like 60 Hz at 5400. The log shows the result and
  the registers; boot-arg `malum_q8b_dp_rate=1620|2700|5400|8100` overrides it.
- **Differs from Linux:** `MAINLINK_LEVELS` keeps its bits 31:12, which Linux clears; an unknown rate or three lanes
  is refused, where Linux falls back to a default.

Only the board can show: whether UEFI leaves `MAINLINK_READY` bit 0 set while it scans out (otherwise `enable`
refuses), whether the lane field and the link clock are as Linux would leave them, whether audio also needs the
`MAINLINK_CTRL` flush mode (bits 24:23) that Linux sets with the video stream and this code leaves alone, and
whether the bridge and the TV then report a PCM stream. The `malum_disp_probe=1` dump of `dp2.link` shows
the registers in question.

Open before the first sound:

1. **SMMU route of the audio stream.** The DSP reads the ring as `apps_smmu` stream `0xc01`. The EL2 stub only
   opens the USB gadget's stream. The loader now logs the route of `0xc01` in its G9 lines; if it says `translate`
   or `fault`, the stub needs a bypass for it as well. Do not start the graph before that is known.
2. **Layer 7**, the DP controller's audio packets: written and connected, never run on a board. If the link rate
   is inferred wrongly (above) or the packets are refused, the DSP plays and the TV stays silent.
3. **Layer 8** on the board; written, see below.

## State: layer 8 written, core host-tested, never run on a board

Upstream's engine (`hdmi_audio_engine.cpp`) is reused: `q8b_audio_kext.cpp` implements the interface of
`hdmi_audio_internal.hpp` over the DSP instead of the Pi's DMA. The only changes to shared files are the sample
offset and the manufacturer's name, both behind `MALUM_Q8B`; the Pi 5 kernelcache is byte-identical.

- `malum-kext/q8b_audio_out.*` (no kernel calls): keeps the graph playing, in silence without a stream. A macOS
  stream joins and leaves the running graph, so starting one never waits for the DSP.
- A period belongs to the DSP from hand-over to return. Each returned one (480 frames, 4 of them) is filled with what
  macOS wrote 1920 frames ahead of the play position, hence the sample offset of 2400 frames (50 ms).
- Position: returned periods plus time, at most half a period past the one playing, never past what was handed over.
- Faults (refused or misordered period, none for 200 ms, no answer in 2 s) take the graph down; it is tried again
  after 1, 5 and 30 s. A dead link or a buffer the DSP may still hold is final. Meanwhile macOS plays on by the
  engine's software clock.
- `q8b_dp_play` now maps the ring rounded up to 4 KiB as Linux does: Linux keeps to steps of 480 frames, which never
  fill whole pages in a queue this short.

Boot-args: `malum_adsp_probe=1 malum_adsp_link=1 malum_q8b_audio=1`, **not before point 1 is answered `bypass`**.
Layer 7 is called from `dp_controller_audio()` in `q8b_audio_kext.cpp`.

Only the board can tell: whether the DSP accepts the short graph and 10 ms periods, when it returns a period relative
to the sound (a constant offset between sound and picture), and the real load on the 2 ms polling thread. The device
is published whether or not a TV is connected, and its formats are assumed, not read from the EDID.

## Shortcuts worth taking

- **Golden capture.** Radxa's own Linux image (`~/Downloads/radxa-work/image.img`, kernel 7.0.11) plays HDMI
  audio on this board. Booting it once from USB with GLINK/GPR tracing records the exact packet sequence for
  layers 3-6: `malum-xlate/q8b/q8b_golden_capture.sh`, guide in `2026-12-22-q8b-golden-capture.md`. Replaying a
  known-good sequence is far less risky than deriving the graph from the topology alone.
- **Which route is HDMI.** Radxa's UCM profile (`ucm2/Qualcomm/sc8280xp/Dragon-Q8B-HiFi.conf` in the image) names
  device `HDMI2` "HDMI playback": mixer `DISPLAY_PORT_RX_2 Audio Mixer MultiMedia4`, PCM device 3, jack
  `DP2 Jack`. `HDMI0`/`HDMI1` are the two Type-C DisplayPort outputs (`DISPLAY_PORT_RX_0`/`_1`, PCM 1/2).
- **Fixed graph first.** One sample rate (48 kHz), one format (S16LE stereo), one route (DISPLAY_PORT_RX).
  The topology parser (layer 6) can come after the first sound.
- **Polling before interrupts.** IPCC can be polled in the first version; the GIC wiring comes later.

## Order

0 is on the board tomorrow (`bundle-q8b-adsp-probe.bin`). Then 2 and 3 host-side, the golden capture on the
board, then 4-6 against the capture, 7 next to the display work (R9), 8 last. The AirPlay receiver needs
WindowServer first (see `2026-12-22-q8b-windowserver-cpu-path.md`); audio is the second gate, not the first.
