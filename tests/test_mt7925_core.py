"""Host tests for the MT7925 core (malum-kext/mt7925_core). MT7925_FW=<dir with linux-firmware's
mediatek/mt7925/ files> also runs the parsers on the real files (they are never in the repo)."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
SCENARIOS = ("remap_fixed", "remap_windows", "chip_id", "chip_id_refused", "handshake", "handshake_retries",
             "handshake_refused", "patch_parse", "patch_errors", "ram_parse", "ram_errors")


class TestMt7925Core(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "mt7925_core_driver"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", KEXT, TESTS / "mt7925_core_driver.cpp", KEXT / "mt7925_core.cpp", "-o", cls.exe],
                       check=True)

    def test_scenarios(self) -> None:
        for name in SCENARIOS:
            with self.subTest(name):
                r = subprocess.run([self.exe, name], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
                self.assertIn(f"{name} PASS", r.stdout)

    def firmware(self, kind: str, name: str) -> str:
        directory = os.environ.get("MT7925_FW")
        if not directory:
            self.skipTest("MT7925_FW is not set")
        r = subprocess.run([self.exe, "parse", kind, Path(directory) / name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        return r.stdout

    def test_real_patch(self) -> None:
        out = self.firmware("patch", "WIFI_MT7925_PATCH_MCU_1_1_hdr.bin")
        self.assertIn("ok platform=ALPS", out)

    def test_real_ram_code(self) -> None:
        out = self.firmware("ram", "WIFI_RAM_CODE_MT7925_1_1.bin")
        self.assertIn("ok regions=", out)
        self.assertRegex(out, r"feature=0x40 type=2 ")  # the CLC tables travel in the file


if __name__ == "__main__":
    unittest.main()
