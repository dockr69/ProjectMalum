"""q8b_disp_decode: turns the [Q8B-DISP] register rows into the mode UEFI left on DP2.

The test dumps are built with the formulas Linux uses to program the same registers (drivers/gpu/drm/msm:
dp/dp_panel.c msm_dp_panel_timing_cfg, dp/dp_ctrl.c msm_dp_ctrl_config_ctrl_link and _config_msa,
disp/dpu1/dpu_hw_intf.c dpu_hw_intf_setup_timing_engine), so decoding them must give the mode back.
"""

from __future__ import annotations

import sys
import unittest
from dataclasses import dataclass
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO_ROOT / "malum-xlate" / "q8b"))

import q8b_disp_decode as dd  # noqa: E402
import q8b_logcheck as lc  # noqa: E402


@dataclass
class Mode:
    hdisplay: int
    hsync_start: int
    hsync_end: int
    htotal: int
    vdisplay: int
    vsync_start: int
    vsync_end: int
    vtotal: int
    clock_khz: int
    h_active_low: bool = False
    v_active_low: bool = False


CEA_1080P60 = Mode(1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 148500)
CEA_720P60 = Mode(1280, 1390, 1430, 1650, 720, 725, 730, 750, 74250)


def dp_link_regs(m: Mode, lanes: int, rate_khz: int, bpc_code: int = 1) -> dict[int, int]:
    """REG_DP_* (dp_reg.h) relative to the link region, as Linux writes them."""
    config = (2 << 13) | ((lanes - 1) << 4) | 0x40 | 0x4 | 0x2 | 0x1 | (bpc_code << 8)
    nvid = 0x8000  # DP_LINK_CONSTANT_N_VALUE; Linux keeps mvid/nvid == stream clock / link rate
    mvid = round(m.clock_khz * nvid / rate_khz)
    if rate_khz == 540000:
        mvid, nvid = mvid * 2, nvid * 2
    return {
        0x00: 0x1,                                      # MAINLINK_CTRL: ENABLE
        0x04: 0x80,                                     # STATE_CTRL: SEND_VIDEO
        0x08: config,
        0x10: mvid,
        0x18: nvid,
        0x1C: (m.vtotal << 16) | m.htotal,
        0x20: ((m.vtotal - m.vsync_start) << 16) | (m.htotal - m.hsync_start),
        0x24: (int(m.v_active_low) << 31) | ((m.vsync_end - m.vsync_start) << 16)
        | (int(m.h_active_low) << 15) | (m.hsync_end - m.hsync_start),
        0x28: (m.vdisplay << 16) | m.hdisplay,
        0x40: 0x1 | (1 << 3),                           # MAINLINK_READY: FOR_VIDEO
    }


def intf_regs(m: Mode, dp_path: bool = True) -> dict[int, int]:
    """INTF_* (dpu_hw_intf.c) as dpu_hw_intf_setup_timing_engine writes them for this mode."""
    hsw, hbp, hfp = m.hsync_end - m.hsync_start, m.htotal - m.hsync_end, m.hsync_start - m.hdisplay
    vsw, vbp, vfp = m.vsync_end - m.vsync_start, m.vtotal - m.vsync_end, m.vsync_start - m.vdisplay
    hp, vp = m.htotal, m.vtotal
    dvs = (vsw + vbp) * hp
    dve = (vp - vfp) * hp - 1
    hs_x, he_x = hbp + hsw, hp - hfp - 1
    active_hctl = active_vs = active_ve = 0
    display_hctl = (he_x << 16) | hs_x
    if dp_path:
        dvs += hsw + hbp
        dve -= hfp
        active_hctl = ((hs_x + m.hdisplay - 1) << 16) | hs_x
        display_hctl = active_hctl
        active_vs, active_ve = dvs, dvs + m.vdisplay * hp - 1
    return {
        0x000: 0x1,                                     # TIMING_ENGINE_EN
        0x008: (hp << 16) | hsw,
        0x00C: vp * hp,
        0x014: vsw * hp,
        0x01C: dvs,
        0x024: dve,
        0x02C: active_vs,
        0x034: active_ve,
        0x03C: display_hctl,
        0x040: active_hctl,
        0x050: (int(m.v_active_low) << 1) | int(m.h_active_low),
        0x090: 2 | (2 << 2) | (2 << 4) | (0x21 << 8),   # PANEL_FORMAT: 8 bpc
    }


def dump(window: str, regs: dict[int, int]) -> str:
    """The kext's rows (q8b_disp_probe.cpp): 16 bytes a row, all-zero rows left out."""
    out = []
    for base in sorted({off & ~0xF for off in regs}):
        w = [regs.get(base + 4 * i, 0) for i in range(4)]
        if any(w):
            out.append(f"[Q8B-DISP] {window} +0x{base:03x}: " + " ".join(f"{x:08x}" for x in w))
    return "\n".join(out)


def probe_log(m: Mode, lanes: int = 4, rate: int = 270000, dp_path: bool = True) -> str:
    return "\n".join([
        "[Q8B-DISP] probe: DP2 controller, MDP top and INTF_6 as UEFI left them (non-zero rows)",
        dump("dp2.ahb", {0x0: 0x10050000}),
        dump("dp2.link", dp_link_regs(m, lanes, rate)),
        dump("mdp.intf6", intf_regs(m, dp_path)),
        "[Q8B-DISP] probe done: 9 rows",
    ])


