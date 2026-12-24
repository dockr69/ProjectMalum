#!/usr/bin/env python3
"""Board-day log triage for the Radxa Dragon Q8B: reads UART captures and probe.txt, prints one verdict per area.

Each area (loader gates, thermal, Ethernet, USB, GPU, ...) is recognised by its log tag. Its status is
  ok      a success marker is there and no failure marker,
  fail    a failure marker is there (the first one is quoted),
  partial lines of the area are there but neither marker (it stopped somewhere: see the last lines),
  info    reported values only (CPU features),
  absent  no line of the area in the log (that bundle did not run it).
The markers are the drivers' own log strings (malum-kext, efi_loader.c, malum_el2.c). The checker never decides
whether hardware works beyond what those lines say; it only finds them faster. Exit code 1 if any area failed.

  python3 malum-xlate/q8b/q8b_logcheck.py uart-step4.log probe.txt
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

import q8b_disp_decode

ANSI = re.compile(r"\x1b\[[0-9;?=]*[A-Za-z]|\x1b[()][A-Za-z0-9]|[\x00-\x08\x0b-\x1f]")


@dataclass
class Area:
    name: str
    tag: re.Pattern[str]
    ok: tuple[str, ...]
    bad: tuple[str, ...]
    keep: tuple[str, ...] = ()  # evidence lines worth quoting even when they are neither ok nor bad


@dataclass
class Section:
    name: str
    status: str
    first_failure: str = ""
    evidence: list[str] = field(default_factory=list)
    notes: list[str] = field(default_factory=list)


@dataclass
class Report:
    sections: list[Section]
    last_line: str


def _rx(*parts: str) -> tuple[str, ...]:
    return parts


AREAS = (
    Area("loader gates", re.compile(r"^\[Q8B\] (G\d+|ERROR|boot CPU|GOP)"),
         ok=_rx(r"G1 CurrentEL=2 PASS", r"G5 PASS"),
         bad=_rx(r"\bFAIL\b", r"\[Q8B\] ERROR"),
         keep=_rx(r"\] G\d+", r"boot CPU")),
    Area("EL2 stub", re.compile(r"^\[(Q8B-EL2|EL2)\]"),
         ok=_rx(r"Radxa Dragon Q8B EL2 stub"),
         bad=_rx(r"(?i)unhandled|abort|SError|panic|PSCI rc=-"),
         keep=_rx(r"G\d+", r"PSCI")),
    Area("kext start", re.compile(r"^\[(MALUM-Q8B|Q8B-KEXT)\]"),
         ok=_rx(r"driver suite starting"),
         bad=_rx(r"(?i)failed")),
    Area("thermal", re.compile(r"^\[(Q8B-THERMAL|Q8B-CPU)\]"),
         ok=_rx(r"watching \d+ sensors", r"at the critical limit, powering off"),
         bad=_rx(r"NO thermal protection", r"SYSTEM_OFF returned", r"mapping tsens\d+ failed",
                 r"mapping EPSS domain \d+ failed"),
         keep=_rx(r"tsens\d+: ctrl", r"watching", r"hottest", r"hot:", r"domain \d+", r"critical", r"throttl")),
    Area("NVMe", re.compile(r"^\[Q8B-NVME\]"),
         ok=_rx(r"block device MalumQ8BNVMe registered"),
         bad=_rx(r"(?i)failed|unusable|timed out|no NVMe in the DeviceTree"),
         keep=_rx(r"Online!", r"BAR0", r"LBA1")),
    Area("Ethernet", re.compile(r"^\[Q8B-ETH\]"),
         ok=_rx(r"link up \d+ Mb/s", r"controllers up: mask"),
         bad=_rx(r"reads all ones", r"not the QEP8121", r"did not complete", r"(?i)failed", r"stays down"),
         keep=_rx(r"revision", r"PHY", r"link")),
    Area("USB gadget (NCM)", re.compile(r"^\[Q8B-USB\]"),
         ok=_rx(r"network interface .* attached", r"configured \(configuration 1\)"),
         bad=_rx(r"(?i)failed|timed out")),
    Area("USB host", re.compile(r"^\[(Q8B-USBH|MALUM-USB)\]"),
         ok=_rx(r"xHCI\d ONLINE!"),
         bad=_rx(r"not powered/clocked", r"mapping GCC or apps_smmu failed", r"(?i)(?<!no )timeout|failed"),
         keep=_rx(r"GDSCR", r"stream 0x", r"VID", r"Published native IOHIDDevice", r"first HID report",
                  r"Attached Mass Storage")),
    Area("display", re.compile(r"^\[(Q8B-DISP|MALUM-IOMFB)\]"),
         ok=_rx(r"IOBootFramebuffer attached", r"probe done: \d+ rows"),
         bad=_rx(r"(?i)failed")),
    Area("DSPs (audio)", re.compile(r"^\[Q8B-ADSP\]"),
         ok=_rx(r"probe done: adsp alive"),
         bad=_rx(r"adsp NOT up", r"FATAL bit set", r"mapping SMEM failed"),
         keep=_rx(r"adsp at", r"cdsp at", r"partition", r"smp2p", r"crash reason")),
    Area("HDMI audio", re.compile(r"^\[Q8B-AUDIO\]"),
         ok=_rx(r"check done: display on, buffer present", r"ready for macOS", r"DP audio packets on"),
         bad=_rx(r"\boff: ", r"OFF$", r"is off: ", r"refused", r"does not hold", r"NOT usable", r"MISSING",
                 r"TV stays silent", r"no thread"),
         keep=_rx(r"G9 stream", r"check: ", r"picture: ", r"dp2 ctrl", r"faults")),
    Area("GPU", re.compile(r"^\[Q8B-GPU\]"),
         ok=_rx(r"step 9 GPU wrote 0x600d0690", r"step 1[0-2] A690 .* match", r"step 12 A690 drew .* 1024 pixels green",
                r"MalumA690Accelerator registered", r"GPU reset done", r"step 1 G11 .* \(on\)",
                r"irq probe: INTID \d+ pending after the fence"),
         bad=_rx(r"step \d+ failed", r"recovery failed", r"GPU reset failed", r"did not collapse", r"not acked",
                 r"(?i)watchdog|hang", r"accelerator: class setup failed", r"needs malum_gpu_spike=9"),
         keep=_rx(r"step \d+", r"FSR=", r"recovery", r"registered", r"G11", r"irq probe")),
)


def _clean(text: str) -> list[str]:
    return [ANSI.sub("", line).rstrip("\r").strip() for line in text.splitlines()]


def _evaluate(area: Area, lines: list[str]) -> Section:
    mine = [line for line in lines if area.tag.search(line)]
    if not mine:
        return Section(area.name, "absent")
    bad = [line for line in mine if any(re.search(p, line) for p in area.bad)]
    ok = [line for line in mine if any(re.search(p, line) for p in area.ok)]
    keep = [line for line in mine if line in bad or line in ok or any(re.search(p, line) for p in area.keep)]
    status = "fail" if bad else "ok" if ok else "partial"
    s = Section(area.name, status, bad[0] if bad else "", keep[:40])
    if status == "partial":
        s.notes.append("no success line: the last lines of this area were")
        s.evidence = mine[-5:]
    return s


def _cpu_features(lines: list[str]) -> Section:
    line = next((x for x in lines if x.startswith("[Q8B] CPU features")), None)
    if line is None:
        return Section("CPU features (Rosetta)", "absent")
    vals = dict(re.findall(r"(FlagM|FRINTTS|JSCVT|LRCPC|LSE)=(\d+)", line))
    notes = [" ".join(f"{k}={v}" for k, v in vals.items())]
    if vals.get("FlagM", "0") == "0" or vals.get("FRINTTS", "0") == "0":
        notes.append("FlagM or FRINTTS missing in hardware: Rosetta needs malum-xlate's emulation (as on the Pi 5)")
    else:
        notes.append("FlagM and FRINTTS in hardware: Rosetta can run without the emulation")
    return Section("CPU features (Rosetta)", "info", "", [line], notes)


def _kernel(lines: list[str]) -> Section:
    pats = (r"panic\(", r"Kernel panic", r"Debugger called", r"\bpanicked\b", r"Still waiting for root device")
    bad = [line for line in lines if any(re.search(p, line) for p in pats)]
    ok = [line for line in lines if "Darwin Kernel Version" in line or "BSD root:" in line]
    if not bad and not ok:
        return Section("kernel", "absent")
    return Section("kernel", "fail" if bad else "ok", bad[0] if bad else "", (bad or ok)[:10])


def check(text: str) -> Report:
    lines = [line for line in _clean(text) if line]
    sections = [_evaluate(a, lines) for a in AREAS]
    sections.insert(1, _cpu_features(lines))
    sections.append(_kernel(lines))
    for s in sections:
        if s.name == "GPU" and s.status != "absent":
            steps = [int(m) for line in lines if line.startswith("[Q8B-GPU]")
                     for m in re.findall(r"\bstep (\d+)\b", line)]
            if steps:
                s.notes.append(f"highest step seen: {max(steps)}")
        if s.name == "display" and s.status != "absent":
            state = q8b_disp_decode.decode(q8b_disp_decode.parse("\n".join(lines)))
            if state is not None:
                s.notes.extend(q8b_disp_decode.report(state))
        if s.name == "thermal" and any("powering off" in x for x in lines) and any(
                x.endswith("[EL2] PSCI SYSTEM_OFF") for x in lines):
            s.notes.append("critical limit reached and the board powered off (PSCI SYSTEM_OFF)")
    last = re.sub(r"\s{2,}", " ", lines[-1]) if lines else ""
    return Report(sections, last[:160])


def format_report(r: Report, name: str = "") -> str:
    mark = {"ok": "OK     ", "fail": "FAIL   ", "partial": "PARTIAL", "info": "INFO   ", "absent": "-      "}
    out = [f"== {name}" if name else "== log"]
    for s in r.sections:
        out.append(f"{mark[s.status]} {s.name}")
        if s.status == "absent":
            continue
        if s.first_failure:
            out.append(f"          first failure: {s.first_failure}")
        out.extend(f"          {n}" for n in s.notes)
        out.extend(f"          | {e}" for e in s.evidence)
    out.append(f"last line: {r.last_line}")
    return "\n".join(out)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("logs", nargs="+", type=Path)
    args = ap.parse_args(argv)
    failed = False
    for path in args.logs:
        r = check(path.read_bytes().decode("utf-8", "replace"))
        print(format_report(r, str(path)))
        failed |= any(s.status == "fail" for s in r.sections)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
