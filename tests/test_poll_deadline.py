"""A bounded poll must not report a timeout for something that happened before it last looked."""

import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestPollDeadline(unittest.TestCase):
    def test_checked_after_deadline(self):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        source = (KEXT / "malum_platform.hpp").read_text()
        at = source.index("template <typename Pred>\ninline bool wait_us_until(")
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "poll_deadline.inc").write_text(source[at:source.index("\n}\n", at) + 3])
            exe = Path(tmp) / "poll_deadline_driver"
            subprocess.run(
                [cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", tmp,
                 TESTS / "poll_deadline_driver.cpp", "-o", exe],
                check=True,
            )
            subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main()
