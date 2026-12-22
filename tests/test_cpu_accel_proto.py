"""Host tests for the CPU-only accelerator protocol (malum-kext/cpu_accel_proto.*) against tests/cpu_accel_proto.cpp.
The scenarios restate the upstream Metal plug-in's own probe and display checks."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestCpuAccelProto(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "cpu_accel_proto"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", KEXT, TESTS / "cpu_accel_proto.cpp", KEXT / "cpu_accel_proto.cpp", "-o", cls.exe],
                       check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_passes_the_plugin_probe(self) -> None:
        self.scenario("passes_the_plugin_probe")

    def test_describes_the_framebuffer(self) -> None:
        self.scenario("describes_the_framebuffer")

    def test_refuses_gpu_work(self) -> None:
        self.scenario("refuses_gpu_work")

    def test_waits_only_for_nothing(self) -> None:
        self.scenario("waits_only_for_nothing")


if __name__ == "__main__":
    unittest.main()
