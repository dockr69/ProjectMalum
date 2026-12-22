#!/usr/bin/env python3
"""Decode the Q8B display probe: the mode, link and timing UEFI left on DP2, from the [Q8B-DISP] rows.

The kext (malum-kext/q8b_disp_probe.cpp, boot-arg malum_disp_probe=1) logs the DP2 controller and INTF_6 as
non-zero rows of four words. This reads them back with the register layout Linux uses for the same blocks:
  dp2.ahb  +0x00 REG_DP_HW_VERSION                                   drivers/gpu/drm/msm/dp/dp_reg.h:13-15
  dp2.link +0x00 MAINLINK_CTRL, +0x04 STATE_CTRL, +0x08 CONFIGURATION_CTRL (lanes 5:4, bpc 9:8),
           +0x10/+0x18 SOFTWARE_MVID/NVID, +0x1C..+0x28 the MSA timing, +0x40 MAINLINK_READY   dp_reg.h:123-194
           (fields as msm_dp_panel_timing_cfg writes them, dp/dp_panel.c)
  mdp.intf6 INTF_HSYNC_CTL ... INTF_PANEL_FORMAT        disp/dpu1/dpu_hw_intf.c:17-100, setup_timing_engine
The link rate itself is in the DP PHY and dispcc, which the probe does not read. It is derived: Linux keeps
MVID/NVID equal to pixel clock / link symbol clock (dp/dp_ctrl.c msm_dp_ctrl_config_msa, NVID scaled x2 for HBR2
and x3 for HBR3), so each candidate rate gives a pixel clock and, with the totals, a refresh rate; candidates
with a standard refresh rate that fit the link's bandwidth remain. Everything rate-related is labelled derived.

  python3 malum-xlate/q8b/q8b_disp_decode.py uart-step4b.log
"""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROW = re.compile(r"\[Q8B-DISP\] (\S+) \+0x([0-9a-fA-F]+): ([0-9a-fA-F]{8}) ([0-9a-fA-F]{8}) "
                 r"([0-9a-fA-F]{8}) ([0-9a-fA-F]{8})")

RATES = {162000: "RBR", 270000: "HBR", 540000: "HBR2", 810000: "HBR3"}  # link symbol clock, kHz
NVID_FIXED = 0x8000  # DP_LINK_CONSTANT_N_VALUE (dp_ctrl.c)
NVID_SCALE = {162000: 1, 270000: 1, 540000: 2, 810000: 3}
REFRESH = (23.976, 24.0, 25.0, 29.97, 30.0, 50.0, 59.94, 60.0, 72.0, 75.0, 85.0, 100.0, 120.0, 144.0, 165.0,
           240.0)
TOLERANCE = 0.005
BPC = {0: 6, 1: 8, 2: 10}
# Common modes and their pixel clocks (CEA-861 / VESA CVT-RB for 2560x1440), for the "fits this link" list.
MODES = (("1280x720@60", 74250), ("1920x1080@60", 148500), ("1920x1080@120", 297000),
         ("2560x1440@60", 241500), ("3840x2160@30", 297000), ("3840x2160@60", 594000))


@dataclass
class LinkRate:
    rate_khz: int
    pixel_khz: float
    refresh_hz: float


@dataclass
class State:
    hw_version: tuple[int, int] | None = None
    mainlink_on: bool | None = None
    video_on: bool | None = None
    ready_for_video: bool | None = None
    lanes: int | None = None
    bpc: int | None = None
    mvid: int = 0
    nvid: int = 0
    hdisplay: int | None = None
    vdisplay: int | None = None
    htotal: int | None = None
    vtotal: int | None = None
    hsync_start: int | None = None
    hsync_end: int | None = None
    vsync_start: int | None = None
    vsync_end: int | None = None
    hsync_negative: bool | None = None
    vsync_negative: bool | None = None
    link_rates: list[LinkRate] = field(default_factory=list)
    intf_on: bool | None = None
    intf_mode: tuple[int, int, int, int] | None = None  # xres, yres, htotal, vtotal
    mismatches: list[str] = field(default_factory=list)


def parse(text: str) -> dict[str, dict[int, int]]:
    """Window name -> byte offset -> word, for every [Q8B-DISP] row in the text."""
    regs: dict[str, dict[int, int]] = {}
    for m in ROW.finditer(text):
        base = int(m.group(2), 16)
        win = regs.setdefault(m.group(1), {})
        for i in range(4):
            win[base + 4 * i] = int(m.group(3 + i), 16)
    return regs


def _link_rates(s: State) -> list[LinkRate]:
    if not (s.mvid and s.nvid and s.htotal and s.vtotal):
        return []
    found = []
    for rate in RATES:
        pixel = rate * s.mvid / s.nvid
        refresh = pixel * 1000 / (s.htotal * s.vtotal)
        standard = any(abs(refresh - r) <= r * TOLERANCE for r in REFRESH)
        fits = s.lanes is None or pixel * 3 * (s.bpc or 8) <= s.lanes * rate * 8
        if standard and fits:
            found.append(LinkRate(rate, pixel, refresh))
    scale = round(s.nvid / NVID_FIXED) if s.nvid >= NVID_FIXED else 0
    by_scale = [c for c in found if NVID_SCALE[c.rate_khz] == scale]
    return by_scale or found


