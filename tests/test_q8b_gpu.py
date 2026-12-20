"""Host tests for the KPI-free A690 GPU slices in malum-kext (no hardware, no KPIs)."""
import os
import re
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
FNV_PIN = "0xe0dfdee4"  # recomputed from PDDRMmsm pd_msm_a6xx.c @ 6c726b7 (a6xx_hw_init)


class TestA690Init(unittest.TestCase):
    def test_hw_init_sequence(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_a690_init"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            f"-DFNV_PIN={FNV_PIN}u", "-I", KEXT, TESTS / "gpu_a690_init_driver.cpp",
                            KEXT / "gpu_a690_init.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("gpu_a690_init PASS", r.stdout)

    def test_freestanding(self) -> None:
        """The kext build is freestanding: the module must compile without the hosted library."""
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "gpu_a690_init.cpp"], check=True)

    def test_provenance_notice(self) -> None:
        text = (KEXT / "gpu_a690_init.hpp").read_text()
        self.assertIn("6c726b7b339d3bf6b71544f23198d8774e521647", text)
        self.assertTrue(re.search(r"MPL-2\.0 OR BSD-2-Clause OR MIT", text))


class TestGpuSmmu(unittest.TestCase):
    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_smmu"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_smmu_driver.cpp", KEXT / "gpu_smmu.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 12, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "gpu_smmu.cpp"], check=True)


class TestGmu(unittest.TestCase):
    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_gmu"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_gmu_driver.cpp", KEXT / "gpu_gmu.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 8, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "gpu_gmu.cpp"], check=True)


class TestGpuRing(unittest.TestCase):
    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_ring"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_ring_driver.cpp", KEXT / "gpu_ring.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 8, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "gpu_ring.cpp"], check=True)


class TestGmuBoot(unittest.TestCase):
    def test_boot_data(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_gmu_boot"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_gmu_boot_driver.cpp", KEXT / "gpu_gmu_boot.cpp", "-o", exe],
                           check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("gpu_gmu_boot PASS", r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "gpu_gmu_boot.cpp"], check=True)


class TestGpucc(unittest.TestCase):
    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_gpucc"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_gpucc_driver.cpp", KEXT / "gpu_gpucc.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 6, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "gpu_gpucc.cpp"], check=True)



class TestGpuSpike(unittest.TestCase):
    """P2 spike orchestration (gpu_spike): gates, firmware checks, step order, bounded failures."""

    SOURCES = ("gpu_spike.cpp", "gpu_spike_mem.cpp", "gpu_spike_gmu.cpp", "gpu_spike_cp.cpp", "gpu_gpucc.cpp",
               "gpu_gmu.cpp", "gpu_gmu_boot.cpp", "gpu_smmu.cpp", "gpu_ring.cpp", "gpu_a690_init.cpp")

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_spike"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_spike_driver.cpp", *(KEXT / s for s in self.SOURCES),
                            "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("FAIL", r.stdout)
        self.assertEqual(r.stdout.count("PASS "), 17, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", "-I", KEXT, *(KEXT / s for s in self.SOURCES[:4])], check=True)

    @unittest.skipUnless(os.environ.get("Q8B_GPU_FW"), "set Q8B_GPU_FW to a directory with a660_sqe.fw, a660_gmu.bin")
    def test_real_firmware(self) -> None:
        """The linux-firmware images (never committed) through steps 0-9 against the fake GMU and CP."""
        fw = Path(os.environ["Q8B_GPU_FW"])
        cxx = shutil.which("clang++") or shutil.which("g++")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_spike"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_spike_driver.cpp", *(KEXT / s for s in self.SOURCES),
                            "-o", exe], check=True)
            r = subprocess.run([exe, fw / "a660_sqe.fw", fw / "a660_gmu.bin"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("PASS real_firmware", r.stdout)


if __name__ == "__main__":
    unittest.main()
