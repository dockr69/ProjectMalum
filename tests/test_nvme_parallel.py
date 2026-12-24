"""Many NVMe commands at once (nvme_parallel.hpp), with threads against a model drive."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent


class TestNvmeParallel(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.exe = Path(cls.tmp.name) / "nvme_parallel"
        subprocess.run([cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-pthread",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", TESTS.parent / "malum-kext",
                        TESTS / "nvme_parallel_driver.cpp", "-o", cls.exe], check=True)

    def test_scenarios(self):
        for name in ("many", "pollers", "stray", "error", "lost", "dead", "stuck", "refused", "drain"):
            with self.subTest(name):
                r = subprocess.run([self.exe, name], capture_output=True, text=True, timeout=60)
                self.assertEqual((r.returncode, r.stdout), (0, "OK\n"), r.stderr)


if __name__ == "__main__":
    unittest.main()
