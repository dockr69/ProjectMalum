#!/bin/sh
# Golden capture of the Q8B's HDMI audio path under Radxa's Linux (run as root on the board; see
# docs/research/2026-12-22-q8b-golden-capture.md). It records what the macOS side has to reproduce:
#   - the ADSP bring-up: GLINK handshake and channel opens (qcom_glink tracepoints) after a remoteproc restart
#   - every GPR packet both ways (kprobes on gpr_send_pkt, gpr_send_port_pkt and apr_callback, 1 KiB each)
#   - a short sine on the HDMI PCM (UCM: DISPLAY_PORT_RX_2 <- MultiMedia4, PCM device 3, "DP2 Jack")
#   - static state: DT, remoteprocs, clocks, interconnects, ALSA controls, dmesg
# Writes $OUT and $OUT.tar.gz; decode the trace with q8b_gpr_decode.py. Nothing is changed permanently.
# Settings (environment): OUT, CARD (default: the sc8280xp card), PCM (3), PLAY_SECONDS (5),
# RESTART_ADSP (1; 0 skips the ADSP restart), TRACEFS, DEBUGFS, PROC, SYS (for tests).
set -u
TRACEFS=${TRACEFS:-/sys/kernel/tracing}
DEBUGFS=${DEBUGFS:-/sys/kernel/debug}
PROC=${PROC:-/proc}
SYS=${SYS:-/sys}
OUT=${OUT:-/root/q8b-golden-$(date +%Y%m%d-%H%M%S)}
PCM=${PCM:-3}
PLAY_SECONDS=${PLAY_SECONDS:-5}
RESTART_ADSP=${RESTART_ADSP:-1}
ROUTE="DISPLAY_PORT_RX_2 Audio Mixer MultiMedia4"
mkdir -p "$OUT" || exit 1

say() { echo "[golden] $*" | tee -a "$OUT/steps.txt"; }
# save NAME CMD...: output and exit status of CMD in $OUT/NAME; a missing tool is noted, not fatal
save() {
    name=$1; shift
    if command -v "$1" >/dev/null 2>&1; then "$@" >"$OUT/$name" 2>&1; echo "exit $?" >>"$OUT/$name"
    else echo "$1: not installed" >"$OUT/$name"; fi
}
copy() { [ -r "$1" ] && cat "$1" >"$OUT/$2" 2>/dev/null; }
mark() { [ -w "$TRACEFS/trace_marker" ] && echo "golden: $*" >"$TRACEFS/trace_marker"; say "$*"; }

find_card() {
    [ -n "${CARD:-}" ] && { echo "$CARD"; return; }
    n=$(grep -i -E "sc8280xp|q8b" "$PROC/asound/cards" 2>/dev/null | head -n1 | awk '{print $1}')
    echo "${n:-0}"
}

adsp_rproc() {
    for r in "$SYS"/class/remoteproc/remoteproc*; do
        [ -r "$r/name" ] || continue
        case "$(cat "$r/name")" in *adsp* | *3000000.remoteproc*) echo "$r"; return ;; esac
    done
}

say "output: $OUT"
# ---- static state ----
save uname.txt uname -a
copy "$PROC/cmdline" cmdline.txt
save lsmod.txt lsmod
copy "$SYS/firmware/fdt" fdt.dtb
for r in "$SYS"/class/remoteproc/remoteproc*; do
    [ -d "$r" ] && echo "$(basename "$r") $(cat "$r/name" 2>/dev/null) $(cat "$r/state" 2>/dev/null) \
$(cat "$r/firmware" 2>/dev/null)" >>"$OUT/remoteproc.txt"
done
copy "$DEBUGFS/clk/clk_summary" clk_summary.txt
copy "$DEBUGFS/interconnect/interconnect_summary" interconnect_summary.txt
copy "$DEBUGFS/regulator/regulator_summary" regulator_summary.txt
copy "$PROC/asound/cards" asound_cards.txt
save aplay_l.txt aplay -l
save firmware_sha256.txt sh -c 'sha256sum /lib/firmware/qcom/sc8280xp/radxa/dragon-q8b/* 2>&1'
save dmesg_before.txt dmesg

