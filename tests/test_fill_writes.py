"""Clearing a target on the Q8B never reads it (malum-metal/blit.h): the plug-in's GPU buffers are mapped
write-combined there, where every read goes to memory."""
import subprocess
import tempfile
import unittest
from pathlib import Path

METAL = Path(__file__).resolve().parents[1] / "malum-metal"
SOURCE = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t *target;
static size_t target_bytes, reads;
static void *checked_copy(void *to, const void *from, size_t n) {
    const uint8_t *f = from;
    if (f < target + target_bytes && f + n > target) reads++;
    return memmove(to, from, n);
}
#undef memcpy
#define memcpy checked_copy
#include "blit.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main(void) {
    static const uint32_t formats[] = {80, 70, 115, 10, 30};
    static const size_t widths[] = {1, 3, 7, 16, 31, 33, 64, 257, 1920};
    for (size_t f = 0; f < sizeof formats / sizeof *formats; ++f) {
        const size_t unit = malum_bpp(formats[f]);
        if (!unit) continue;
        for (size_t w = 0; w < sizeof widths / sizeof *widths; ++w) {
            const size_t width = widths[w], height = 5, pitch = (width + 3) * unit;
            uint8_t *a = malloc(pitch * height), *b = malloc(pitch * height);
            CHECK(a && b);
            memmove(a, "", 0);
            for (size_t i = 0; i < pitch * height; ++i) a[i] = b[i] = (uint8_t)(i * 7);
            const MalumLayer area = {width > 4 ? 2 : 0, 1, width, 3};
            MalumBitmap d = {0};
            d.base = a, d.pitch = pitch, d.width = width + 2, d.height = height;
            d.length = pitch * height, d.format = formats[f];
            target = a, target_bytes = pitch * height;
            malum_fill(d, area, 0x80402010u, false);
            CHECK(!reads);
            /* the same bytes as one pixel at a time */
            const size_t right = area.x + area.width > d.width ? d.width : area.x + area.width;
            for (size_t y = area.y; y < area.y + area.height; ++y)
                for (size_t x = area.x; x < right; ++x)
                    malum_write(b + y * pitch, x, formats[f], 0x80402010u);
            CHECK(!memcmp(a, b, pitch * height));
            free(a), free(b);
        }
    }
    return 0;
}
"""


class TestFillWrites(unittest.TestCase):
    def test_target_is_never_read(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "t"
            subprocess.run(["cc", "-std=c11", "-O1", "-Wall", "-Werror", "-Wno-unused-function",
                            "-fsanitize=address,undefined", "-fno-builtin", "-DMALUM_GPU_VULKAN",
                            "-I", str(METAL), "-x", "c", "-", "-o", str(exe)],
                           input=SOURCE, text=True, check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
