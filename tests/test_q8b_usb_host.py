"""Host tests for the Q8B USB host preflight (malum-kext/q8b_usb_host.cpp) and the xhci_rp1 Q8B variant."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestQ8BUsbHost(unittest.TestCase):
    def test_preflight(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "q8b_usb_host"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "q8b_usb_host_driver.cpp", KEXT / "q8b_usb_host.cpp", "-o", exe],
                           check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("q8b_usb_host PASS", r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", "-I", KEXT, KEXT / "q8b_usb_host.cpp"], check=True)

    def test_pi5_xhci_untouched_without_the_q8b_define(self) -> None:
        # every Q8B change in the shared Pi 5 driver sits behind MALUM_Q8B
        text = (KEXT / "xhci_rp1.cpp").read_text()
        self.assertIn("#ifdef MALUM_Q8B", text)
        self.assertIn("return host_pa | kRp1DmaHiMask;", text)
        self.assertIn("malum::eth::rp1_bar1_phys()", text)


if __name__ == "__main__":
    unittest.main()
