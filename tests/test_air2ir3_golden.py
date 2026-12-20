"""air2ir3 golden tests: hand-written AIR (malum-air2v3d/tests/air/*.ll) against what ir3 must make of it.

The checks name the instructions and constants each shader has to reduce to (from the pinned Mesa, 8deb2050a62),
not the bytes, so a scheduling change shows as a diff in one assertion rather than a blob mismatch.
Needs AIR2IR3_BIN (see tests/test_air2ir3.py). Host evidence only: nothing here ran on an A690.
"""
from __future__ import annotations

import json
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

BIN = os.environ.get("AIR2IR3_BIN", "")
FIXTURES = Path(__file__).resolve().parent.parent / "malum-air2v3d" / "tests" / "air"
UBO, SSBO = 1, 2  # Air2V3DBindingKind
NO_REG = 252  # regid(63, 0): an input ir3 lists but gives no register


def body(dis: str) -> list[str]:
    """Instruction lines of a .dis, without comments, header annotations and the trailing nop padding."""
    lines = [ln.strip() for ln in dis.splitlines()]
    return [ln for ln in lines if ln and not ln.startswith((";", "@", "Native code")) and ln != "nop"]


@unittest.skipUnless(BIN and Path(BIN).is_file(), "set AIR2IR3_BIN to a built air2ir3")
class TestAir2Ir3Golden(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory()
        cls.out = Path(cls.tmp.name)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def compile(self, entry: str, stage: str) -> tuple[dict, list[str]]:
        r = subprocess.run([BIN, str(FIXTURES / f"{entry}.ll"), "--entry", entry, "--out-dir", str(self.out)],
                           capture_output=True, text=True, timeout=120)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        base = f"{entry}.{stage}"
        prog = json.loads((self.out / f"{base}.json").read_text())
        self.assertEqual(len((self.out / f"{base}.ir3").read_bytes()) % 16, 0)
        return prog, body((self.out / f"{base}.dis").read_text())

    def test_constant_colour(self) -> None:
        prog, code = self.compile("fs_const", "fs")
        self.assertEqual(code, ["mov.u32u32 r0.x, 0x3e800000", "mov.u32u32 r0.y, 0x3f000000",
                                "mov.u32u32 r0.z, 0x3f400000", "mov.u32u32 r0.w, 0x3f800000", "end"])
        self.assertEqual(prog["constlen"], 0)
        self.assertEqual([i for i in prog["inputs"] if i["regid"] != NO_REG], [])

    def test_textured_composite(self) -> None:
        """sample * tint + offset: the sample is a prefetch, the two UBO vec4s are pushed to c0/c1."""
        prog, code = self.compile("fs_composite", "fs")
        self.assertEqual(code[-1], "end")
        self.assertTrue(any(ln.startswith("bary.f") for ln in code), code)
        fma = [ln for ln in code if "mad.f32" in ln]
        self.assertEqual(len(fma), 1, code)
        self.assertIn("(rpt3)", fma[0])
        self.assertIn("c0.x", fma[0])
        self.assertIn("c1.x", fma[0])
        # 32 bytes read, ir3 pushes UBO ranges in 64-byte (4 vec4) units
        self.assertEqual([(u["block"], u["start"], u["end"]) for u in prog["ubo_ranges"]], [(0, 0, 64)])
        kinds = sorted(b["kind"] for b in prog["bindings"])
        self.assertIn(UBO, kinds)

    def test_vertex_scale(self) -> None:
        prog, code = self.compile("vs_quad", "vs")
        self.assertEqual(len(prog["inputs"]), 2)
        mul = [ln for ln in code if ln.startswith("(rpt3)mul.f")]
        self.assertEqual(len(mul), 1, code)
        self.assertIn("c0.x", mul[0])

    def test_compute_saxpy(self) -> None:
        """y[i] = alpha * x[i] + y[i]: two SSBO loads, one fma with the UBO value, one SSBO store, and a
        global id built from workgroup id and local id (lowered before ir3 sees it)."""
        prog, code = self.compile("cs_saxpy", "cs")
        self.assertEqual(prog["local_size"], [16, 1, 1])
        loads = [ln for ln in code if ln.startswith("ldib")]
        stores = [ln for ln in code if ln.startswith("stib")]
        self.assertEqual(len(loads), 2, code)
        self.assertEqual(len(stores), 1, code)
        self.assertEqual({ln.split(", ")[-1] for ln in loads}, {"0", "1"})  # x is SSBO 0, y SSBO 1
        self.assertTrue(stores[0].endswith(", 1"), stores[0])
        self.assertEqual(len([ln for ln in code if "mad.f32" in ln]), 1, code)
        self.assertTrue(any(re.match(r"(\(\w+\))*shl\.b ", ln) for ln in code), code)  # workgroup id * 16
        bindings = {b["name"]: (b["kind"], b["slot"]) for b in prog["bindings"]}
        self.assertEqual(bindings, {"x": (SSBO, 0), "y": (SSBO, 1), "alpha": (UBO, 0)})

    def test_1d_array_lut(self) -> None:
        """Metal passes the layer as an integer; NIR wants it as the last float coordinate of an array sample.
        ir3 samples 1D as 2D at y = 0.5 and adds 0.5 to the layer (the hardware truncates it), so each lookup is
        (u|v, 0.5, layer + 0.5): 0.5 for layer 0, 2.5 (0x40200000) for layer 2."""
        prog, code = self.compile("fs_lut1d_array", "fs")
        sam = [ln for ln in code if ln.split()[-1] == "t#0"]
        self.assertEqual(len(sam), 2, code)
        self.assertTrue(all(ln.startswith("sam.a ") for ln in sam), sam)  # array sample
        imms = [ln.split(", ")[-1] for ln in code if ln.startswith("mov.u32u32")]
        self.assertEqual(sorted(imms), ["0x3f000000"] * 3 + ["0x40200000"], code)
        self.assertEqual(len([ln for ln in code if ln.startswith("bary.f")]), 2, code)

    def test_entry_name_cannot_leave_out_dir(self) -> None:
        """The entry name comes from the input file; it must not become a path."""
        src = (FIXTURES / "fs_const.ll").read_text().replace("@fs_const", '@"../escape"')
        with tempfile.TemporaryDirectory() as d:
            ll, out = Path(d) / "evil.ll", Path(d) / "out"
            ll.write_text(src)
            out.mkdir()
            r = subprocess.run([BIN, str(ll), "--entry", "../escape", "--out-dir", str(out)],
                               capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 1, r.stderr)
            self.assertEqual(sorted(p.name for p in Path(d).iterdir()), ["evil.ll", "out"])
            self.assertEqual(list(out.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
