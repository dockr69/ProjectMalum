#!/usr/bin/env python3
"""Decode the GPR packets in a q8b_golden_capture.sh trace (kprobes golden/gpr_tx, gpr_port_tx, apr_rx) into
one line per packet: time, direction, ports, token, opcode name and payload words. The trace markers
("golden: ...") are kept, so bring-up and playback stand apart.

GPR header (include/linux/soc/qcom/apr.h, struct gpr_hdr): word 0 = version:4 | hdr_size:4 (words) |
pkt_size:24 (bytes); word 1 = dest_domain:8 | src_domain:8; then src_port, dest_port, token, opcode.
Opcodes from sound/soc/qcom/qdsp6/audioreach.h, q6prm.c and apr.h (Linux master, 2026-12-22).

Usage: q8b_gpr_decode.py trace.txt [--words N]"""
from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

OPCODES = {
    0x01001000: "APM_CMD_GRAPH_OPEN", 0x01001001: "APM_CMD_GRAPH_PREPARE", 0x01001002: "APM_CMD_GRAPH_START",
    0x01001003: "APM_CMD_GRAPH_STOP", 0x01001004: "APM_CMD_GRAPH_CLOSE", 0x01001005: "APM_CMD_GRAPH_FLUSH",
    0x01001006: "APM_CMD_SET_CFG", 0x01001007: "APM_CMD_GET_CFG", 0x0100100A: "APM_CMD_REGISTER_SHARED_CFG",
    0x0100100C: "APM_CMD_SHARED_MEM_MAP_REGIONS", 0x0100100D: "APM_CMD_SHARED_MEM_UNMAP_REGIONS",
    0x0100100E: "APM_CMD_REGISTER_MODULE_EVENTS", 0x01001013: "APM_CMD_CLOSE_ALL",
    0x01001021: "APM_CMD_GET_SPF_STATE", 0x02001000: "APM_CMD_RSP_GET_CFG",
    0x02001001: "APM_CMD_RSP_SHARED_MEM_MAP_REGIONS", 0x02001007: "APM_CMD_RSP_GET_SPF_STATE",
    0x03001000: "APM_EVENT_MODULE_TO_CLIENT",
    0x0100100F: "PRM_CMD_REQUEST_HW_RSC", 0x01001010: "PRM_CMD_RELEASE_HW_RSC",
    0x02001002: "PRM_CMD_RSP_REQUEST_HW_RSC", 0x02001003: "PRM_CMD_RSP_RELEASE_HW_RSC",
    0x02001005: "GPR_BASIC_RSP_RESULT",
    0x04001000: "DATA_CMD_WR_SH_MEM_EP_DATA_BUFFER", 0x0400100A: "DATA_CMD_WR_SH_MEM_EP_DATA_BUFFER_V2",
    0x04001001: "DATA_CMD_WR_SH_MEM_EP_MEDIA_FORMAT", 0x04001002: "DATA_CMD_WR_SH_MEM_EP_EOS",
    0x04001003: "DATA_CMD_RD_SH_MEM_EP_DATA_BUFFER", 0x0400100B: "DATA_CMD_RD_SH_MEM_EP_DATA_BUFFER_V2",
    0x05001000: "DATA_CMD_RSP_WR_SH_MEM_EP_DATA_BUFFER_DONE",
    0x05001004: "DATA_CMD_RSP_WR_SH_MEM_EP_DATA_BUFFER_DONE_V2",
    0x05001001: "DATA_CMD_WR_SH_MEM_EP_EOS_RENDERED", 0x05001002: "DATA_CMD_RSP_RD_SH_MEM_EP_DATA_BUFFER",
    0x05001005: "DATA_CMD_RSP_RD_SH_MEM_EP_DATA_BUFFER_V2",
}
GPR_BASIC_RSP_RESULT = 0x02001005
DIRECTION = {"gpr_tx": "TX", "gpr_port_tx": "TX", "apr_rx": "RX"}

LINE = re.compile(r"\s(?P<ts>\d+\.\d+):\s+(?P<event>gpr_tx|gpr_port_tx|apr_rx):\s+\([^)]*\)(?P<args>.*)$")
MARK = re.compile(r"\s(?P<ts>\d+\.\d+):\s+tracing_mark_write:\s+golden: (?P<text>.*)$")
ARRAY = re.compile(r"\bw(?P<i>[0-3])=\{(?P<body>[^}]*)\}")
LEN = re.compile(r"\blen=(?P<n>-?\d+)")


def opcode_name(op: int) -> str:
    return OPCODES.get(op, "?")


@dataclass
class Packet:
    ts: str
    event: str
    words: list[int]
    rx_len: int | None = None
    payload: list[int] = field(init=False)

    def __post_init__(self) -> None:
        w0 = self.words[0] if self.words else 0
        self.version, self.hdr_words, self.size = w0 & 0xF, (w0 >> 4) & 0xF, w0 >> 8
        w1 = self.words[1] if len(self.words) > 1 else 0
        self.dest_domain, self.src_domain = w1 & 0xFF, (w1 >> 8) & 0xFF
        self.src_port, self.dest_port, self.token, self.opcode = (self.words + [0] * 6)[2:6]
        end = min(len(self.words), self.size // 4)
        self.payload = self.words[self.hdr_words:end] if self.hdr_words >= 6 else []

    @property
    def truncated(self) -> bool:
        return self.size > 4 * len(self.words)

    def describe(self, max_words: int = 16) -> str:
        d = DIRECTION[self.event]
        s = (f"{self.ts} {d} dom {self.src_domain}->{self.dest_domain} port 0x{self.src_port:x}->0x{self.dest_port:x} "
             f"tok 0x{self.token:x} {opcode_name(self.opcode)} (0x{self.opcode:08x}) {self.size} B")
        if self.opcode == GPR_BASIC_RSP_RESULT and len(self.payload) >= 2:
            s += f" = result of {opcode_name(self.payload[0])} (0x{self.payload[0]:08x}): status {self.payload[1]}"
        elif self.payload:
            shown = " ".join(f"{w:08x}" for w in self.payload[:max_words])
            s += f": {shown}{' ...' if len(self.payload) > max_words else ''}"
        if self.truncated:
            s += f" [only {4 * len(self.words)} B captured]"
        if self.rx_len is not None and self.rx_len != self.size:
            s += f" [rpmsg len {self.rx_len}]"
        return s


def parse_line(line: str) -> Packet | str | None:
    """A Packet, a marker text ('-- golden: ...'), or None for any other line."""
    m = MARK.search(line)
    if m:
        return f"{m['ts']} -- {m['text'].strip()}"
    m = LINE.search(line)
    if not m:
        return None
    arrays = {int(a["i"]): [int(x, 16) for x in a["body"].split(",") if x.strip()] for a in ARRAY.finditer(m["args"])}
    words = [w for i in sorted(arrays) for w in arrays[i]]
    n = LEN.search(m["args"])
    return Packet(m["ts"], m["event"], words, int(n["n"]) if n else None)


def decode(lines, max_words: int = 16) -> list[str]:
    out = []
    for line in lines:
        p = parse_line(line)
        if isinstance(p, Packet):
            out.append(p.describe(max_words))
        elif p:
            out.append(p)
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("trace", type=Path)
    ap.add_argument("--words", type=int, default=16, help="payload words shown per packet")
    args = ap.parse_args(argv)
    lines = decode(args.trace.read_text(errors="replace").splitlines(), args.words)
    print("\n".join(lines))
    return 0 if lines else 1


if __name__ == "__main__":
    sys.exit(main())
