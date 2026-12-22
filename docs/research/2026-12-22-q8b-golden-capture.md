# Q8B golden capture: HDMI audio under Radxa's Linux (2026-12-22)

The HDMI audio stack (`2026-12-22-q8b-hdmi-audio-stack.md`) has to reproduce what Linux does between the CPU and
the ADSP: the GLINK handshake, the GPR packets of PRM and APM, and the DP controller's audio block. Radxa's
image plays HDMI audio on this board, so one recorded run under that kernel is the reference for layers 3-7.
This is how to record it on board day. Nothing here is committed from the board: the capture stays in
`~/Downloads/radxa-dragon-q8b/logs/` like the UART logs.

## What runs where

- **Board:** Radxa's Ubuntu image (`~/Downloads/radxa-work/image.img`, kernel `7.0.11-7-qcom`) booted from a USB
  stick or an NVMe, a TV on the HDMI port, Ethernet or a keyboard for a root shell.
- **Script:** `malum-xlate/q8b/q8b_golden_capture.sh`, POSIX sh, run as root. It needs only what the image has:
  tracefs, kprobe events (`CONFIG_KPROBE_EVENTS=y`), dynamic debug (`CONFIG_DYNAMIC_DEBUG=y`), the
  `qcom_glink` tracepoints, `amixer` and `speaker-test`.
- **Mac:** `malum-xlate/q8b/q8b_gpr_decode.py trace.txt` turns the trace into one line per GPR packet.

## What it records

| Part | How | For layer |
|------|-----|-----------|
| GLINK version handshake, channel opens, intents | `qcom_glink:*` tracepoints during an ADSP `remoteproc` stop/start | 3 |
| Every GPR packet sent | kprobes on `gpr_send_pkt`, `gpr_send_port_pkt` (packet in `x1`, first 1 KiB) | 4-6 |
| Every GPR packet received | kprobe on `apr_callback` (buffer in `x1`, length in `x2`) | 4-6 |
| Driver messages | `dyndbg` for `apr.c`, `qcom_glink_native.c`, `snd_q6apm`, `q6prm`, `q6apm_dai`, `q6apm_lpass_dais`, `snd_soc_sc8280xp`, `dp_audio.c` | 3-7 |
| A 440 Hz sine on HDMI | `speaker-test -D hw:<card>,3` with `DISPLAY_PORT_RX_2 Audio Mixer MultiMedia4` on | 6-7 |
| Static state | flattened DT, remoteprocs, clock/interconnect/regulator summaries, `amixer contents`, dmesg before and after, SHA-256 of the board firmware | all |

The HDMI route is the UCM profile's `HDMI2` device ("HDMI playback", PCM 3, `DP2 Jack`); the two Type-C
DisplayPort outputs are PCM 1 and 2. The symbols were checked in the image's `System.map`: `gpr_send_pkt`,
`gpr_send_port_pkt` (global) and `apr_callback` (static, not inlined); the arguments follow Linux's `apr.c`
(`apr_callback(rpdev, buf, len, priv, addr)`).

## Steps on board day

1. Boot the Radxa image, log in, and get a root shell (`sudo -i`). If the desktop is running, PipeWire may hold
   the HDMI PCM: `systemctl isolate multi-user.target` frees it (the script names the busy case).
2. Copy the script over (USB stick or `scp`) and run it with the TV on:
   `sh q8b_golden_capture.sh`. It takes about 15 s. Listen for the 440 Hz tone on the TV: that is the
   proof the reference path works on this board.
3. It prints `archive: /root/q8b-golden-<time>.tar.gz`. Copy that file to the Mac, into
   `~/Downloads/radxa-dragon-q8b/logs/`.
4. On the Mac: `tar -xzf q8b-golden-*.tar.gz` and
   `python3 malum-xlate/q8b/q8b_gpr_decode.py q8b-golden-*/trace.txt > gpr.txt`.

Settings, if needed: `RESTART_ADSP=0` skips the ADSP restart (then only the playback is recorded),
`CARD=<n>` and `PCM=<n>` choose another device, `PLAY_SECONDS=<n>` the tone's length.

## If something fails

- `kprobes refused` in `steps.txt`: the symbol names differ in that kernel. `grep -E 'gpr_send|apr_callback'
  /proc/kallsyms` shows what exists; the tracepoints and dyndbg still record.
- The ADSP does not come back after the restart (no sound card after 30 s): reboot and run with
  `RESTART_ADSP=0`. The bring-up part is then missing, but the playback packets are still there.
- No tone, but packets: the graph runs and the DP side does not. Keep the capture; `dmesg_after.txt`
  with `dp_audio.c` messages is then the part to read.

## What the decoder prints

One line per packet: time, `TX`/`RX`, domains, ports, token, opcode name (from Linux's `audioreach.h`,
`q6prm.c` and `apr.h`), size and the first payload words. `GPR_BASIC_RSP_RESULT` lines name the command they
answer and its status. Packets above 1 KiB (a `APM_CMD_GRAPH_OPEN` can be larger) are marked
`[only 1024 B captured]`; the graph itself is then read from the topology file, which the image already
holds (`qcom/sc8280xp/radxa/dragon-q8b/SC8280XP-Radxa-Dragon-Q8B-tplg.bin`). Trace markers (`-- adsp stop`,
`-- play start ...`) separate bring-up from playback.
