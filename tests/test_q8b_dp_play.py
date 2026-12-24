"""Host tests for HDMI playback through the Q8B audio DSP (malum-kext/q8b_dp_play.*): the APM command sequence, packet
contents, the ring and the ways down, against a scripted ADSP in tests/q8b_dp_play.cpp."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
UNIXNU = KEXT / "qcom_unixnu"


class TestQ8bDpPlay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx, cc = shutil.which("clang++"), shutil.which("clang")
        if not cxx or not cc:
            raise unittest.SkipTest("no host clang")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        out = Path(tmp.name)
        san = ["-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        objs = []
        for name in ("QcomGlink", "QcomSmem", "QcomSmp2p", "ShengAudioReach", "ShengGpr"):
            obj = out / f"{name}.o"
            subprocess.run([cc, "-std=c11", *san, "-c", UNIXNU / f"{name}.c", "-o", obj], check=True)
            objs.append(obj)
        cls.exe = out / "q8b_dp_play"
        subprocess.run([cxx, "-std=c++20", *san, "-I", KEXT, TESTS / "q8b_dp_play.cpp", KEXT / "q8b_dp_play.cpp",
                        KEXT / "q8b_adsp_link.cpp",
                        *objs, "-o", cls.exe], check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_plays_and_stops(self) -> None:
        self.scenario("plays_and_stops")

    def test_packet_contents(self) -> None:
        self.scenario("packet_contents")

    def test_ring_refills_in_order(self) -> None:
        self.scenario("ring_refills_in_order")

    def test_refusals_clean_up(self) -> None:
        self.scenario("refusals_clean_up")

    def test_lost_answers_clean_up(self) -> None:
        self.scenario("lost_answers_clean_up")

    def test_stop_during_map_unmaps(self) -> None:
        self.scenario("stop_during_map_unmaps")

    def test_dead_link_keeps_the_ring(self) -> None:
        self.scenario("dead_link_keeps_the_ring")

    def test_maps_whole_pages(self) -> None:
        self.scenario("maps_whole_pages")

    def test_rejects_bad_configs(self) -> None:
        self.scenario("rejects_bad_configs")


if __name__ == "__main__":
    unittest.main()
