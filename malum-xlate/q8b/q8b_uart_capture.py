#!/usr/bin/env python3
"""Record the Q8B's UART (uart17, 115200 8N1) on the Mac, then triage the log with q8b_logcheck.

Usage: q8b_uart_capture.py [--port /dev/cu.usbserial-XXXX] [--dir DIR] [--name STEP]
Plug the USB serial adapter in, start this, then power the board. Ctrl-C ends the capture; the log is kept
as DIR/q8b-STEP-YYYYmmdd-HHMMSS.log and the triage report is printed. Standard library only (termios)."""
from __future__ import annotations

import argparse
import glob
import os
import select
import sys
import termios
import threading
import time
from collections.abc import Callable
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import q8b_logcheck  # noqa: E402

ADAPTER_MARKS = ("usbserial", "usbmodem", "wchusbserial", "SLAB_USBtoUART")


def pick_port(ports: list[str]) -> str:
    """The one USB serial adapter among /dev/cu.* (Bluetooth and debug-console ports are never it)."""
    usb = [p for p in ports if any(m in p for m in ADAPTER_MARKS)]
    if not usb:
        raise SystemExit("no USB serial adapter found under /dev/cu.* - plug it in or pass --port")
    if len(usb) > 1:
        raise SystemExit(f"more than one USB serial adapter: {', '.join(usb)} - pass --port")
    return usb[0]


def log_path(directory: Path, name: str) -> Path:
    stamp = time.strftime("%Y%m%d-%H%M%S")
    path = directory / f"q8b-{name}-{stamp}.log"
    n = 1
    while path.exists():
        path = directory / f"q8b-{name}-{stamp}-{n}.log"
        n += 1
    return path


def _raw_115200(fd: int) -> None:
    attrs = termios.tcgetattr(fd)
    attrs[0] = 0  # iflag: no CR/LF mapping, no flow control
    attrs[1] = 0  # oflag
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL  # 8N1, no parity, one stop bit
    attrs[3] = 0  # lflag: no canonical mode, no echo
    attrs[4] = attrs[5] = termios.B115200
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, attrs)


def capture(port: str, log: Path, echo: Callable[[bytes], object], stop: threading.Event) -> str:
    """Reads port into log (and echo) until stop is set; returns the q8b_logcheck report for the log."""
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    try:
        _raw_115200(fd)
        with open(log, "wb") as out:
            while not stop.is_set():
                ready, _, _ = select.select([fd], [], [], 0.1)
                if not ready:
                    continue
                try:
                    chunk = os.read(fd, 4096)
                except BlockingIOError:
                    continue
                if chunk:
                    out.write(chunk)
                    out.flush()
                    echo(chunk)
    finally:
        os.close(fd)
    report = q8b_logcheck.check(log.read_bytes().decode("utf-8", "replace"))
    return q8b_logcheck.format_report(report, str(log))


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--port", help="serial device (default: the one /dev/cu.* USB serial adapter)")
    ap.add_argument("--dir", type=Path, default=Path.home() / "Downloads" / "radxa-dragon-q8b" / "logs")
    ap.add_argument("--name", default="board", help="step name for the file, e.g. adsp or kext")
    args = ap.parse_args(argv)
    port = args.port or pick_port(sorted(glob.glob("/dev/cu.*")))
    args.dir.mkdir(parents=True, exist_ok=True)
    log = log_path(args.dir, args.name)
    print(f"[capture] {port} 115200 8N1 -> {log}  (Ctrl-C ends)", file=sys.stderr)
    stop = threading.Event()

    def echo(chunk: bytes) -> None:
        sys.stdout.buffer.write(chunk)
        sys.stdout.buffer.flush()

    result: list[str] = []
    worker = threading.Thread(target=lambda: result.append(capture(port, log, echo, stop)), daemon=True)
    worker.start()
    try:
        while worker.is_alive():
            worker.join(0.2)
    except KeyboardInterrupt:
        stop.set()
        worker.join()
    print("\n" + (result[0] if result else "[capture] no report"), file=sys.stderr)
    print(f"[capture] log kept: {log}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