# ---- arm tracing ----
if [ -d "$TRACEFS" ] && [ -w "$TRACEFS/kprobe_events" ]; then
    echo 0 >"$TRACEFS/tracing_on"
    echo >"$TRACEFS/trace"
    echo 16384 >"$TRACEFS/buffer_size_kb"
    w="w0=+0(%x1):x32[64] w1=+256(%x1):x32[64] w2=+512(%x1):x32[64] w3=+768(%x1):x32[64]"
    {   # arm64: x1 is the packet in all three (second argument)
        echo "p:golden/gpr_tx gpr_send_pkt $w"
        echo "p:golden/gpr_port_tx gpr_send_port_pkt $w"
        echo "p:golden/apr_rx apr_callback len=%x2:s32 $w"
    } >>"$TRACEFS/kprobe_events" 2>>"$OUT/steps.txt" || say "kprobes refused (see steps.txt)"
    for e in golden qcom_glink; do
        [ -w "$TRACEFS/events/$e/enable" ] && echo 1 >"$TRACEFS/events/$e/enable"
    done
    echo 1 >"$TRACEFS/tracing_on"
    say "tracing on: $(ls "$TRACEFS/events/golden" 2>/dev/null | grep -v -e enable -e filter | tr '\n' ' ')"
else
    say "no writable tracefs at $TRACEFS: no packet trace"
fi
if [ -w "$DEBUGFS/dynamic_debug/control" ]; then
    for q in "file drivers/soc/qcom/apr.c +p" "file drivers/rpmsg/qcom_glink_native.c +p" \
             "module snd_q6apm +p" "module q6prm +p" "module q6apm_dai +p" "module q6apm_lpass_dais +p" \
             "module snd_soc_sc8280xp +p" "file drivers/gpu/drm/msm/dp/dp_audio.c +p"; do
        echo "$q" >"$DEBUGFS/dynamic_debug/control" 2>/dev/null || echo "dyndbg: '$q' not matched" >>"$OUT/steps.txt"
    done
fi

# ---- ADSP bring-up ----
r=$(adsp_rproc)
if [ "$RESTART_ADSP" = 1 ] && [ -n "$r" ]; then
    mark "adsp stop ($r)"
    echo stop >"$r/state" 2>>"$OUT/steps.txt"
    sleep 2
    mark "adsp start"
    echo start >"$r/state" 2>>"$OUT/steps.txt"
    i=0
    while [ $i -lt 30 ] && ! grep -q -i -E "sc8280xp|q8b" "$PROC/asound/cards" 2>/dev/null; do sleep 1; i=$((i + 1)); done
    sleep 2
    mark "adsp state $(cat "$r/state" 2>/dev/null), sound card after ${i}s"
else
    say "ADSP restart skipped (RESTART_ADSP=$RESTART_ADSP, remoteproc '${r:-none}')"
fi

# ---- HDMI playback ----
card=$(find_card)
save amixer_contents.txt amixer -c "$card" contents
dev="$PROC/asound/card$card/pcm${PCM}p/sub0/status"
if command -v fuser >/dev/null 2>&1 && fuser "/dev/snd/pcmC${card}D${PCM}p" >/dev/null 2>&1; then
    say "PCM hw:$card,$PCM is busy (PipeWire?): systemctl isolate multi-user.target, then run again"
fi
save route_on.txt amixer -c "$card" cset "name=$ROUTE" 1
mark "play start hw:$card,$PCM"
save speaker_test.txt timeout $((PLAY_SECONDS + 5)) speaker-test -D "hw:$card,$PCM" -c 2 -r 48000 -F S16_LE \
    -t sine -f 440 -l 1 -p 250000 -s 1
copy "$dev" pcm_status_after.txt
mark "play stop"
save route_off.txt amixer -c "$card" cset "name=$ROUTE" 0

# ---- collect ----
if [ -w "$TRACEFS/tracing_on" ]; then
    echo 0 >"$TRACEFS/tracing_on"
    copy "$TRACEFS/trace" trace.txt
    for e in golden qcom_glink; do [ -w "$TRACEFS/events/$e/enable" ] && echo 0 >"$TRACEFS/events/$e/enable"; done
    for p in gpr_tx gpr_port_tx apr_rx; do echo "-:golden/$p" >>"$TRACEFS/kprobe_events" 2>/dev/null; done
fi
if [ -w "$DEBUGFS/dynamic_debug/control" ]; then
    for q in "file drivers/soc/qcom/apr.c -p" "file drivers/rpmsg/qcom_glink_native.c -p" "module snd_q6apm -p" \
             "module q6prm -p" "module q6apm_dai -p" "module q6apm_lpass_dais -p" "module snd_soc_sc8280xp -p" \
             "file drivers/gpu/drm/msm/dp/dp_audio.c -p"; do
        echo "$q" >"$DEBUGFS/dynamic_debug/control" 2>/dev/null
    done
fi
save dmesg_after.txt dmesg
n=$(grep -c -E 'gpr_tx|gpr_port_tx|apr_rx' "$OUT/trace.txt" 2>/dev/null)
say "packets in trace: ${n:-0}"
tar -czf "$OUT.tar.gz" -C "$(dirname "$OUT")" "$(basename "$OUT")" && say "archive: $OUT.tar.gz"
