"""MT7925 DMA rings, MCU protocol and firmware download against a fake card (tests/mt7925_dma_driver.cpp).
With MT7925_FW=<dir with linux-firmware's mt7925 files> the download uses the real files."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCES = ["tests/mt7925_dma_driver.cpp", "malum-kext/mt7925_core.cpp", "malum-kext/mt7925_dma.cpp",
           "malum-kext/mt7925_mcu.cpp"]


class Mt7925Dma(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.tmp.name) / "drv")
        subprocess.run([cxx, "-std=c++20", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", *[str(ROOT / s) for s in SOURCES], "-o", cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_scenario(self, name):
        r = subprocess.run([self.exe, name], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(r.stdout.endswith("OK\n"), r.stdout)
        return r.stdout

    def test_wfsys_reset(self):
        self.run_scenario("reset")

    def test_rings(self):
        self.run_scenario("rings")

    def test_rings_refused(self):
        self.run_scenario("rings_refused")

    def test_patch_semaphore_over_the_rings(self):
        self.run_scenario("semaphore")

    def test_silent_mcu_times_out(self):
        self.run_scenario("mcu_silent")

    def test_download_and_capability(self):
        out = self.run_scenario("download")
        self.assertIn("finish\n", out)
        self.assertIn("fw_start\n", out)

    def test_download_errors(self):
        self.run_scenario("download_errors")

    def test_download_modes(self):
        self.run_scenario("modes")


if __name__ == "__main__":
    unittest.main()
