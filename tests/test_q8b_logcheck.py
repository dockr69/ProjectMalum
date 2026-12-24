"""q8b_logcheck: board-day log triage (UART capture, probe.txt)."""

from __future__ import annotations

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO_ROOT / "malum-xlate" / "q8b"))

import q8b_logcheck as lc  # noqa: E402

PROBE = """\
[Q8B] boot CPU MIDR=0x00000000411fd4c0 MPIDR=0x0000000081000000
[Q8B] G1 CurrentEL=2 PASS
[Q8B] G2 ID_AA64MMFR0_EL1=0x0000000000101125 TGran16=1 PASS
[Q8B] G3 ID_AA64ISAR1_EL1=0x0000000000211021 ISAR2=0x0000000000000000 no FEAT_PAuth
[Q8B] CPU features ISAR0=0x0010111110212120 PFR0=0x1100000011112222 PFR1=0x0000000000000010 FlagM=1 FRINTTS=0 JSCVT=1 LRCPC=2 LSE=2
[Q8B] G4 CNTFRQ_EL0=19200000 Hz
[Q8B] G5 PASS managed range 0x0000000880000000 size 0x0000000100000000
"""

THERMAL_OK = """\
[Q8B-THERMAL] tsens0: ctrl 0x3, 16 of 16 sensors in degrees
[Q8B-THERMAL] watching 30 sensors, critical limit 105.0 C (power off after 2 polls)
[Q8B-THERMAL] hottest 48.5 C (tsens1 sensor 3)
"""


