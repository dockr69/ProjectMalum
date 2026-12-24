"""Which command buffer finishes a picture (malum-metal/frame_end.h)."""
import subprocess
import tempfile
import unittest
from pathlib import Path

METAL = Path(__file__).resolve().parents[1] / "malum-metal"
SOURCE = r"""
#include "frame_end.h"
#include <stdio.h>
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void) {
    MalumFrameEnd s = {0};
    for (int i = 0; i < 100; ++i) CHECK(malum_frame_finished(&s, false)); /* one command buffer a frame */
    for (int i = 0; i < 100; ++i) { /* two and three a frame, for any length of time */
        CHECK(!malum_frame_finished(&s, true));
        if (i & 1) CHECK(!malum_frame_finished(&s, true));
        CHECK(malum_frame_finished(&s, false));
    }
    for (int i = 0; i < MALUM_FRAME_PARTS; ++i) CHECK(!malum_frame_finished(&s, true));
    for (int i = 0; i < 100; ++i) CHECK(malum_frame_finished(&s, true)); /* only QuartzCore: the screen lives on */
    CHECK(malum_frame_finished(&s, false));
    CHECK(!malum_frame_finished(&s, true));
    return 0;
}
"""


class TestFrameEnd(unittest.TestCase):
    def test_rule(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "t"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(METAL), "-x", "c", "-",
                            "-o", str(exe)], input=SOURCE, text=True, check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)


if __name__ == "__main__":
    unittest.main()
