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

## Shortcuts worth taking

- **Golden capture.** Radxa's own Linux image (`~/Downloads/radxa-work/image.img`, kernel 7.0.11) plays HDMI
  audio on this board. Booting it once from USB with GLINK/GPR tracing (`dyndbg` for `qcom_glink_native`,
  `apr`, `audioreach`, plus the `rpmsg` tracepoints) records the exact packet sequence for layers 3-6. Replaying a
  known-good sequence is far less risky than deriving the graph from the topology alone.
- **Fixed graph first.** One sample rate (48 kHz), one format (S16LE stereo), one route (DISPLAY_PORT_RX).
  The topology parser (layer 6) can come after the first sound.
- **Polling before interrupts.** IPCC can be polled in the first version; the GIC wiring comes later.

## Order

0 is on the board tomorrow (`bundle-q8b-adsp-probe.bin`). Then 2 and 3 host-side, the golden capture on the
board, then 4-6 against the capture, 7 next to the display work (R9), 8 last. The AirPlay receiver needs
WindowServer first (see `2026-12-22-q8b-windowserver-cpu-path.md`); audio is the second gate, not the first.
