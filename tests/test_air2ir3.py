"""air2ir3 (AIR -> NIR -> Mesa ir3, FD690) against the stock SkyLight metallib.

Needs a built tool (malum-air2v3d with -DAIR2V3D_WITH_IR3=ON against build_mesa_pin.sh's tree):
  AIR2IR3_BIN=<build>/air2ir3  IR3_DISASM=~/Downloads/mesa-pin/build/src/freedreno/isa/ir3-disasm
Host evidence only: decoding and determinism say nothing about what an A690 computes.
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
DISASM = os.environ.get("IR3_DISASM", "")
METALLIB = Path("/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/"
                "SkyLightShaders.air64.metallib")
A690_CHIP_ID = "0x06090000"


def entry_names(data: bytes) -> list[str]:
    """Function names from the metallib's NAME tags; the library's own name ends in .metallib."""
    names, i = [], 0
    while (i := data.find(b"NAME", i)) >= 0:
        n = int.from_bytes(data[i + 4:i + 6], "little")
        s = data[i + 6:i + 6 + n]
        if n and s.endswith(b"\0") and all(32 < c < 127 for c in s[:-1]):
            names.append(s[:-1].decode())
        i += 4
    return [n for n in names if not n.endswith(".metallib")]


@unittest.skipUnless(BIN and Path(BIN).is_file() and METALLIB.is_file(),
                     "set AIR2IR3_BIN to a built air2ir3 (needs the SkyLight metallib)")
class TestAir2Ir3SkyLight(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = tempfile.TemporaryDirectory()
        cls.out = [Path(cls.tmp.name) / "a", Path(cls.tmp.name) / "b"]
        cls.entries = entry_names(METALLIB.read_bytes())
        cls.failed: dict[str, str] = {}
        for out in cls.out:
            out.mkdir()
            for e in cls.entries:
                r = subprocess.run([BIN, str(METALLIB), "--entry", e, "--out-dir", str(out)],
                                   capture_output=True, text=True, timeout=120)
                if r.returncode:
                    cls.failed[e] = (r.stderr or r.stdout).strip()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def programs(self) -> list[Path]:
        return sorted(self.out[0].glob("*.json"))

    def test_all_entries_compile(self) -> None:
        self.assertEqual(len(self.entries), 33)
        self.assertEqual(self.failed, {})
        self.assertEqual(len(self.programs()), 33)

    def test_json_describes_the_binary(self) -> None:
        for j in self.programs():
            d = json.loads(j.read_text())
            with self.subTest(j.name):
                self.assertEqual((d["format"], d["device"], d["mesa"]), (1, "FD690", "8deb2050a62"))
                isa = j.with_suffix(".ir3").read_bytes()
                self.assertEqual(len(isa), d["sizedwords"] * 4)
                code = d["constant_data_offset"]  # ir3 appends NIR constant data after the instructions
                self.assertEqual(code % 8, 0)
                self.assertLessEqual(code, len(isa))
                self.assertEqual(isa[code:code + len(d["constant_data"])], bytes(d["constant_data"]))
                # instrlen counts 16-instruction groups; ir3 pads the code to max(instrlen * 16, count + 4)
                # instructions (at least 4 NOPs, ir3_collect_info), rounded up to 16 (stats.instrs unrolls (rptN))
                self.assertTrue(d["instrlen"] * 16 <= code // 8 <= d["instrlen"] * 16 + 16, (d["instrlen"], code))
                self.assertIn(d["stage"], ("vs", "fs"))
                self.assertTrue(j.with_suffix(".dis").read_text().strip())
                if d["stage"] == "vs":
                    self.assertIn(0, [o["slot"] for o in d["outputs"]])  # VARYING_SLOT_POS

    def test_compiles_are_deterministic(self) -> None:
        for f in sorted(self.out[0].iterdir()):
            if f.suffix in (".ir3", ".json"):
                with self.subTest(f.name):
                    self.assertEqual(f.read_bytes(), (self.out[1] / f.name).read_bytes())

    def compile_uber(self, *fc: str) -> subprocess.CompletedProcess:
        args = [BIN, str(METALLIB), "--entry", "UberCompositeFragment", "--out-dir", self.tmp.name]
        for f in fc:
            args += ["--fc", f]
        return subprocess.run(args, capture_output=True, text=True, timeout=120)

    def test_enable_pcc_compiles(self) -> None:
        """Function constant 7 (enable_pcc) once crashed the frontend (air.convert kinds, then u2f32 of a 1-bit
        bool, which ir3's NIR validation rejects)."""
        r = self.compile_uber("7=true")
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])

    def test_enable_cc_is_an_explicit_reject(self) -> None:
        r = self.compile_uber("6=true")  # air.sample_texture_1d_array, the one AIR call the frontend lacks
        self.assertEqual(r.returncode, 2)
        self.assertIn("UNSUPPORTED_IR", r.stderr)

    def test_malformed_function_constant(self) -> None:
        for bad in ("x=true", "7", "7=", "=1", "7=1.5x"):
            with self.subTest(bad):
                self.assertEqual(self.compile_uber(bad).returncode, 1)

    @unittest.skipUnless(DISASM and Path(DISASM).is_file(), "set IR3_DISASM to Mesa's ir3-disasm")
    def test_every_instruction_decodes(self) -> None:
        """Mesa's standalone decoder, not the compiler's own printout: every instruction word decodes once
        (the constant data after constant_data_offset is not code)."""
        for isa in sorted(self.out[0].glob("*.ir3")):
            with self.subTest(isa.name):
                code = json.loads(isa.with_suffix(".json").read_text())["constant_data_offset"]
                only_code = Path(self.tmp.name) / "code.bin"
                only_code.write_bytes(isa.read_bytes()[:code])
                r = subprocess.run([DISASM, "-c", A690_CHIP_ID, str(only_code)], capture_output=True, text=True,
                                   timeout=60)
                self.assertEqual(r.returncode, 0)
                self.assertNotRegex(r.stdout + r.stderr, re.compile("invalid|error|unknown", re.I))
                index = {int(m) for m in re.findall(r"^\s*(\d+)\[", r.stdout, re.M)}  # labels repeat an index
                self.assertEqual(index, set(range(code // 8)))


if __name__ == "__main__":
    unittest.main()
