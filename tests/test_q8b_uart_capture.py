"""Tests for malum-xlate/q8b/q8b_uart_capture.py: serial port pick, raw 115200 8N1 setup, tee to a log, triage."""
import os
import sys
import termios
import threading
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "malum-xlate" / "q8b"))
import q8b_uart_capture as uc  # noqa: E402


class TestPickPort(unittest.TestCase):
    def test_prefers_usb_serial_adapters(self) -> None:
        ports = ["/dev/cu.Bluetooth-Incoming-Port", "/dev/cu.debug-console", "/dev/cu.usbserial-A10K", "/dev/cu.BoseX"]
        self.assertEqual(uc.pick_port(ports), "/dev/cu.usbserial-A10K")
        self.assertEqual(uc.pick_port(["/dev/cu.usbmodem1101"]), "/dev/cu.usbmodem1101")
        self.assertEqual(uc.pick_port(["/dev/cu.wchusbserial1410"]), "/dev/cu.wchusbserial1410")

    def test_no_adapter_and_ambiguity(self) -> None:
        with self.assertRaisesRegex(SystemExit, "no USB serial adapter"):
            uc.pick_port(["/dev/cu.Bluetooth-Incoming-Port", "/dev/cu.debug-console"])
        with self.assertRaisesRegex(SystemExit, "more than one"):
            uc.pick_port(["/dev/cu.usbserial-1", "/dev/cu.usbserial-2"])


class TestCapture(unittest.TestCase):
    def test_raw_115200_and_tee_with_triage(self) -> None:
        primary, secondary = os.openpty()
        name = os.ttyname(secondary)
        with TemporaryDirectory() as tmp:
            log = Path(tmp) / "board.log"
            echoed: list[bytes] = []
            stop = threading.Event()

            def board() -> None:
                os.write(primary, b"[Q8B] G1 CurrentEL=2 PASS\r\n[MALUM-Q8B] SC8280XP driver suite starting\r\n")
                os.write(primary, b"[Q8B-ADSP] probe done: adsp alive, cdsp not up\r\n")

            t = threading.Timer(0.2, board)
            t.start()
            threading.Timer(1.0, stop.set).start()
            report = uc.capture(name, log, echo=echoed.append, stop=stop)
            t.join()
            attrs = termios.tcgetattr(secondary)
            self.assertEqual(attrs[4], termios.B115200)  # ispeed
            self.assertEqual(attrs[2] & termios.CSIZE, termios.CS8)
            self.assertFalse(attrs[2] & (termios.PARENB | termios.CSTOPB))
            self.assertFalse(attrs[3] & (termios.ICANON | termios.ECHO))
            data = log.read_bytes()
            self.assertIn(b"driver suite starting", data)
            self.assertEqual(b"".join(echoed), data)
            self.assertIn("OK      DSPs (audio)", report)
            self.assertIn("OK      kext start", report)
        os.close(primary)
        os.close(secondary)

    def test_log_name_is_timestamped_and_unique(self) -> None:
        with TemporaryDirectory() as tmp:
            a = uc.log_path(Path(tmp), "adsp")
            a.write_text("x")
            b = uc.log_path(Path(tmp), "adsp")
            self.assertNotEqual(a, b)
            self.assertRegex(a.name, r"^q8b-adsp-\d{8}-\d{6}(-\d+)?\.log$")


if __name__ == "__main__":
    unittest.main()
