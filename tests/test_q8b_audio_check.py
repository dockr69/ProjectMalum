"""Host tests for the preconditions of the Q8B's HDMI audio (malum-kext/q8b_audio_check.*): display power walk, the
audio DSP's stream through apps_smmu, measured refresh rate. The scenarios are in tests/q8b_audio_check.cpp."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
SCENARIOS = ("power_all_on", "power_stops_at_first_off", "power_bits", "stream_switch", "stream_claims_a_group",
             "stream_refusals", "refresh")


class TestQ8bAudioCheck(unittest.TestCase):
    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no host clang++")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "q8b_audio_check"
            subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", KEXT,
                            TESTS / "q8b_audio_check.cpp", KEXT / "q8b_audio_check.cpp", KEXT / "q8b_usb_host.cpp",
                            "-o", exe], check=True)
            for name in SCENARIOS:
                with self.subTest(name):
                    r = subprocess.run([exe, name], capture_output=True, text=True)
                    self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
                    self.assertIn(f"{name} PASS", r.stdout)


if __name__ == "__main__":
    unittest.main()
