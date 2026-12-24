"""The PCIe reachability check of the Q8B kext drivers (malum-kext/q8b_pcie_state.hpp)."""
import re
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

    def test_loader_and_kext_name_the_same_controllers(self) -> None:
        """Board DTB: domain 2 is pcie@1c20000 (config 0x500000000, memory 0x510000000), domain 4 pcie@1c10000
        (0x480000000, 0x490000000), domain 6 pcie@1c00000 (0x400000000, 0x410000000)."""
        num = r"(0x[0-9a-f]+|\d+)"
        source = (TESTS.parent / "malum-xlate/q8b/efi_pci.c").read_text()
        loader = re.findall(rf"\{{{num}, {num}, {num}, {num}\}}", source)
        kext = re.findall(rf'\{{"[^"]+", {num}, {num}, {num}\}}', (KEXT / "q8b_pcie_state.hpp").read_text())
        loader = [tuple(int(v, 0) for v in row) for row in loader]
        kext = [tuple(int(v, 0) for v in row) for row in kext]
        self.assertEqual(loader, [(2, 0x19D000, 0x500000000, 0x510000000), (4, 0x1A0000, 0x480000000, 0x490000000),
                                  (6, 0x16B000, 0x400000000, 0x410000000)])
        self.assertEqual([(gcc, ecam, ecam) for _, gcc, ecam, _ in loader], kext)

    def test_drivers_ask_before_their_first_access(self) -> None:
        for name, first in (("nvme_q8b.cpp", "hw.bar0.map("), ("eth_tc956x.cpp", "out = eth::EthHw{")):
            with self.subTest(name):
                text = (KEXT / name).read_text()
                self.assertLess(text.index("q8b_pcie::reachable("), text.index(first))


if __name__ == "__main__":
    unittest.main()
