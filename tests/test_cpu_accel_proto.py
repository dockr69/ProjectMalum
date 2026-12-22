"""Host tests for the CPU-only accelerator protocol (malum-kext/cpu_accel_proto.*) against tests/cpu_accel_proto.cpp.
The scenarios restate the upstream Metal plug-in's own probe and display checks."""
import shutil
import re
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

    def test_desktop_takes_the_screen(self) -> None:
        self.scenario("desktop_takes_the_screen")

    def test_screen_console_hypercall_matches_the_el2_stub(self) -> None:
        el2 = (KEXT.parent / "malum-xlate" / "malum_el2.c").read_text()
        m = re.search(r"#define MALUM_HVC_SCREEN_CONSOLE_OFF (0x[0-9a-fA-F]+)ULL", el2)
        self.assertIsNotNone(m)
        kext = (KEXT / "cpu_accel_proto.hpp").read_text()
        k = re.search(r"kHvcScreenConsoleOff = (0x[0-9a-fA-F]+)ull", kext)
        self.assertIsNotNone(k)
        self.assertEqual(int(m.group(1), 16), int(k.group(1), 16))
        ids = re.findall(r"#define MALUM_HVC_\w+ (0x[0-9a-fA-F]+)ULL", el2)
        self.assertEqual(ids.count(m.group(1)), 1, "the screen console number is used once")


if __name__ == "__main__":
    unittest.main()
