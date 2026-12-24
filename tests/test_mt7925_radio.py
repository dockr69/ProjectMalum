"""MT7925 radio setup, scan and the parsers of what comes from the air, on the fake card and under a fuzzer
(tests/mt7925_radio_driver.cpp, tests/wlan_driver.cpp)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PARSERS = ["malum-kext/wlan_frames.cpp", "malum-kext/mt7925_rx.cpp"]
CARD = ["malum-kext/mt7925_core.cpp", "malum-kext/mt7925_dma.cpp", "malum-kext/mt7925_mcu.cpp",
        "malum-kext/mt7925_radio.cpp", *PARSERS]
LINK = [*CARD, "malum-kext/mt7925_sta.cpp", "malum-kext/mt7925_link.cpp", "malum-kext/mt7925_control.cpp"]
FLAGS = ["-std=c++20", "-g", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
         "-fno-sanitize-recover=all"]


def build(out, driver, sources):
    cxx = shutil.which("clang++") or shutil.which("g++")
    subprocess.run([cxx, *FLAGS, *[str(ROOT / s) for s in [driver, *sources]], "-o", out], check=True)


class Drivers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.radio = str(Path(cls.tmp.name) / "radio")
        cls.parsers = str(Path(cls.tmp.name) / "parsers")
        build(cls.radio, "tests/mt7925_radio_driver.cpp", CARD)
        build(cls.parsers, "tests/wlan_driver.cpp", PARSERS)
        cls.link = str(Path(cls.tmp.name) / "link")
        build(cls.link, "tests/mt7925_link_driver.cpp", LINK)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_scenario(self, exe, name):
        r = subprocess.run([exe, name], capture_output=True, text=True, timeout=300)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue(r.stdout.endswith("OK\n"), r.stdout)

    def test_beacons_and_security_types(self):
        self.run_scenario(self.parsers, "beacons")

    def test_scan_table(self):
        self.run_scenario(self.parsers, "table")

    def test_join_frames(self):
        self.run_scenario(self.parsers, "join")

    def test_data_frames_to_ethernet(self):
        self.run_scenario(self.parsers, "ethernet")

    def test_receive_descriptor(self):
        self.run_scenario(self.parsers, "descriptor")

    def test_fuzz_parsers(self):
        self.run_scenario(self.parsers, "fuzz")

    def test_setup_and_interface(self):
        self.run_scenario(self.radio, "setup")

    def test_regulatory_tables(self):
        self.run_scenario(self.radio, "clc")

    def test_domain_and_channels(self):
        self.run_scenario(self.radio, "domain")

    def test_scan(self):
        self.run_scenario(self.radio, "scan")

    def test_join(self):
        self.run_scenario(self.link, "join")

    def test_user_client_requests(self):
        self.run_scenario(self.link, "control")

    def test_join_failures(self):
        self.run_scenario(self.link, "failures")

    def test_keys_data_and_replay(self):
        self.run_scenario(self.link, "keys_and_data")

    def test_transmit_buffers(self):
        self.run_scenario(self.link, "buffers")

    def test_deauth_and_lost_signal(self):
        self.run_scenario(self.link, "loss")


if __name__ == "__main__":
    unittest.main()
