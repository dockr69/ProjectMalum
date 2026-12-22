"""Host tests for the audio packet setup of the Q8B's DisplayPort controller (malum-kext/q8b_dp_audio.*): register
values, header parity, order, untouched bits and refusals, against a register model in tests/q8b_dp_audio.cpp."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestQ8bDpAudio(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++")
        if not cxx:
            raise unittest.SkipTest("no host clang++")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "q8b_dp_audio"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", "-I", KEXT, TESTS / "q8b_dp_audio.cpp", KEXT / "q8b_dp_audio.cpp",
                        "-o", cls.exe], check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_parity(self) -> None:
        self.scenario("parity")

    def test_enable_sequence(self) -> None:
        self.scenario("enable_sequence")

    def test_channels_rates_lanes(self) -> None:
        self.scenario("channels_rates_lanes")

    def test_untouched_bits_survive(self) -> None:
        self.scenario("untouched_bits_survive")

    def test_refusals_write_nothing(self) -> None:
        self.scenario("refusals_write_nothing")

    def test_rate_from_video(self) -> None:
        self.scenario("rate_from_video")

    def test_disable(self) -> None:
        self.scenario("disable")

    def test_enable_bit_not_held(self) -> None:
        self.scenario("enable_bit_not_held")


if __name__ == "__main__":
    unittest.main()