class TestParse(unittest.TestCase):
    def test_rows_become_words_by_offset(self) -> None:
        regs = dd.parse("junk\r\n\x1b[0m[Q8B-DISP] dp2.link +0x010: 00004666 00000000 00008000 08980465\n")
        self.assertEqual(regs["dp2.link"][0x10], 0x4666)
        self.assertEqual(regs["dp2.link"][0x18], 0x8000)
        self.assertEqual(regs["dp2.link"][0x1C], 0x08980465)
        self.assertEqual(regs["dp2.link"].get(0x14, 0), 0)

    def test_no_rows_no_state(self) -> None:
        self.assertIsNone(dd.decode(dd.parse("[Q8B-DISP] probe skipped: no GOP framebuffer\n")))


class TestDecode(unittest.TestCase):
    def test_1080p60_on_four_lanes_hbr(self) -> None:
        s = dd.decode(dd.parse(probe_log(CEA_1080P60)))
        assert s is not None
        self.assertEqual((s.hdisplay, s.vdisplay, s.htotal, s.vtotal), (1920, 1080, 2200, 1125))
        self.assertEqual((s.hsync_start, s.hsync_end, s.vsync_start, s.vsync_end), (2008, 2052, 1084, 1089))
        self.assertEqual((s.lanes, s.bpc), (4, 8))
        self.assertTrue(s.video_on)
        self.assertEqual(s.hw_version, (1, 5))
        self.assertEqual([c.rate_khz for c in s.link_rates], [270000])
        self.assertAlmostEqual(s.link_rates[0].pixel_khz, 148500, delta=10)
        self.assertAlmostEqual(s.link_rates[0].refresh_hz, 60.0, places=2)

    def test_hbr2_link_rate_is_recovered(self) -> None:
        s = dd.decode(dd.parse(probe_log(CEA_1080P60, lanes=2, rate=540000)))
        assert s is not None
        self.assertEqual(s.lanes, 2)
        self.assertEqual([c.rate_khz for c in s.link_rates], [540000])

    def test_intf_agrees_on_both_intf_paths(self) -> None:
        for dp_path in (True, False):
            with self.subTest(dp_path=dp_path):
                s = dd.decode(dd.parse(probe_log(CEA_720P60, dp_path=dp_path)))
                assert s is not None
                self.assertEqual(s.intf_mode, (1280, 720, 1650, 750))
                self.assertEqual(s.mismatches, [])
                self.assertTrue(s.intf_on)

    def test_intf_disagreeing_with_dp_is_reported(self) -> None:
        log = "\n".join([dump("dp2.link", dp_link_regs(CEA_1080P60, 4, 270000)),
                         dump("mdp.intf6", intf_regs(CEA_720P60))])
        s = dd.decode(dd.parse(log))
        assert s is not None
        self.assertTrue(s.mismatches)

    def test_negative_sync_polarity(self) -> None:
        m = Mode(1280, 1328, 1360, 1440, 800, 803, 809, 823, 71000, h_active_low=False, v_active_low=True)
        s = dd.decode(dd.parse(probe_log(m)))
        assert s is not None
        self.assertEqual((s.hsync_negative, s.vsync_negative), (False, True))
        self.assertEqual((s.hdisplay, s.vdisplay), (1280, 800))

    def test_without_software_mvid_the_rate_stays_unknown(self) -> None:
        regs = dp_link_regs(CEA_1080P60, 4, 270000)
        regs[0x10] = regs[0x18] = 0
        s = dd.decode(dd.parse(dump("dp2.link", regs)))
        assert s is not None
        self.assertEqual(s.link_rates, [])
        self.assertTrue(any("MVID" in line for line in dd.report(s)))


class TestModesOnThisLink(unittest.TestCase):
    def test_four_lanes_hbr_carries_1080p60_not_2160p60(self) -> None:
        s = dd.decode(dd.parse(probe_log(CEA_1080P60)))
        assert s is not None
        fits = {name: ok for name, _, ok in dd.modes_on_link(s)}
        self.assertTrue(fits["1920x1080@60"])
        self.assertTrue(fits["3840x2160@30"])
        self.assertFalse(fits["3840x2160@60"])

    def test_report_names_mode_link_and_retraining(self) -> None:
        s = dd.decode(dd.parse(probe_log(CEA_1080P60)))
        assert s is not None
        text = "\n".join(dd.report(s))
        self.assertIn("1920x1080", text)
        self.assertIn("60.00 Hz", text)
        self.assertIn("4 lanes", text)
        self.assertIn("HBR", text)
        self.assertIn("retrain", text)


class TestLogcheckUsesTheDecoder(unittest.TestCase):
    def test_display_section_carries_the_decoded_mode(self) -> None:
        s = next(x for x in lc.check(probe_log(CEA_1080P60)).sections if x.name == "display")
        self.assertEqual(s.status, "ok")
        self.assertTrue(any("1920x1080" in n for n in s.notes))


if __name__ == "__main__":
    unittest.main()
