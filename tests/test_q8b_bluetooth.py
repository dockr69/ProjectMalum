"""Host tests for the Q8B Bluetooth serial port, its identity layer and its place in the Q8B build."""

import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestQ8BBluetoothPort(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "bluetooth_q8b_driver"
        subprocess.run(
            [cxx, "-std=c++20", "-O1", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             "-Wall", "-Wextra", "-Werror", "-I", KEXT, TESTS / "bluetooth_q8b_driver.cpp", "-o", cls.exe],
            check=True,
        )

    def test_port(self):
        for case in ("framing", "full_tx", "full_rx", "reopen", "unplug", "vendor", "bluetool",
                     "chip_reports", "log_bound", "malformed", "waiting_across", "unplug_mid_packet"):
            with self.subTest(case):
                subprocess.run([self.exe, case], check=True)


class TestPhyAndTrace(unittest.TestCase):
    def test_rules(self):
        """2M PHY request on a new connection (bt_phy.hpp), what malum_bt_trace=1 logs (bt_trace.hpp)."""
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "t"
            subprocess.run([cxx, "-std=c++20", "-g", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-Wall",
                            "-Wextra", "-Werror", "-I", KEXT, TESTS / "bt_phy_trace_driver.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class TestQ8BBluetoothBuild(unittest.TestCase):
    def test_sources_and_hook(self):
        sys.path.insert(0, str(KEXT))
        self.addCleanup(sys.path.remove, str(KEXT))
        import build_malum_kext as b

        self.assertIn("bt_port_q8b.cpp", b.SOURCES_Q8B)
        self.assertNotIn("bt_port_q8b.cpp", b.SOURCES)
        self.assertNotIn("bluetooth_cyw43455.cpp", b.SOURCES_Q8B)
        self.assertEqual(b.opt_flag_for_source("bt_port_q8b.cpp"), "-Os")

    def test_off_without_the_boot_argument(self):
        source = (KEXT / "bt_port_q8b.cpp").read_text()
        self.assertIn('"malum_bt"', source)
        for name in ("register_port", "connect"):
            body = source[re.search(rf"\b{name}\([^;{{]*\{{", source).start():]
            body = body[:body.index("\n}\n")]
            self.assertIn("enabled()", body.split(";")[0], f"{name} must check the boot argument first")


if __name__ == "__main__":
    unittest.main()
