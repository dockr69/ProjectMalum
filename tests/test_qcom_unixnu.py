"""Host tests for the GLINK, GPR and SMP2P code taken from UniXNU-sheng into malum-kext/qcom_unixnu (the transport
for Q8B audio through the ADSP), run through tests/qcom_unixnu_harness.c with ASan/UBSan where available."""
from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
SRC = REPO_ROOT / "malum-kext" / "qcom_unixnu"
CC = os.environ.get("CC", "cc")


class TestQcomUnixnu(unittest.TestCase):
    tmp: Path
    exe: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = Path(tempfile.mkdtemp(prefix="malum-qcom-unixnu-"))
        cls.exe = cls.tmp / "qcom_unixnu"
        flags = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", f"-I{SRC}"]
        srcs = [str(REPO_ROOT / "tests" / "qcom_unixnu_harness.c"),
                *(str(SRC / n) for n in ("QcomGlink.c", "QcomSmem.c", "QcomSmp2p.c", "ShengGpr.c"))]
        san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        if subprocess.run([CC, *flags, *san, *srcs, "-o", str(cls.exe)], capture_output=True).returncode:
            subprocess.run([CC, *flags, *srcs, "-o", str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls) -> None:
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([str(self.exe), name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_glink_loopback(self) -> None:
        self.scenario("glink_loopback")

    def test_glink_corrupt_fifo_stops(self) -> None:
        self.scenario("glink_corrupt_fifo_stops")

    def test_glink_owns_its_indices(self) -> None:
        self.scenario("glink_owns_its_indices")

    def test_gpr_layout(self) -> None:
        self.scenario("gpr_layout")

    def test_gpr_spf_ready(self) -> None:
        self.scenario("gpr_spf_ready")

    def test_smp2p_layout(self) -> None:
        self.scenario("smp2p_layout")

    def test_smem_alloc_find(self) -> None:
        self.scenario("smem_alloc_find")

    def test_smem_unaligned_is_corrupt(self) -> None:
        self.scenario("smem_unaligned_is_corrupt")

    def test_smem_free_marks_stay_inside(self) -> None:
        self.scenario("smem_free_marks_stay_inside")

    def test_provenance_is_recorded(self) -> None:
        text = (SRC / "PROVENANCE.md").read_text()
        self.assertIn("2b4662bca3615c412d73f565cc78d0d57639986e", text)
        for f in sorted(SRC.glob("*.[ch]")):
            self.assertIn(f.name, text)
            self.assertIn("SPDX-License-Identifier: BSD-2-Clause-Patent", f.read_text().splitlines()[0])


if __name__ == "__main__":
    unittest.main()
