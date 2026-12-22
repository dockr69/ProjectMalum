"""Host tests for the MT7925 Bluetooth firmware parser and WMT download framing (malum-kext/mt7925_bt_fw.*)
against the scenarios in tests/mt7925_bt_fw.cpp. The image layout follows Linux drivers/bluetooth/btmtk.c
(btmtk_setup_firmware_79xx); the firmware itself is never in the repo: set MALUM_MT7925_BT_FW to a copy of
linux-firmware's mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin to also check the real file."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"


class TestMt7925BtFw(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "mt7925_bt_fw"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", KEXT, TESTS / "mt7925_bt_fw.cpp", KEXT / "mt7925_bt_fw.cpp", "-o", cls.exe], check=True)

    def scenario(self, name: str, *args: str) -> str:
        r = subprocess.run([self.exe, name, *args], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)
        return r.stdout

    def test_parses_header_and_sections(self) -> None:
        """Header (hw/sw version, build time), section maps, payload and 52-byte spec pointers."""
        self.scenario("parses_header_and_sections")

    def test_rejects_bad_images(self) -> None:
        """Short file, no sections, a section count that overflows, truncated maps, payload out of bounds."""
        self.scenario("rejects_bad_images")

    def test_wmt_command_layout(self) -> None:
        """HCI 0xfc6f carrying dir=1, op, dlen+1, flag, data; refuses blocks over 250 bytes and small buffers."""
        self.scenario("wmt_command_layout")

    def test_announce_carries_spec(self) -> None:
        """Each section starts with mode byte 0 plus the section's 52-byte download spec."""
        self.scenario("announce_carries_spec")

    def test_chunks_follow_start_continue_end(self) -> None:
        """250-byte blocks flagged start, continue, end; a single block is sent as start only."""
        self.scenario("chunks_follow_start_continue_end")

    def test_firmware_name_from_version(self) -> None:
        """mediatek/mt7925/BT_RAM_CODE_MT7925_1_<n>_hdr.bin, n = low byte of the chip's fw version + 1."""
        self.scenario("firmware_name_from_version")

    def test_real_firmware(self) -> None:
        """The linux-firmware image parses and every section lies inside the file."""
        path = os.environ.get("MALUM_MT7925_BT_FW", "")
        if not path or not Path(path).is_file():
            self.skipTest("MALUM_MT7925_BT_FW not set to the firmware file")
        print(self.scenario("real_firmware", path).splitlines()[0])


if __name__ == "__main__":
    unittest.main()
