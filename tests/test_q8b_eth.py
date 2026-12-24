"""Host tests for the Q8B Ethernet driver (malum-kext/tc956x_*) against the register model in
tests/tc956x_driver.cpp."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
SOURCES = ["tc956x_common.cpp", "tc956x_mac.cpp", "tc956x_diag.cpp", "qep8121_phy.cpp"]
LOADER = TESTS.parent / "malum-xlate" / "q8b"


class TestTc956x(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "tc956x_driver"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", KEXT,
                        TESTS / "tc956x_driver.cpp", *(KEXT / s for s in SOURCES), "-o", cls.exe], check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_common_bits(self) -> None:
        """Function 0 clocks and resets as Linux tc956x_pci leaves them; other bits survive."""
        self.scenario("common_bits")

    def test_stop_halts_dma_and_mac(self) -> None:
        """Before power-off: TX DMA, transmitter, receiver, RX DMA stopped in that order."""
        self.scenario("stop_halts_dma_and_mac")

    def test_common_order(self) -> None:
        """MSIGEN off around the TAMAP; PHY resets held >= 11 ms and released >= 70 ms before return."""
        self.scenario("common_order")

    def test_tamap_contents(self) -> None:
        self.scenario("tamap_contents")

    def test_firmware_tamap_reported(self) -> None:
        self.scenario("firmware_tamap_reported")

    def test_msigen_masked(self) -> None:
        """The driver polls: every MSIGEN output stays off."""
        self.scenario("msigen_masked")

    def test_dead_function_is_refused(self) -> None:
        self.scenario("dead_function_is_refused")

    def test_port_bring_up(self) -> None:
        self.scenario("port_bring_up")

    def test_port_needs_common(self) -> None:
        self.scenario("port_needs_common")

    def test_descriptor_addresses_offset(self) -> None:
        self.scenario("descriptor_addresses_offset")

    def test_ring_len_and_erratum(self) -> None:
        self.scenario("ring_len_and_erratum")

    def test_tx_full_returns_minus_one_then_recovers(self) -> None:
        self.scenario("tx_full_returns_minus_one_then_recovers")

    def test_rx_poll_budget(self) -> None:
        self.scenario("rx_poll_budget")

    def test_rx_ring_holds_a_late_poll(self) -> None:
        self.scenario("rx_ring_holds_a_late_poll")

    def test_frame_across_descriptors_is_dropped(self) -> None:
        self.scenario("frame_across_descriptors_is_dropped")

    def test_speed_change_reinits_pma(self) -> None:
        self.scenario("speed_change_reinits_pma")

    def test_pma_timeout_fails_init(self) -> None:
        self.scenario("pma_timeout_fails_init")

    def test_dma_reset_timeout_fails_init(self) -> None:
        self.scenario("dma_reset_timeout_fails_init")

    def test_dma_area_checked(self) -> None:
        self.scenario("dma_area_checked")

    def test_mdio_c22_c45(self) -> None:
        self.scenario("mdio_c22_c45")

    def test_filter_modes(self) -> None:
        self.scenario("filter_modes")

    def test_phy_id_accepted(self) -> None:
        self.scenario("phy_id_accepted")

    def test_phy_id_other_refused(self) -> None:
        self.scenario("phy_id_other_refused")

    def test_aneg_2500_advertised(self) -> None:
        self.scenario("aneg_2500_advertised")

    def test_link_sequence(self) -> None:
        self.scenario("link_sequence")

    def test_serdes_fifo_follows_link(self) -> None:
        self.scenario("serdes_fifo_follows_link")

    def test_axi_master_as_linux(self) -> None:
        """Burst lengths written, not left at whatever the reset value is."""
        self.scenario("axi_master_as_linux")

    def test_diag_has_no_side_effects(self) -> None:
        self.scenario("diag_has_no_side_effects")

    def test_diag_leaves_a_dead_port_alone(self) -> None:
        self.scenario("diag_leaves_a_dead_port_alone")

    def test_diag_tells_causes_apart(self) -> None:
        self.scenario("diag_tells_causes_apart")

    def test_diag_schedule(self) -> None:
        self.scenario("diag_schedule")


class TestEthPort(unittest.TestCase):
    """malum-kext/eth_port.cpp, the port logic between the TC956x backend and IONetworkingFamily, against
    fakes (tests/eth_q8b_driver.cpp)."""

    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "eth_q8b_driver"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-format-nonliteral",
                        "-I", KEXT, TESTS / "eth_q8b_driver.cpp", KEXT / "eth_port.cpp", "-o", cls.exe], check=True)

    def scenario(self, name: str) -> None:
        r = subprocess.run([self.exe, name], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr + r.stdout)
        self.assertIn(f"{name} PASS", r.stdout)

    def test_port1_needs_port0(self) -> None:
        """Review Focus 1: function 1 is never brought up without function 0's common bring-up."""
        self.scenario("port1_needs_port0")

    def test_only_present_ports_get_instances(self) -> None:
        """Review Focus 2."""
        self.scenario("only_present_ports_get_instances")

    def test_link_changes_reach_family(self) -> None:
        """Review Focus 4: each change, and only a change, reaches setLinkStatus."""
        self.scenario("link_changes_reach_family")

    def test_tx_counted_for_the_interface(self) -> None:
        """Opkts stayed 0 under QEMU: the port reports sent packets, bytes and errors once per output pass."""
        self.scenario("tx_counted_for_the_interface")

    def test_output_stalls_when_tx_full(self) -> None:
        """Review Focus 5: nothing dequeued that the ring cannot take; resumes after completions."""
        self.scenario("output_stalls_when_tx_full")

    def test_bad_output_lengths_counted(self) -> None:
        self.scenario("bad_output_lengths_counted")

    def test_rx_delivered_and_flushed(self) -> None:
        self.scenario("rx_delivered_and_flushed")

    def test_mac_fallback_from_serial(self) -> None:
        self.scenario("mac_fallback_from_serial")

    def test_filter_passthrough(self) -> None:
        self.scenario("filter_passthrough")


class TestLoaderBridges(unittest.TestCase):
    """malum-xlate/q8b/efi_pci.c against a fake UEFI (tests/efi_pci_driver.c)."""

    def test_every_bridge_above_the_mac_masters_the_bus(self) -> None:
        cc = shutil.which("clang") or shutil.which("gcc")
        if not cc:
            self.skipTest("no host C compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "efi_pci_driver"
            subprocess.run([cc, "-std=c11", "-g", "-Wall", "-Wextra", "-Werror", "-I", LOADER,
                            TESTS / "efi_pci_driver.c", LOADER / "efi_pci.c", LOADER / "q8b_layout.c", "-o", exe],
                           check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("path 0004:02:03.0 command 0x0002 -> 0x0006 devctl 0x2810", r.stdout)


if __name__ == "__main__":
    unittest.main()
