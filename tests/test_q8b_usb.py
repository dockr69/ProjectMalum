"""Host tests for the Q8B USB gadget: DWC3 device-mode primitives and driver (malum-kext/dwc3_*)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


def build_driver(test_class):
    cxx = shutil.which("clang++") or shutil.which("g++")
    if not cxx:
        raise unittest.SkipTest("no host C++ compiler")
    tmp = tempfile.TemporaryDirectory()
    test_class.addClassCleanup(tmp.cleanup)
    exe = Path(tmp.name) / "dwc3_driver"
    subprocess.run(
        [cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I", KEXT,
         TESTS / "dwc3_driver.cpp", KEXT / "dwc3_proto.cpp", "-o", exe],
        check=True,
    )
    return exe


class TestDwc3Proto(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.exe = build_driver(cls)

    def run_case(self, name):
        result = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_trb_setup(self):
        self.run_case("trb_setup")

    def test_phys_ep(self):
        self.run_case("phys_ep")

    def test_decode_events(self):
        self.run_case("decode_events")

    def test_depcfg_bulk_in(self):
        self.run_case("depcfg_bulk_in")

    def test_start_and_end_transfer(self):
        self.run_case("start_and_end_transfer")

    def test_ep0_plan(self):
        self.run_case("ep0_plan")

    def test_zlp_needed(self):
        self.run_case("zlp_needed")


if __name__ == "__main__":
    unittest.main()
