"""The WPA2 handshake of the Wi-Fi helper (malum-kext/tools/malum_wpa.cpp), with a fuzzer under ASan and UBSan.
It uses CommonCrypto, so it runs on macOS only."""
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


@unittest.skipUnless(sys.platform == "darwin", "needs CommonCrypto")
class Handshake(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or "clang++"
        cls.tmp = tempfile.TemporaryDirectory()
        cls.exe = str(Path(cls.tmp.name) / "wpa")
        subprocess.run([cxx, "-std=c++20", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-fno-sanitize-recover=all", str(ROOT / "tests/wpa_driver.cpp"),
                        str(ROOT / "malum-kext/tools/malum_wpa.cpp"), "-o", cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_scenario(self, name):
        r = subprocess.run([self.exe, name], capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(r.stdout.endswith("OK\n"), r.stdout)

    def test_passphrase_vector(self):
        self.run_scenario("vectors")

    def test_four_way_and_group_handshake(self):
        self.run_scenario("handshake")

    def test_refusals(self):
        self.run_scenario("refusals")

    def test_password_file(self):
        self.run_scenario("config")

    def test_helper_builds(self):
        tools = ROOT / "malum-kext/tools"
        subprocess.run([shutil.which("clang++") or "clang++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1",
                        str(tools / "malum-wifid.cpp"), str(tools / "malum_wpa.cpp"),
                        str(ROOT / "malum-kext/wlan_frames.cpp"), "-framework", "IOKit", "-framework",
                        "CoreFoundation", "-framework", "SystemConfiguration", "-o",
                        str(Path(self.tmp.name) / "wifid")], check=True)

    def test_fuzz(self):
        self.run_scenario("fuzz")


if __name__ == "__main__":
    unittest.main()
