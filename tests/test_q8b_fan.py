"""Host tests for the Q8B fan curve and PMIC PWM takeover (no hardware, no KPIs)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestQ8BFan(unittest.TestCase):
    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "q8b_fan"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "q8b_fan_driver.cpp", KEXT / "q8b_fan.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 7, r.stdout)
        self.assertIn("q8b_fan PASS", r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "q8b_fan.cpp"], check=True)


if __name__ == "__main__":
    unittest.main()
