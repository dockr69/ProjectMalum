"""Host tests for the SMEM reader behind the Q8B ADSP probe (malum-kext/q8b_smem.*) against tests/q8b_smem.cpp.
The image layout follows Linux drivers/soc/qcom/smem.c and smp2p.c; the item and bit numbers follow sc8280xp.dtsi."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestQ8bSmem(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "q8b_smem"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", KEXT, TESTS / "q8b_smem.cpp", KEXT / "q8b_smem.cpp", "-o", cls.exe], check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_finds_partition_and_items(self) -> None:
        """The APPS partition for a remote (either host order), uncached and cached items with their sizes."""
        self.scenario("finds_partition_and_items")

    def test_falls_back_to_the_global_partition(self) -> None:
        """Without a private partition the item is looked up in the global one (hosts 0xfffe), as Linux does."""
        self.scenario("falls_back_to_the_global_partition")

    def test_reads_the_adsp_ready_bit(self) -> None:
        """Item 443, entry "slave-kernel": bit 1 ready, bit 0 fatal."""
        self.scenario("reads_the_adsp_ready_bit")

    def test_reports_each_missing_step(self) -> None:
        """No table, no partition, no item, no "$SMP" magic, no entry: each reported as its own state."""
        self.scenario("reports_each_missing_step")

    def test_survives_corrupt_tables(self) -> None:
        """Huge entry counts, partitions past the region, wrapping sizes, bad canaries, mismatched headers."""
        self.scenario("survives_corrupt_tables")

    def test_describes_the_smp2p_item(self) -> None:
        """Header and entries as the probe logs them; the remote's entry count is bounded."""
        self.scenario("describes_the_smp2p_item")

    def test_an_item_without_entries_is_not_off(self) -> None:
        """Today's board state (item, no entry) is no proof that the DSP is off: the fan is left to it."""
        self.scenario("an_item_without_entries_is_not_off")

    def test_reads_the_crash_reason(self) -> None:
        """Global item 423 (adsp), cut and made printable."""
        self.scenario("reads_the_crash_reason")


if __name__ == "__main__":
    unittest.main()
