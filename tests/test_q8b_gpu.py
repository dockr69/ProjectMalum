"""Host tests for the KPI-free A690 GPU slices in malum-kext (no hardware, no KPIs)."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
FNV_PIN = "0x1f4850fd"  # PDDRMmsm pd_msm_a6xx.c @ 6c726b7 (a6xx_hw_init), UCHE trap/range at Linux values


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


class TestA690Vm(unittest.TestCase):
    """P3: a client's address space (buffers, handles, guard pages, busy and quarantined buffers)."""

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_a690_vm"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_a690_vm_driver.cpp", KEXT / "gpu_a690_vm.cpp",
                            KEXT / "gpu_smmu.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 13, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", "-I", KEXT, KEXT / "gpu_a690_vm.cpp"], check=True)


class TestSwapPace(unittest.TestCase):
    """A swap waits for its tick on the timer's thread, not with the display's gate held."""

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "iomfb_pace"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "iomfb_pace_driver.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 10, r.stdout)


class TestA690Queue(unittest.TestCase):
    """P3: submissions from two clients through the kernel ring against a fake CP."""

    SOURCES = ("gpu_a690_queue.cpp", "gpu_a690_vm.cpp", "gpu_smmu.cpp", "gpu_ring.cpp")

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_a690_queue"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_a690_queue_driver.cpp", *(KEXT / s for s in self.SOURCES),
                            "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 8, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", "-I", KEXT, KEXT / "gpu_a690_queue.cpp"], check=True)


class TestA690Screen(unittest.TestCase):
    """The screen as a GPU buffer: who may import it, and its size."""

    def test_rules(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "q8b_gpu_screen"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "q8b_gpu_screen_driver.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class TestA690Service(unittest.TestCase):
    """P3: the service core (clients, msm-style params and flags, deferred close, retirement, hangs)."""

    SOURCES = ("gpu_a690_service.cpp", "gpu_a690_queue.cpp", "gpu_a690_vm.cpp", "gpu_smmu.cpp", "gpu_ring.cpp")

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_a690_service"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, "-I", TESTS, TESTS / "gpu_a690_service_driver.cpp",
                            *(KEXT / s for s in self.SOURCES),
                            "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 16, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-fno-builtin", "-Wall",
                        "-Wextra", "-Werror", "-fsyntax-only", "-I", KEXT, KEXT / "gpu_a690_service.cpp"], check=True)


