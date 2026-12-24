"""Host tests for the MT7925 USB Bluetooth bring-up and data path (malum-kext/mt7925_bt.*) against the fake device
in tests/mt7925_bt_fake.hpp. Set MALUM_MT7925_BT_FW to a copy of linux-firmware's
mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin to also download the real image into the fake."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
SOURCES = ["mt7925_bt.cpp", "mt7925_bt_fw.cpp"]


class TestMt7925Bt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "mt7925_bt"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", KEXT, TESTS / "mt7925_bt.cpp", *[KEXT / s for s in SOURCES], "-o", cls.exe], check=True)

    def scenario(self, name: str, *args: str) -> str:
        r = subprocess.run([self.exe, name, *args], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)
        return r.stdout

    def test_brings_up_in_order(self) -> None:
        """Chip id, sections with a download size in 250-byte blocks, endpoint reset, enable, HCI reset, version."""
        self.scenario("brings_up_in_order")

    def test_skips_loaded_and_waits_for_busy(self) -> None:
        self.scenario("skips_loaded_and_waits_for_busy")

    def test_no_answer_is_bounded(self) -> None:
        self.scenario("no_answer_is_bounded")

    def test_failure_status_is_named(self) -> None:
        self.scenario("failure_status_is_named")

    def test_short_and_oversized_answers(self) -> None:
        self.scenario("short_and_oversized_answers")

    def test_unplug_in_the_middle(self) -> None:
        self.scenario("unplug_in_the_middle")

    def test_reassembles_split_and_joined_packets(self) -> None:
        self.scenario("reassembles_split_and_joined_packets")

    def test_drops_what_cannot_be_delivered(self) -> None:
        self.scenario("drops_what_cannot_be_delivered")

    def test_sends_commands_and_acl(self) -> None:
        self.scenario("sends_commands_and_acl")

    def test_finds_the_interface(self) -> None:
        """Interrupt IN and the bulk pair of the e0/01/01 interface, from a descriptor that may be cut anywhere."""
        self.scenario("finds_the_interface")

    def test_reads_the_bundle_node(self) -> None:
        """/chosen/malum-bt-fw: place and file name as make_bundle.py --bt-fw writes them."""
        self.scenario("reads_the_bundle_node")

    def test_real_firmware(self) -> None:
        path = os.environ.get("MALUM_MT7925_BT_FW", "")
        if not path or not Path(path).is_file():
            self.skipTest("MALUM_MT7925_BT_FW not set to the firmware file")
        print(self.scenario("real_firmware", path).splitlines()[0])

    def test_freestanding(self) -> None:
        cxx = shutil.which("clang++")
        if not cxx:
            self.skipTest("no clang++")
        for source in SOURCES:
            subprocess.run([cxx, "-std=c++20", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-Wall", "-Wextra",
                            "-Werror", "-fsyntax-only", "-I", KEXT, KEXT / source], check=True)


if __name__ == "__main__":
    unittest.main()
