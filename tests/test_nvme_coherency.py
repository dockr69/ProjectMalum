"""The NVMe boot check that the drive's DMA is coherent in both directions, and the way back if it is not."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


def cut(source, start, end="\n}\n"):
    """The text from start up to and including the next end."""
    at = source.index(start)
    return source[at:source.index(end, at) + len(end)]


class TestNvmeCoherency(unittest.TestCase):
    def test_check_and_fallback(self):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        core = (KEXT / "nvme_core.cpp").read_text()
        check = (KEXT / "nvme_coherency.cpp").read_text()
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "nvme_coherency.inc").write_text(
                cut(core, "bool fall_back_to_uncached(") + cut(check, "bool device_sees_cpu_writes(")
                + cut(check, "bool check_dma_coherency("))
            exe = Path(tmp) / "nvme_coherency_driver"
            subprocess.run(
                [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers",
                 "-I", tmp, TESTS / "nvme_coherency_driver.cpp", "-o", exe],
                check=True,
            )
            subprocess.run([exe], check=True)

    def test_boot_arg(self):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        binding = (KEXT / "nvme_q8b.cpp").read_text()
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "nvme_bootarg.inc").write_text(cut(binding, "bool coherent_dma_wanted("))
            exe = Path(tmp) / "nvme_bootarg_driver"
            subprocess.run(
                [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", tmp,
                 TESTS / "nvme_bootarg_driver.cpp", "-o", exe],
                check=True,
            )
            subprocess.run([exe], check=True)
            # the binding asks for it
            self.assertIn("hw.coherent_dma = coherent_dma_wanted();", binding)


if __name__ == "__main__":
    unittest.main()