class TestSections(unittest.TestCase):
    def section(self, text: str, name: str) -> lc.Section:
        return next(s for s in lc.check(text).sections if s.name == name)

    def test_probe_gates_pass(self) -> None:
        s = self.section(PROBE, "loader gates")
        self.assertEqual(s.status, "ok")
        self.assertTrue(any("G5 PASS" in line for line in s.evidence))

    def test_cpu_features_are_decoded(self) -> None:
        s = self.section(PROBE, "CPU features (Rosetta)")
        self.assertEqual(s.status, "info")
        self.assertIn("FlagM=1", " ".join(s.notes))
        self.assertIn("FRINTTS=0", " ".join(s.notes))
        self.assertTrue(any("emulat" in n for n in s.notes))

    def test_gate_failure_is_reported(self) -> None:
        text = PROBE.replace("TGran16=1 PASS", "TGran16=0 FAIL (no 16 KiB granule)")
        s = self.section(text, "loader gates")
        self.assertEqual(s.status, "fail")
        self.assertIn("G2", s.first_failure)

    def test_absent_sections_are_listed_as_absent(self) -> None:
        self.assertEqual(self.section(PROBE, "GPU").status, "absent")

    def test_thermal_ok_and_no_protection(self) -> None:
        self.assertEqual(self.section(THERMAL_OK, "thermal").status, "ok")
        bad = "[Q8B-THERMAL] no sensor readable: NO thermal protection from this driver (firmware left tsens off)\n"
        s = self.section(bad, "thermal")
        self.assertEqual(s.status, "fail")

    def test_thermal_shutdown_test(self) -> None:
        text = THERMAL_OK + ("[Q8B-THERMAL] tsens1 sensor 3 at 41.0 C: at the critical limit, powering off\n"
                             "[EL2] PSCI SYSTEM_OFF\n")
        s = self.section(text, "thermal")
        self.assertEqual(s.status, "ok")
        self.assertTrue(any("powered off" in n for n in s.notes))
        text2 = text + "[Q8B-THERMAL] PSCI SYSTEM_OFF returned 0xffffffff: still running, trying again\n"
        self.assertEqual(self.section(text2, "thermal").status, "fail")

    def test_gpu_highest_step_and_first_failure(self) -> None:
        text = ("[Q8B-GPU] step 0 ok: SQE 8192 bytes, GMU 40000 bytes\n"
                "[Q8B-GPU] step 3 SMMU sCR0=0x00200000 IDR1=0x00000000\n"
                "[Q8B-GPU] step 4 failed: CM3_FW_INIT_RESULT=0x00000000, not 0x100 within 100 ms\n"
                "[Q8B-GPU] SMMU bank 0 FSR=0x00000002 FAR=0x0000000000001000\n")
        s = self.section(text, "GPU")
        self.assertEqual(s.status, "fail")
        self.assertIn("step 4 failed", s.first_failure)
        self.assertTrue(any("FSR=" in line for line in s.evidence))
        self.assertIn("highest step seen: 4", " ".join(s.notes))

    def test_gpu_step9_success(self) -> None:
        text = "[Q8B-GPU] step 9 GPU wrote 0x600d0690 over the CPU's 0xdeadbeef\n"
        s = self.section(text, "GPU")
        self.assertEqual(s.status, "ok")

    def test_gpu_irq_probe_lines_are_kept(self) -> None:
        text = ("[Q8B-GPU] step 9 GPU wrote 0x600d0690 over the CPU's 0xdeadbeef: A690 executed PM4\n"
                "[Q8B-GPU] irq probe: newly pending INTID 333\n"
                "[Q8B-GPU] irq probe: INTID 332 not pending after the fence (1 other lines newly pending)\n")
        s = self.section(text, "GPU")
        self.assertEqual(s.status, "ok")
        self.assertTrue(any("newly pending INTID 333" in line for line in s.evidence))

    def test_ethernet(self) -> None:
        ok = ("[Q8B-ETH] TC956x revision 0x3, firmware TAMAP0 src 0x0:0 trsl 0x0:0\n"
              "[Q8B-ETH] eMAC0 link up 1000 Mb/s\n")
        self.assertEqual(self.section(ok, "Ethernet").status, "ok")
        bad = "[Q8B-ETH] TC956x function 0 reads all ones: not powered or not enumerated\n"
        self.assertEqual(self.section(bad, "Ethernet").status, "fail")

    def test_usb_host(self) -> None:
        ok = ("[Q8B-USBH] stream 0x800: bypass (group 0)\n"
              "[MALUM-USB] xHCI0 ONLINE! @ 0xa600000 DWC3=0x5533330a xHCI=0x0110 ports=4 slots=64 ctx=32B sp=2\n")
        self.assertEqual(self.section(ok, "USB host").status, "ok")
        bad = "[Q8B-USBH] controller not powered/clocked by the firmware (mask 0x3): left alone\n"
        self.assertEqual(self.section(bad, "USB host").status, "fail")

    def test_adsp_probe(self) -> None:
        """The CDSP has no firmware in linux-firmware, so only the ADSP decides the area."""
        ok = ("[Q8B-ADSP] adsp at 0 ms: no SMP2P item (not booted) (slave-kernel 0x00000000)\n"
              "[Q8B-ADSP] adsp at 1500 ms: ready (slave-kernel 0x00000006 ready handover)\n"
              "[Q8B-ADSP] probe done: adsp alive, cdsp not up\n")
        self.assertEqual(self.section(ok, "DSPs (audio)").status, "ok")
        down = "[Q8B-ADSP] probe done: adsp NOT up, cdsp not up\n"
        self.assertEqual(self.section(down, "DSPs (audio)").status, "fail")
        fatal = "[Q8B-ADSP] adsp at 0 ms: FATAL bit set (slave-kernel 0x00000001)\n"
        self.assertEqual(self.section(fatal, "DSPs (audio)").status, "fail")

    def test_hdmi_audio_verdicts(self) -> None:
        good = ("[Q8B-AUDIO] check: mdss gdsc 0xf822f001 on\n[Q8B-AUDIO] check: G9 stream 0xc01 translate or fault, "
                "can be switched; sCR0 0x00000000, 128 groups; buffer 0xf0434000\n"
                "[Q8B-AUDIO] check done: display on, buffer present, DSP link not ready; nothing written\n")
        self.assertEqual(self.section(good, "HDMI audio").status, "ok")
        for bad in ("check: mdss_ahb 0x80000000 OFF", "off: no sample buffer (make_bundle.py --hdmi-audio)",
                    "check done: display on, buffer MISSING, DSP link ready; nothing written",
                    "DP audio packets refused: main link not up (rate 5400, from the video mode 5400)"):
            with self.subTest(bad):
                self.assertEqual(self.section(f"[Q8B-AUDIO] {bad}\n", "HDMI audio").status, "fail")

    def test_panic_and_last_line(self) -> None:
        text = THERMAL_OK + "panic(cpu 0 caller 0xfffffe0008000000): Kernel data abort.\nlast words\n"
        r = lc.check(text)
        s = next(s for s in r.sections if s.name == "kernel")
        self.assertEqual(s.status, "fail")
        self.assertIn("panic(", s.first_failure)
        self.assertEqual(r.last_line, "last words")

    def test_crlf_and_ansi_noise(self) -> None:
        text = PROBE.replace("\n", "\r\n").replace("[Q8B] G1", "\x1b[0m[Q8B] G1")
        self.assertEqual(self.section(text, "loader gates").status, "ok")


class TestCli(unittest.TestCase):
    def test_exit_code_and_report(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            good = Path(td) / "probe.txt"
            good.write_text(PROBE)
            r = subprocess.run([sys.executable, str(REPO_ROOT / "malum-xlate" / "q8b" / "q8b_logcheck.py"), str(good)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("loader gates", r.stdout)
            bad = Path(td) / "uart.log"
            bad.write_text("[Q8B-GPU] step 2 failed: CX GDSC no PWR_ON within 10 ms (status 0x00000000)\n")
            r = subprocess.run([sys.executable, str(REPO_ROOT / "malum-xlate" / "q8b" / "q8b_logcheck.py"), str(bad)],
                               capture_output=True, text=True)
            self.assertEqual(r.returncode, 1)
            self.assertIn("FAIL", r.stdout)


if __name__ == "__main__":
    unittest.main()