class TestA690UserClient(unittest.TestCase):
    """P3: the user client's method table (decoding and rejection of malformed calls)."""

    SOURCES = ("gpu_a690_uc.cpp", *TestA690Service.SOURCES)

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_a690_uc"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, "-I", TESTS, TESTS / "gpu_a690_uc_driver.cpp",
                            *(KEXT / s for s in self.SOURCES), "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 7, r.stdout)

    def test_no_fp_registers(self) -> None:
        """Kernel code must not touch FP/SIMD registers: every P3 module compiles with -mgeneral-regs-only."""
        cxx = shutil.which("clang++")
        if not cxx or sys.platform != "darwin":
            self.skipTest("needs Apple clang")
        with tempfile.TemporaryDirectory() as tmp:
            for src in ("gpu_a690_vm.cpp", "gpu_a690_queue.cpp", "gpu_a690_service.cpp", "gpu_a690_uc.cpp"):
                subprocess.run([cxx, "-target", "arm64-apple-macos14", "-std=c++20", "-ffreestanding",
                                "-fno-exceptions", "-fno-rtti", "-fno-builtin", "-mgeneral-regs-only", "-O2", "-Wall",
                                "-Wextra", "-Werror", "-I", KEXT, "-c", KEXT / src, "-o", Path(tmp) / "x.o"],
                               check=True)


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
        self.assertEqual(r.stdout.count("PASS "), 8, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", KEXT / "gpu_gpucc.cpp"], check=True)



class TestDdrVote(unittest.TestCase):
    """q8b_ddr_vote: nothing by default, reading only at level 1, the RPMh request at level 2."""

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_ddr"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                            "-I", KEXT, TESTS / "gpu_ddr_driver.cpp", KEXT / "q8b_ddr_vote.cpp", "-o", exe],
                           check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 6, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", "-I", KEXT, KEXT / "q8b_ddr_vote.cpp"], check=True)


class TestGpuClock(unittest.TestCase):
    """The GX clock while there is no work (gpu_a690_clock)."""

    def test_scenarios(self) -> None:
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "gpu_clock"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", KEXT,
                            TESTS / "gpu_a690_clock_driver.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


class TestGpuSpike(unittest.TestCase):
    """P2 spike orchestration (gpu_spike): gates, firmware checks, step order, bounded failures."""

    SOURCES = ("gpu_spike.cpp", "gpu_spike_mem.cpp", "gpu_spike_gmu.cpp", "gpu_spike_cp.cpp", "gpu_spike_cs.cpp",
               "gpu_spike_recover.cpp", "gpu_spike_irq.cpp", "gpu_a690_cs.cpp", "gpu_spike_draw.cpp", "gpu_a690_draw.cpp", "gpu_gpucc.cpp", "gpu_gmu.cpp",
               "gpu_gmu_boot.cpp", "gpu_smmu.cpp", "gpu_ring.cpp",
               "gpu_a690_init.cpp", "gpu_a690_service.cpp", "gpu_a690_queue.cpp", "gpu_a690_vm.cpp")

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
        self.assertEqual(r.stdout.count("PASS "), 33, r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", "-I", KEXT, *(KEXT / s for s in self.SOURCES[:9])], check=True)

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


MESA_SRC = Path(os.environ.get("MESA_SRC", Path.home() / "Downloads" / "mesa-pin"))
MESA_XML = ("adreno_common", "adreno_pm4", "a6xx_enums", "a7xx_enums", "a8xx_enums", "a6xx", "a6xx_descriptors")


class TestA690Cs(unittest.TestCase):
    """The compute dispatch IB (gpu_a690_cs) and the generated cs_iota include."""

    def build(self, tmp: Path, src: str, *extra: str) -> Path:
        cxx = shutil.which("clang++") or shutil.which("g++")
        exe = tmp / Path(src).stem
        subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", *extra,
                        "-I", KEXT, TESTS / src, KEXT / "gpu_a690_cs.cpp", "-o", exe], check=True)
        return exe

    def test_inputs_and_bounds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            r = subprocess.run([self.build(Path(tmp), "gpu_a690_cs_driver.cpp")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("PASS gpu_a690_cs", r.stdout)

    @unittest.skipUnless((MESA_SRC / "src/freedreno/registers/gen_header.py").is_file(), "set MESA_SRC to Mesa")
    def test_words_match_mesa(self) -> None:
        """Every register, field, opcode and descriptor word against Mesa's generated a6xx headers."""
        regs = MESA_SRC / "src/freedreno/registers"
        with tempfile.TemporaryDirectory() as tmp:
            for x in MESA_XML:
                out = subprocess.run([sys.executable, regs / "gen_header.py", "--rnn", regs, "--xml",
                                      regs / "adreno" / f"{x}.xml", "c-defines"], check=True, capture_output=True)
                (Path(tmp) / f"{x}.xml.h").write_bytes(out.stdout)
            r = subprocess.run([self.build(Path(tmp), "gpu_a690_cs_ref.cpp", "-Wno-unused-function", "-I", tmp)],
                               capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 5, r.stdout)

    @unittest.skipUnless(os.environ.get("AIR2IR3_BIN"), "set AIR2IR3_BIN to a built air2ir3")
    def test_includes_are_current(self) -> None:
        for entry, ns in (("cs_iota", "gpu_iota"), ("cs_saxpy", "gpu_saxpy")):
            src = f"malum-air2v3d/tests/air/{entry}.ll"
            with self.subTest(entry), tempfile.TemporaryDirectory() as tmp:
                subprocess.run([os.environ["AIR2IR3_BIN"], TESTS.parent / src, "--entry", entry, "--out-dir", tmp],
                               check=True, capture_output=True)
                out = Path(tmp) / "out.inc"
                subprocess.run([sys.executable, KEXT / "gen_gpu_cs.py", Path(tmp) / f"{entry}.cs.json",
                                "--namespace", ns, "--source", src, "-o", out], check=True)
                self.assertEqual(out.read_text(), (KEXT / f"{ns}_cs.inc").read_text())


class TestA690Draw(unittest.TestCase):
    """The sysmem draw IB (gpu_a690_draw) and the generated rect_vs / green_fs includes."""

    def build(self, tmp: Path, src: str, *extra: str) -> Path:
        cxx = shutil.which("clang++") or shutil.which("g++")
        exe = tmp / Path(src).stem
        subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", *extra,
                        "-I", KEXT, TESTS / src, KEXT / "gpu_a690_draw.cpp", "-o", exe], check=True)
        return exe

    def test_inputs_and_bounds(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            r = subprocess.run([self.build(Path(tmp), "gpu_a690_draw_driver.cpp")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("PASS gpu_a690_draw", r.stdout)

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                        "-Werror", "-fsyntax-only", "-I", KEXT, KEXT / "gpu_a690_draw.cpp"], check=True)

    @unittest.skipUnless((MESA_SRC / "src/freedreno/registers/gen_header.py").is_file(), "set MESA_SRC to Mesa")
    def test_words_match_mesa(self) -> None:
        """Every register, field and packet against Mesa's generated a6xx headers (turnip's r3d path)."""
        regs = MESA_SRC / "src/freedreno/registers"
        with tempfile.TemporaryDirectory() as tmp:
            for x in MESA_XML:
                out = subprocess.run([sys.executable, regs / "gen_header.py", "--rnn", regs, "--xml",
                                      regs / "adreno" / f"{x}.xml", "c-defines"], check=True, capture_output=True)
                (Path(tmp) / f"{x}.xml.h").write_bytes(out.stdout)
            r = subprocess.run([self.build(Path(tmp), "gpu_a690_draw_ref.cpp", "-Wno-unused-function", "-I", tmp)],
                               capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 3, r.stdout)

    @unittest.skipUnless(os.environ.get("AIR2IR3_BIN"), "set AIR2IR3_BIN to a built air2ir3")
    def test_includes_are_current(self) -> None:
        for entry, stage, ns in (("vs_rect", "vs", "gpu_rect_vs"), ("fs_green", "fs", "gpu_green_fs")):
            src = f"malum-air2v3d/tests/air/{entry}.ll"
            with self.subTest(entry), tempfile.TemporaryDirectory() as tmp:
                subprocess.run([os.environ["AIR2IR3_BIN"], TESTS.parent / src, "--entry", entry, "--out-dir", tmp],
                               check=True, capture_output=True)
                out = Path(tmp) / "out.inc"
                subprocess.run([sys.executable, KEXT / "gen_gpu_cs.py", Path(tmp) / f"{entry}.{stage}.json",
                                "--namespace", ns, "--source", src, "-o", out], check=True)
                self.assertEqual(out.read_text(), (KEXT / f"{ns}.inc").read_text())


class TestA690Probe(unittest.TestCase):
    """The board's user-space probe (malum-xlate/q8b/a690_probe.c) builds and sends the submit size the kernel
    expects: header + IbRef[1] + u32[1] = 28 bytes."""

    def test_builds(self) -> None:
        cc = shutil.which("clang")
        if not cc or sys.platform != "darwin":
            self.skipTest("needs clang on macOS (IOKit)")
        src = TESTS.parent / "malum-xlate" / "q8b" / "a690_probe.c"
        with tempfile.TemporaryDirectory() as tmp:
            subprocess.run([cc, "-arch", "arm64", "-O2", "-Wall", "-Wextra", "-Werror", "-o", Path(tmp) / "p", src,
                            "-framework", "IOKit", "-framework", "IOSurface",
                        "-framework", "CoreFoundation"], check=True)
        text = src.read_text()
        self.assertIn("offsetof(struct SubmitBlob, bos) + sizeof b.bos", text)


class TestMalumMsm(unittest.TestCase):
    """The Turnip msm shim (malum-vk/malum_msm.c) end to end over the kernel's method table, service and fake CP;
    and its IOKit backend builds on macOS."""

    VK = TESTS.parent / "malum-vk"

    def test_scenarios(self) -> None:
        cc, cxx = shutil.which("clang"), shutil.which("clang++")
        if not cc or not cxx:
            self.skipTest("needs clang")
        flags = ["-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined"]
        with tempfile.TemporaryDirectory() as tmp:
            obj, exe = Path(tmp) / "malum_msm.o", Path(tmp) / "malum_msm"
            subprocess.run([cc, "-std=c11", *flags, "-c", self.VK / "malum_msm.c", "-o", obj], check=True)
            subprocess.run([cxx, "-std=c++20", *flags, "-I", KEXT, "-I", TESTS, "-I", self.VK,
                            TESTS / "malum_msm_driver.cpp", obj, *(KEXT / s for s in TestA690UserClient.SOURCES),
                            "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 9, r.stdout)

    def test_iokit_backend_builds(self) -> None:
        cc = shutil.which("clang")
        if not cc or sys.platform != "darwin":
            self.skipTest("needs clang on macOS (IOKit)")
        with tempfile.TemporaryDirectory() as tmp:
            for src in ("malum_msm.c", "malum_msm_iokit.c"):
                subprocess.run([cc, "-std=c11", "-arch", "arm64", "-Wall", "-Wextra", "-Werror", "-c",
                                self.VK / src, "-o", Path(tmp) / "x.o"], check=True)


TURNIP_WORK = Path(os.environ.get("MALUM_TURNIP_WORK", Path.home() / "Downloads" / "malum-turnip"))


class TestLibdrmMalum(unittest.TestCase):
    """The libdrm subset Turnip links against (malum-vk/libdrm_malum.c) on the fake backend; and the real Turnip
    (built by malum-vk/turnip/build_turnip_macos.sh --fake) through it, if that build exists."""

    VK = TESTS.parent / "malum-vk"
    LIBDRM = TURNIP_WORK / "libdrm-2.4.124"

    def test_descriptors_and_conventions(self) -> None:
        cc, cxx = shutil.which("clang"), shutil.which("clang++")
        if not cc or not cxx or sys.platform != "darwin":
            self.skipTest("needs clang on macOS")
        if not (self.LIBDRM / "xf86drm.h").exists():
            self.skipTest("libdrm headers: run malum-vk/turnip/build_turnip_macos.sh once")
        flags = ["-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined"]
        with tempfile.TemporaryDirectory() as tmp:
            t = Path(tmp)
            subprocess.run([cc, "-std=c11", *flags, "-I", self.LIBDRM, "-I", self.LIBDRM / "include" / "drm",
                            "-I", self.VK, "-c", self.VK / "libdrm_malum.c", "-o", t / "a.o"], check=True)
            subprocess.run([cc, "-std=c11", *flags, "-I", self.VK, "-c", self.VK / "malum_msm.c", "-o", t / "b.o"],
                           check=True)
            subprocess.run([cxx, "-std=c++20", *flags, "-I", KEXT, "-I", TESTS, "-I", self.VK,
                            TESTS / "libdrm_malum_driver.cpp", TESTS / "turnip_fake_backend.cpp", t / "a.o", t / "b.o",
                            "-framework", "IOSurface", "-framework", "CoreFoundation",
                            *(KEXT / s for s in TestA690UserClient.SOURCES), "-o", t / "x"], check=True)
            r = subprocess.run([t / "x"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.count("PASS "), 7, r.stdout)

    def test_turnip_smoke(self) -> None:
        out = TURNIP_WORK / "out-fake"
        if not (out / "turnip_smoke").exists():
            self.skipTest("no fake Turnip build: malum-vk/turnip/build_turnip_macos.sh --fake")
        r = subprocess.run([out / "turnip_smoke", out / "libvulkan_freedreno.dylib", "--no-gpu"],
                           capture_output=True, text=True, timeout=120, env={**os.environ, "MALUM_FAKE_REPORT": "1"})
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("PASS turnip_smoke", r.stdout)
        self.assertIn("Adreno (TM) 690", r.stdout)
        self.assertIn("PASS fill_fence", r.stdout)
        m = re.search(r"malum fake CP: (\d+) IBs", r.stderr)
        self.assertTrue(m and int(m.group(1)) > 0, r.stderr)  # the fill's command buffer reached the ring

    def test_turnip_surface(self) -> None:
        """An IOSurface as VkDeviceMemory: import, refusals, pitch limits, a clear to its address, close order."""
        out = TURNIP_WORK / "out-fake"
        if not (out / "turnip_surface").exists():
            self.skipTest("no fake Turnip build with surfaces: malum-vk/turnip/build_turnip_macos.sh --fake")
        r = subprocess.run([out / "turnip_surface", out / "libvulkan_freedreno.dylib", "--no-gpu"],
                           capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        for step in ("pitch_alignment", "import_again", "clear_targets_surface", "nothing_left", "turnip_surface"):
            self.assertIn(f"PASS {step}\n", r.stdout)
