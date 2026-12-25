"""Host tests for the Q8B side of the HDMI audio device (malum-kext/q8b_audio_out.*): ring to periods, play position,
faults and stops, against a scripted ADSP in simulated time in tests/q8b_audio_out.cpp."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
UNIXNU = KEXT / "qcom_unixnu"


class TestQ8bAudioOut(unittest.TestCase):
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
        cls.exe = out / "q8b_audio_out"
        subprocess.run([cxx, "-std=c++20", *san, "-I", KEXT, TESTS / "q8b_audio_out.cpp", KEXT / "q8b_audio_out.cpp",
                        KEXT / "q8b_dp_play.cpp", KEXT / "q8b_adsp_link.cpp", *objs, "-o", cls.exe], check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_idles_in_silence(self) -> None:
        self.scenario("idles_in_silence")

    def test_plays_every_frame(self) -> None:
        self.scenario("plays_every_frame")

    def test_writes_in_buffers(self) -> None:
        self.scenario("writes_in_buffers")

    def test_fill_stats(self) -> None:
        self.scenario("fill_stats")

    def test_joins_a_running_timeline(self) -> None:
        self.scenario("joins_a_running_timeline")

    def test_leave_is_silent(self) -> None:
        self.scenario("leave_is_silent")

    def test_underrun_is_silent(self) -> None:
        self.scenario("underrun_is_silent")

    def test_position_follows_the_dsp(self) -> None:
        self.scenario("position_follows_the_dsp")

    def test_clock_bounds(self) -> None:
        self.scenario("clock_bounds")

    def test_hiccup_does_not_go_back(self) -> None:
        self.scenario("hiccup_does_not_go_back")

    def test_stall_restarts_the_graph(self) -> None:
        self.scenario("stall_restarts_the_graph")

    def test_gives_up_after_retries(self) -> None:
        self.scenario("gives_up_after_retries")

    def test_long_play_forgets_faults(self) -> None:
        self.scenario("long_play_forgets_faults")

    def test_disorder_is_a_fault(self) -> None:
        self.scenario("disorder_is_a_fault")

    def test_stuck_link_is_final(self) -> None:
        self.scenario("stuck_link_is_final")

    def test_dead_link_at_start_is_final(self) -> None:
        self.scenario("dead_link_at_start_is_final")

    def test_dead_dsp_keeps_the_buffer(self) -> None:
        self.scenario("dead_dsp_keeps_the_buffer")

    def test_dead_link_keeps_the_buffer(self) -> None:
        self.scenario("dead_link_keeps_the_buffer")

    def test_lost_map_answer_is_final(self) -> None:
        self.scenario("lost_map_answer_is_final")

    def test_stops_for_good(self) -> None:
        self.scenario("stops_for_good")

    def test_stops_while_starting(self) -> None:
        self.scenario("stops_while_starting")


if __name__ == "__main__":
    unittest.main()
