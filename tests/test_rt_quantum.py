"""The kernel's upper limit for real-time threads: found in the kernelcache (malum-kext/kpi_rt_quantum.py) and raised
for CoreAudio (malum-kext/rt_quantum.hpp). MALUM_KC_REF names a real kernelcache for the last test."""
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
sys.path.insert(0, str(KEXT))
import kpi_rt_quantum  # noqa: E402

BASE = 0xFFFFFE0007004000
FUNC = BASE + 0x1000
LIMIT = BASE + 0x5B70


def adrp(rd: int, at: int, to: int) -> int:
    d = ((to >> 12) - (at >> 12)) & 0x1FFFFF
    return 0x90000000 | (d & 3) << 29 | (d >> 2) << 5 | rd


def ldr_w(rt: int, rn: int, to: int) -> int:
    return 0xB9400000 | ((to & 0xFFF) >> 2) << 10 | rn << 5 | rt


def check_code(at: int, high: int, low: int) -> list[int]:
    """As in macOS 27.2.1: constraint >= computation, computation <= high, computation >= low."""
    return [adrp(10, at, high), ldr_w(10, 10, high), adrp(11, at + 8, low), ldr_w(11, 11, low),
            0x6B08013F,   # cmp w9, w8
            0x7A4A2102,   # ccmp w8, w10, #2, hs
            0x7A4B9100]   # ccmp w8, w11, #0, ls


def image(*places: tuple[int, int, int]) -> bytes:
    raw = bytearray(0x8000)
    for at, high, low in places:
        struct.pack_into("<7I", raw, at - BASE, *check_code(at, high, low))
    return bytes(raw)


class TestFind(unittest.TestCase):
    syms = {"_thread_policy_set": FUNC}

    def find(self, raw: bytes) -> int:
        return kpi_rt_quantum.find_max_rt_quantum(raw, self.syms, BASE)

    def test_finds_the_upper_limit(self) -> None:
        self.assertEqual(self.find(image((FUNC + 0x43C, LIMIT, LIMIT + 4))), LIMIT)

    def test_nothing_or_two_answers_are_refused(self) -> None:
        for raw in (image(), image((FUNC + 0x100, LIMIT, LIMIT + 4), (FUNC + 0x200, LIMIT + 16, LIMIT + 20)),
                    image((FUNC + 0x100, LIMIT, LIMIT + 8))):
            with self.assertRaises(RuntimeError):
                self.find(raw)

    @unittest.skipUnless(os.environ.get("MALUM_KC_REF"), "MALUM_KC_REF names no kernelcache")
    def test_real_kernel(self) -> None:
        import gen_vma2_kpi
        kc = Path(os.environ["MALUM_KC_REF"])
        syms, _ = gen_vma2_kpi.load_symbols(kc)
        self.assertEqual(kpi_rt_quantum.find_max_rt_quantum(kc.read_bytes(), syms, gen_vma2_kpi.VIRT_BASE),
                         0xFFFFFE000ABB6B70)


class TestLimit(unittest.TestCase):
    def test_values(self) -> None:
        cxx = "/usr/bin/clang++"
        with tempfile.TemporaryDirectory() as td:
            src, exe = Path(td) / "t.cpp", Path(td) / "t"
            src.write_text('#include "rt_quantum.hpp"\n' + "using malum::rt_quantum::limit;\n"
                           "static_assert(limit(960000, 19200000) == 1200000);   // the Q8B: 50 ms -> 62.5 ms\n"
                           "static_assert(limit(1200000, 24000000) == 1200000);  // Apple's own rate\n"
                           "static_assert(limit(2700000, 54000000) == 2700000);  // the Pi 5: above it already\n"
                           "static_assert(limit(1200000, 19200000) == 1200000);  // raised before\n"
                           "static_assert(limit(12345, 19200000) == 12345);      // not 50 ms: not the variable we know\n"
                           "static_assert(limit(960000, 0) == 960000);\n"
                           "int main() {}\n")
            subprocess.run([cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", KEXT, src, "-o", exe], check=True)


if __name__ == "__main__":
    unittest.main()
