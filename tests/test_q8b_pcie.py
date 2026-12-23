"""The PCIe reachability check of the Q8B kext drivers (malum-kext/q8b_pcie_state.hpp)."""
import shutil
import subprocess
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestQ8BPcie(unittest.TestCase):
    def test_state(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsyntax-only", "-I", KEXT,
                        TESTS / "q8b_pcie_state_driver.cpp"], check=True)

    def test_drivers_ask_before_their_first_access(self) -> None:
        for name, first in (("nvme_q8b.cpp", "hw.bar0.map("), ("eth_tc956x.cpp", "out = eth::EthHw{")):
            with self.subTest(name):
                text = (KEXT / name).read_text()
                self.assertLess(text.index("q8b_pcie::reachable("), text.index(first))


if __name__ == "__main__":
    unittest.main()
