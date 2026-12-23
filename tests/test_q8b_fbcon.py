#!/usr/bin/env python3
"""Tests for the EL2 stub's GOP framebuffer console (malum-xlate/q8b/q8b_fbcon.c), run on the host through
tests/q8b_fbcon_harness.c with ASan/UBSan where available."""
from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
Q8B_DIR = REPO_ROOT / "malum-xlate" / "q8b"
CC = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc") or "cc"

# 'A' from font8x8 (0c 1e 33 33 3f 33 33 00), bit 0 drawn leftmost
GLYPH_A = ["..##....", ".####...", "##..##..", "##..##..", "######..", "##..##..", "##..##..", "........"]


class TestFbcon(unittest.TestCase):
    tmp: Path
    harness: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = Path(tempfile.mkdtemp(prefix="malum-q8b-fbcon-"))
        cls.harness = cls.tmp / "fbcon"
        flags = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", f"-I{Q8B_DIR}",
                 "-DMQ8B_FBCON_COUNT_STORE()=(void)({ extern unsigned long g_stores; ++g_stores; })"]
        srcs = [str(REPO_ROOT / "tests" / "q8b_fbcon_harness.c"), str(Q8B_DIR / "q8b_fbcon.c")]
        san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        if subprocess.run([CC, *flags, *san, *srcs, "-o", str(cls.harness)], capture_output=True).returncode:
            subprocess.run([CC, *flags, *srcs, "-o", str(cls.harness)], check=True)

    @classmethod
    def tearDownClass(cls) -> None:
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def render(self, w: int, h: int, stride: int, text: str) -> tuple[list[str], list[str]]:
        r = subprocess.run([str(self.harness), "render", str(w), str(h), str(stride), text],
                           capture_output=True, text=True, check=True)
        lines = r.stdout.splitlines()
        return lines[0].split(), lines[1:]

    def cell(self, screen: list[str], col: int, row: int) -> list[str]:
        return [line[col * 8:col * 8 + 8] for line in screen[row * 8:row * 8 + 8]]

    def test_glyph_shape_and_position(self) -> None:
        state, screen = self.render(32, 16, 128, "xA")
        self.assertEqual(state, ["on", "1", "4", "2", "2", "0"])
        self.assertEqual(self.cell(screen, 1, 0), GLYPH_A)
        self.assertEqual(self.cell(screen, 2, 0), ["." * 8] * 8)

    def test_scale_two_from_1280x720(self) -> None:
        state, screen = self.render(1280, 720, 1280 * 4, "A")
        self.assertEqual(state, ["on", "2", "80", "45", "1", "0"])
        doubled = [line.replace("#", "##").replace(".", "..") for line in GLYPH_A]
        self.assertEqual([line[:16] for line in screen[:16]], [row for row in doubled for _ in (0, 1)])

    def test_stride_padding_is_never_written(self) -> None:
        _, screen = self.render(20, 16, 24 * 4, "ab\ncd\nef")
        self.assertTrue(all(line[20:] == "xxxx" for line in screen))
        self.assertTrue(all("x" not in line[:20] for line in screen))

    def test_newline_wraps_to_the_top_and_clears_ahead(self) -> None:
        state, screen = self.render(16, 24, 64, "A\nA\nA\nA")  # 3 rows: the 4th line lands in row 0
        self.assertEqual(state[3:], ["3", "1", "0"])
        self.assertEqual(self.cell(screen, 0, 0), GLYPH_A)
        self.assertEqual(self.cell(screen, 0, 1), ["." * 8] * 8)  # cleared ahead of the cursor
        self.assertEqual(self.cell(screen, 0, 2), GLYPH_A)

    def test_a_shorter_line_over_an_old_one_leaves_nothing_behind(self) -> None:
        _, screen = self.render(32, 24, 128, "AAAA\nA\nA\nxA")  # row 0 again
        self.assertEqual(self.cell(screen, 1, 0), GLYPH_A)
        self.assertEqual([self.cell(screen, c, 0) for c in (2, 3)], [["." * 8] * 8] * 2)
        _, screen = self.render(32, 24, 128, "AAAA\\r \nA\nA\n")
        self.assertTrue(all(set(line) == {"."} for line in screen[:8]))

    def test_few_stores_per_character_at_4k(self) -> None:
        """XNU waits for every character: at about 0.5 us a store the text has to cost less than the UART's 87 us."""
        text = ("AppleVPKeyStore: operation failed (sel: 17 ret: e00002f0, -1)\n" * 300)
        r = subprocess.run([str(self.harness), "stores", "3840", "2160", "15360", text], capture_output=True, text=True,
                           check=True)
        self.assertLess(int(r.stdout.splitlines()[1]) / len(text), 170)

    def test_long_line_wraps_and_carriage_return(self) -> None:
        state, screen = self.render(16, 16, 64, "xxA")  # 2 columns: 'A' starts row 1
        self.assertEqual(state[3:], ["2", "1", "1"])
        self.assertEqual(self.cell(screen, 0, 1), GLYPH_A)
        state, screen = self.render(16, 16, 64, "xx\\rA")
        self.assertEqual(state[3:], ["2", "1", "0"])
        self.assertEqual(self.cell(screen, 0, 0), GLYPH_A)

    def test_off_leaves_the_screen_to_the_desktop(self) -> None:
        state, screen = self.render(32, 16, 128, "A\\oA\nA")  # \o: mq8b_fbcon_off
        self.assertEqual(state[0], "off")
        self.assertEqual(self.cell(screen, 0, 0), GLYPH_A)  # drawn before: stays
        self.assertEqual(self.cell(screen, 1, 0), ["." * 8] * 8)  # nothing after, not even the cleared row
        self.assertEqual(self.cell(screen, 0, 1), ["." * 8] * 8)

    def test_unprintable_bytes_show_as_question_mark(self) -> None:
        _, a = self.render(8, 8, 32, "\x01")
        _, b = self.render(8, 8, 32, "?")
        self.assertEqual(a, b)
        self.assertIn("#", "".join(a))

    def test_unusable_geometry_leaves_the_console_off_and_the_buffer_untouched(self) -> None:
        for what, (w, h, stride) in {"stride below width": (16, 16, 60), "stride not 4-aligned": (16, 16, 66),
                                     "narrower than a glyph": (7, 16, 32), "lower than a glyph": (16, 7, 64)}.items():
            with self.subTest(what):
                state, screen = self.render(w, h, stride, "A")
                self.assertEqual(state[0], "off")
                self.assertTrue(all(set(line) <= {"x"} for line in screen))


if __name__ == "__main__":
    unittest.main()
