"""Tests for the Q8B golden capture (malum-xlate/q8b/q8b_golden_capture.sh) and its decoder (q8b_gpr_decode.py).
The shell script runs against a fake tracefs/debugfs/proc/sys and stub commands."""
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

Q8B = Path(__file__).resolve().parent.parent / "malum-xlate/q8b"
sys.path.insert(0, str(Q8B))

import q8b_gpr_decode as dec  # noqa: E402


def arrays(words):
    chunks = [words[i:i + 64] for i in range(0, len(words), 64)] or [[]]
    return " ".join(f"w{i}={{{','.join(hex(w) for w in c)}}}" for i, c in enumerate(chunks))


def kline(event, words, ts="123.456789", length=None):
    extra = f" len={length}" if length is not None else ""
    return (f"   kworker/u16:2-77    [003] .....  {ts}: {event}: (gpr_send_port_pkt+0x0/0x88){extra} "
            f"{arrays(words)}")


def header(size, opcode, src=0x2001, dst=0x1, token=7, hdr_words=6):
    return [(size << 8) | (hdr_words << 4), (3 << 8) | 2, src, dst, token, opcode]


class TestDecode(unittest.TestCase):
    def test_graph_open_tx(self):
        words = header(32, 0x01001000) + [0xAA, 0xBB]
        out = dec.decode([kline("gpr_port_tx", words)])
        self.assertEqual(out, ["123.456789 TX dom 3->2 port 0x2001->0x1 tok 0x7 APM_CMD_GRAPH_OPEN (0x01001000) "
                               "32 B: 000000aa 000000bb"])

    def test_basic_result_rx_names_the_command(self):
        words = header(32, 0x02001005, src=1, dst=0x2001) + [0x01001002, 0]
        out = dec.decode([kline("apr_rx", words, length=32)])
        self.assertIn("RX", out[0])
        self.assertIn("GPR_BASIC_RSP_RESULT (0x02001005) 32 B = result of APM_CMD_GRAPH_START (0x01001002): "
                      "status 0", out[0])
        self.assertNotIn("rpmsg len", out[0])

    def test_payload_stops_at_pkt_size_and_marks_truncation(self):
        words = header(24 + 8, 0x01001006) + [1, 2] + [0xDEAD] * 10  # captured bytes past the packet end
        self.assertTrue(dec.decode([kline("gpr_tx", words)])[0].endswith("00000001 00000002"))
        big = header(4096, 0x01001000) + [5] * 250
        line = dec.decode([kline("gpr_tx", big)], max_words=2)[0]
        self.assertIn("00000005 00000005 ...", line)
        self.assertIn("[only 1024 B captured]", line)

    def test_rx_length_mismatch_and_unknown_opcode(self):
        out = dec.decode([kline("apr_rx", header(24, 0x0BADBEEF), length=28)])[0]
        self.assertIn("? (0x0badbeef) 24 B", out)
        self.assertIn("[rpmsg len 28]", out)

    def test_markers_kept_other_lines_dropped(self):
        lines = ["# tracer: nop",
                 "            sh-900     [001] .....   99.000001: tracing_mark_write: golden: play start hw:0,3",
                 "  irq/12-77 [000] ..... 99.1: qcom_glink_cmd_open: remote_pid=2 name=apr_audio_svc"]
        self.assertEqual(dec.decode(lines), ["99.000001 -- play start hw:0,3"])

    def test_main_fails_on_empty_trace(self):
        with tempfile.NamedTemporaryFile("w", suffix=".txt") as f:
            f.write("# tracer: nop\n")
            f.flush()
            self.assertEqual(dec.main([f.name]), 1)


STUBS = {
    "amixer": 'echo "amixer $*" >> "$LOG"',
    "speaker-test": 'echo "speaker-test $*" >> "$LOG"',
    "timeout": 'shift; "$@"',
    "sleep": '[ -n "${STATE:-}" ] && echo "state=$(cat "$STATE")" >> "$LOG"; :',  # what the script left
    "dmesg": 'echo "[ 1.0] dmesg line"',
    "lsmod": "echo snd_q6apm",
    "aplay": "echo card 0",
    "uname": "echo Linux q8b",
    "fuser": "exit 1",
}


