"""Host test for AIR conversion name parsing in malum-air2v3d (no LLVM or Mesa needed)."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
SRC = TESTS.parent / "malum-air2v3d" / "src"


class TestAirConvert(unittest.TestCase):
    def test_kinds_come_from_their_tokens(self) -> None:
        """The destination's "f.f32" must not make an integer source a float (the enable_pcc SIGABRT)."""
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            self.skipTest("no host C++ compiler")
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "air_convert"
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", SRC,
                            TESTS / "air_convert_driver.cpp", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("air_convert PASS", r.stdout)


if __name__ == "__main__":
    unittest.main()