def _decode_intf(w: dict[int, int], s: State) -> None:
    hsync_ctl = w.get(0x008, 0)
    hp = hsync_ctl >> 16
    if not hp:
        return
    s.intf_on = bool(w.get(0x000, 0) & 1)
    vp = w.get(0x00C, 0) // hp
    active_hctl, display_hctl = w.get(0x040, 0), w.get(0x03C, 0)
    hctl = active_hctl or display_hctl
    xres = (hctl >> 16) - (hctl & 0xFFFF) + 1
    if w.get(0x034, 0):
        yres = (w[0x034] - w.get(0x02C, 0) + 1) // hp
    else:
        yres = -(-(w.get(0x024, 0) - w.get(0x01C, 0) + 1) // hp)
    s.intf_mode = (xres, yres, hp, vp)


def decode(regs: dict[str, dict[int, int]]) -> State | None:
    link, intf = regs.get("dp2.link"), regs.get("mdp.intf6")
    if not link and not intf:
        return None
    s = State()
    ahb = regs.get("dp2.ahb", {})
    if ahb.get(0x0):
        s.hw_version = (ahb[0x0] >> 28, (ahb[0x0] >> 16) & 0xFFF)
    if link:
        g = lambda off: link.get(off, 0)  # noqa: E731
        s.mainlink_on, s.video_on = bool(g(0x00) & 1), bool(g(0x04) & 0x80)
        s.ready_for_video = bool(g(0x40) & 1)
        s.lanes = ((g(0x08) >> 4) & 3) + 1
        s.bpc = BPC.get((g(0x08) >> 8) & 3)
        s.mvid, s.nvid = g(0x10), g(0x18)
        if g(0x1C):
            s.htotal, s.vtotal = g(0x1C) & 0xFFFF, g(0x1C) >> 16
            s.hdisplay, s.vdisplay = g(0x28) & 0xFFFF, g(0x28) >> 16
            s.hsync_start, s.vsync_start = s.htotal - (g(0x20) & 0xFFFF), s.vtotal - (g(0x20) >> 16)
            s.hsync_end = s.hsync_start + (g(0x24) & 0x7FFF)
            s.vsync_end = s.vsync_start + ((g(0x24) >> 16) & 0x7FFF)
            s.hsync_negative, s.vsync_negative = bool(g(0x24) & 0x8000), bool(g(0x24) >> 31)
        s.link_rates = _link_rates(s)
    if intf:
        _decode_intf(intf, s)
    if s.intf_mode and s.htotal:
        dp = (s.hdisplay, s.vdisplay, s.htotal, s.vtotal)
        if s.intf_mode != dp:
            s.mismatches.append(f"INTF_6 {_mode(s.intf_mode)} differs from the DP timing {_mode(dp)}")
    return s


def _mode(m: tuple[int | None, ...]) -> str:
    return f"{m[0]}x{m[1]} (total {m[2]}x{m[3]})"


def modes_on_link(s: State) -> list[tuple[str, int, bool]]:
    """(mode, pixel clock kHz, fits) on the current lanes and the most likely rate: raw bandwidth only."""
    if not s.link_rates or not s.lanes:
        return []
    cap = s.lanes * s.link_rates[0].rate_khz * 8
    return [(name, clk, clk * 3 * (s.bpc or 8) <= cap) for name, clk in MODES]


def report(s: State) -> list[str]:
    out = []
    if s.htotal:
        pol = lambda neg: "-" if neg else "+"  # noqa: E731
        out.append(f"mode {s.hdisplay}x{s.vdisplay} (total {s.htotal}x{s.vtotal}, "
                   f"hsync {s.hsync_start}-{s.hsync_end} {pol(s.hsync_negative)}, "
                   f"vsync {s.vsync_start}-{s.vsync_end} {pol(s.vsync_negative)})")
    if s.lanes:
        ver = f", controller v{s.hw_version[0]}.{s.hw_version[1]}" if s.hw_version else ""
        out.append(f"DP link: {s.lanes} lanes, {s.bpc} bpc, mainlink {'on' if s.mainlink_on else 'off'}, "
                   f"video {'on' if s.video_on else 'off'}, ready for video {'yes' if s.ready_for_video else 'no'}"
                   f"{ver}")
    if s.lanes and not (s.mvid and s.nvid):
        out.append("software MVID/NVID not set: link rate and pixel clock unknown "
                   "(the DP PHY and dispcc are not in the probe)")
    for c in s.link_rates:
        out.append(f"link rate {RATES[c.rate_khz]} ({c.rate_khz / 100000:.2f} Gbit/s per lane): pixel clock "
                   f"{c.pixel_khz / 1000:.2f} MHz, {c.refresh_hz:.2f} Hz [derived from MVID/NVID and the totals]")
    if len(s.link_rates) > 1:
        out.append("link rate ambiguous: MVID/NVID fit more than one rate, see the candidates above")
    if s.lanes and s.mvid and s.nvid and not s.link_rates:
        out.append(f"MVID/NVID {s.mvid:#x}/{s.nvid:#x} give no standard refresh rate at any DP link rate")
    if s.intf_mode:
        out.append(f"INTF_6: timing engine {'on' if s.intf_on else 'off'}, {_mode(s.intf_mode)}"
                   + ("" if s.mismatches or not s.htotal else ", matches the DP timing"))
    out.extend(s.mismatches)
    fits = modes_on_link(s)
    if fits:
        rate = RATES[s.link_rates[0].rate_khz]
        yes = ", ".join(n for n, _, ok in fits if ok) or "none"
        no = ", ".join(n for n, _, ok in fits if not ok) or "none"
        out.append(f"on this link without retraining ({s.lanes} lanes {rate}, raw bandwidth): {yes}; "
                   f"needs a link retrain: {no}")
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("logs", nargs="+", type=Path)
    args = ap.parse_args(argv)
    found = False
    for path in args.logs:
        s = decode(parse(path.read_bytes().decode("utf-8", "replace")))
        print(f"== {path}")
        if s is None:
            print("no [Q8B-DISP] register rows (was the probe bundle run with a monitor on HDMI?)")
            continue
        found = True
        print("\n".join(report(s)))
    return 0 if found else 1


if __name__ == "__main__":
    sys.exit(main())
