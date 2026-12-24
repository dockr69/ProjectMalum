"""Host tests for the Q8B thermal guard, EPSS report and register dumps (no hardware, no KPIs)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestQ8BThermal(unittest.TestCase):
    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "q8b_thermal"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "q8b_thermal_driver.cpp", KEXT / "q8b_thermal.cpp", "-o", exe],
                           check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 11, r.stdout)
        self.assertIn("q8b_thermal PASS", r.stdout)

    def test_regdump(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "q8b_regdump"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "q8b_regdump_driver.cpp", KEXT / "q8b_regdump.cpp", "-o", exe],
                           check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("q8b_regdump PASS", r.stdout)

    def test_cpufreq(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "q8b_cpufreq"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "q8b_cpufreq_driver.cpp", KEXT / "q8b_cpufreq.cpp", "-o", exe],
                           check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("q8b_cpufreq PASS", r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "q8b_thermal.cpp", KEXT / "q8b_regdump.cpp",
                        KEXT / "q8b_cpufreq.cpp"], check=True)

    def test_limits_stay_under_the_soc_trips(self) -> None:
        # sc8280xp.dtsi: CPU/GPU critical trips at 110 C; the guard must never allow a limit above 105 C
        text = (KEXT / "q8b_thermal.hpp").read_text()
        self.assertIn("kCritDefault = 1050", text)
        self.assertIn("kCritMax = 1050", text)


if __name__ == "__main__":
    unittest.main()
