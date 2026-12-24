"""Host tests for the apps side of the Q8B audio DSP link (malum-kext/q8b_adsp_link.*): SMEM items, GLINK, the GPR
channel and the APM readiness question, against a scripted ADSP in tests/q8b_adsp_link.cpp."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
UNIXNU = KEXT / "qcom_unixnu"


class TestQ8bAdspLink(unittest.TestCase):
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
        for name in ("QcomGlink", "QcomSmem", "QcomSmp2p", "ShengGpr"):
            obj = out / f"{name}.o"
            subprocess.run([cc, "-std=c11", *san, "-c", UNIXNU / f"{name}.c", "-o", obj], check=True)
            objs.append(obj)
        cls.exe = out / "q8b_adsp_link"
        subprocess.run([cxx, "-std=c++20", *san, "-I", KEXT, TESTS / "q8b_adsp_link.cpp", KEXT / "q8b_adsp_link.cpp",
                        *objs, "-o", cls.exe], check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_reaches_apm_ready(self) -> None:
        self.scenario("reaches_apm_ready")

    def test_asks_again_until_ready(self) -> None:
        self.scenario("asks_again_until_ready")

    def test_gives_up_when_never_ready(self) -> None:
        self.scenario("gives_up_when_never_ready")

    def test_timer_asks_again_then_gives_up(self) -> None:
        self.scenario("timer_asks_again_then_gives_up")

    def test_waits_for_the_adsp_fifo(self) -> None:
        self.scenario("waits_for_the_adsp_fifo")

    def test_mutex_held_elsewhere(self) -> None:
        self.scenario("mutex_held_elsewhere")

    def test_no_partition_with_the_adsp(self) -> None:
        self.scenario("no_partition_with_the_adsp")

    def test_corrupt_fifo_stops_the_link(self) -> None:
        self.scenario("corrupt_fifo_stops_the_link")

    def test_needs_receive_buffers(self) -> None:
        self.scenario("needs_receive_buffers")

    def test_answers_smp2p(self) -> None:
        """The apps side of SMP2P: item 429 in the DSP's version, "master-kernel", one SMP2P doorbell."""
        self.scenario("answers_smp2p")

    def test_smp2p_needs_the_dsp_item(self) -> None:
        self.scenario("smp2p_needs_the_dsp_item")


if __name__ == "__main__":
    unittest.main()