class TestGoldenCaptureScript(unittest.TestCase):
    def setUp(self):
        if not shutil.which("sh"):
            self.skipTest("no sh")
        self.tmp = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.tmp)
        t = self.tmp
        self.trace = t / "tracefs"
        for f in ("tracing_on", "trace", "buffer_size_kb", "kprobe_events", "trace_marker",
                  "events/golden/enable", "events/qcom_glink/enable"):
            (self.trace / f).parent.mkdir(parents=True, exist_ok=True)
            (self.trace / f).write_text("")
        (t / "debugfs/dynamic_debug").mkdir(parents=True)
        (t / "debugfs/dynamic_debug/control").write_text("")
        (t / "proc/asound").mkdir(parents=True)
        (t / "proc/asound/cards").write_text(" 0 [Q8B            ]: sc8280xp - Radxa-Dragon-Q8B\n")
        (t / "proc/cmdline").write_text("root=UUID=x\n")
        self.rproc = t / "sys/class/remoteproc/remoteproc1"
        self.rproc.mkdir(parents=True)
        (self.rproc / "name").write_text("3000000.remoteproc\n")
        (self.rproc / "state").write_text("running\n")
        (t / "sys/firmware").mkdir(parents=True)
        (t / "sys/firmware/fdt").write_bytes(b"\xd0\x0d\xfe\xed")
        bin_dir = t / "bin"
        bin_dir.mkdir()
        for name, body in STUBS.items():
            (bin_dir / name).write_text(f"#!/bin/sh\n{body}\n")
            (bin_dir / name).chmod(0o755)
        self.log = t / "calls.log"
        self.env = {**os.environ, "PATH": f"{bin_dir}:{os.environ['PATH']}", "LOG": str(self.log),
                    "TRACEFS": str(self.trace), "DEBUGFS": str(t / "debugfs"), "PROC": str(t / "proc"),
                    "SYS": str(t / "sys"), "STATE": str(self.rproc / "state"), "OUT": str(t / "out/q8b-golden-test")}

    def run_script(self, **env):
        r = subprocess.run(["sh", str(Q8B / "q8b_golden_capture.sh")], env={**self.env, **env},
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout

    def test_full_run(self):
        out = self.run_script()
        kp = (self.trace / "kprobe_events").read_text()
        for probe in ("p:golden/gpr_tx gpr_send_pkt w0=+0(%x1):x32[64]",
                      "p:golden/gpr_port_tx gpr_send_port_pkt w0=+0(%x1):x32[64]",
                      "p:golden/apr_rx apr_callback len=%x2:s32 w0=+0(%x1):x32[64]",
                      "w3=+768(%x1):x32[64]", "-:golden/apr_rx"):
            self.assertIn(probe, kp)
        self.assertEqual((self.trace / "tracing_on").read_text().strip(), "0")  # switched off at the end
        self.assertEqual((self.rproc / "state").read_text().strip(), "start")
        states = [c for c in self.log.read_text().splitlines() if c.startswith("state=")]
        self.assertEqual(states[:2], ["state=stop", "state=start"])  # stopped, then started again
        self.assertIn("[golden] adsp stop", out)
        self.assertIn("golden: play stop", (self.trace / "trace_marker").read_text())  # the fake keeps the last
        self.assertIn("packets in trace: 0\n[golden] archive", out)
        calls = self.log.read_text()
        self.assertIn("amixer -c 0 cset name=DISPLAY_PORT_RX_2 Audio Mixer MultiMedia4 1", calls)
        self.assertIn("speaker-test -D hw:0,3 -c 2 -r 48000", calls)
        self.assertIn("amixer -c 0 cset name=DISPLAY_PORT_RX_2 Audio Mixer MultiMedia4 0", calls)
        self.assertEqual((self.tmp / "debugfs/dynamic_debug/control").read_text(),  # the fake keeps the last
                         "file drivers/gpu/drm/msm/dp/dp_audio.c -p\n")
        archive = self.tmp / "out/q8b-golden-test.tar.gz"
        with tarfile.open(archive) as tf:
            names = tf.getnames()
        for f in ("fdt.dtb", "remoteproc.txt", "dmesg_after.txt", "steps.txt", "speaker_test.txt"):
            self.assertIn(f"q8b-golden-test/{f}", names)

    def test_no_restart_and_no_tracefs(self):
        out = self.run_script(RESTART_ADSP="0", TRACEFS=str(self.tmp / "missing"), CARD="2", PCM="5")
        self.assertEqual((self.rproc / "state").read_text().strip(), "running")
        self.assertIn("no writable tracefs", out)
        self.assertIn("ADSP restart skipped", out)
        self.assertIn("speaker-test -D hw:2,5", self.log.read_text())


if __name__ == "__main__":
    unittest.main()
