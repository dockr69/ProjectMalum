#!/usr/bin/env python3
"""Cortex-A76 cache-maintenance hooks in malum-xlate/inject_el1_shim.py (a76_cache.S)."""
from __future__ import annotations

import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "malum-xlate"))
sys.path.insert(0, str(REPO_ROOT / "malum-xlate" / "q8b"))

import inject_el1_shim as m  # noqa: E402
import q8b_kernel  # noqa: E402

NOP = 0xD503201F


def image() -> bytearray:
    """Synthetic kernelcache with every hook site holding its original 26B131 words."""
    sites = [(va, orig) for va, orig, _ in (*m.CACHE_HOOKS, *m.CACHE_PATCHES)]
    end = max(m.off(va) + 4 * len(orig) for va, orig in sites)
    kc = bytearray(max(end, m.off(m.CACHE_VA + m.CACHE_SLOT)) + 0x100)
    kc[m.off(m.CACHE_VA):m.off(m.CACHE_VA) + 16] = b"\xa5" * 16  # stale bytes the install must replace
    for va, orig in sites:
        struct.pack_into(f"<{len(orig)}I", kc, m.off(va), *orig)
    return kc


def fake_code(shift: int = 0) -> tuple[bytes, dict[str, int]]:
    names = sorted({sym for _, _, sym in m.CACHE_HOOKS})
    syms = {name: m.CACHE_VA + shift + 0x40 * i for i, name in enumerate(names)}
    return struct.pack("<I", 0xD65F03C0) * (0x40 * len(names) // 4), syms


class TestCacheSlot(unittest.TestCase):
    def test_slot_is_the_top_of_the_shim_region(self) -> None:
        self.assertEqual(m.CACHE_VA + m.CACHE_SLOT, m.SHIM_VA + m.SHIM_REGION)
        self.assertEqual(m.CACHE_VA % 64, 0)

    def test_install_routes_every_site(self) -> None:
        kc = image()
        code, syms = fake_code()
        self.assertEqual(m.ensure_cache_support(kc, code, syms), len(m.CACHE_HOOKS) + len(m.CACHE_PATCHES))
        for va, orig, sym in m.CACHE_HOOKS:
            got = struct.unpack_from(f"<{len(orig)}I", kc, m.off(va))
            self.assertEqual(got[0], m.enc_b(va, syms[sym]))
            self.assertEqual(got[1:], orig[1:])
        for va, orig, new in m.CACHE_PATCHES:
            self.assertEqual(struct.unpack_from(f"<{len(new)}I", kc, m.off(va)), new)
        slot = kc[m.off(m.CACHE_VA):m.off(m.CACHE_VA) + m.CACHE_SLOT]
        self.assertEqual(bytes(slot[:len(code)]), code)
        self.assertEqual(set(struct.unpack(f"<{(m.CACHE_SLOT - len(code)) // 4}I", slot[len(code):])), {NOP})

    def test_fresh_mode_rejects_patched_image(self) -> None:
        kc = image()
        m.ensure_cache_support(kc, *fake_code())
        with self.assertRaises(RuntimeError):
            m.ensure_cache_support(kc, *fake_code())

    def test_reinject_is_idempotent_and_follows_moved_symbols(self) -> None:
        kc = image()
        m.ensure_cache_support(kc, *fake_code(), allow_already_patched=True)
        once = bytes(kc)
        self.assertEqual(m.ensure_cache_support(kc, *fake_code(), allow_already_patched=True), 0)
        self.assertEqual(bytes(kc), once)
        code, moved = fake_code(shift=0x10)
        self.assertEqual(m.ensure_cache_support(kc, code, moved, allow_already_patched=True), 0)
        for va, _, sym in m.CACHE_HOOKS:
            self.assertEqual(m.rd32(kc, va), m.enc_b(va, moved[sym]))

    def test_bzero_sites_continue_where_the_originals_did(self) -> None:
        def cbz_target(pc: int, w: int) -> int:
            self.assertEqual(w & 0xFF00001F, 0x34000019)  # cbz w25
            imm = (w >> 5) & 0x7FFFF
            return pc + 4 * (imm - (1 << 19) if imm & (1 << 18) else imm)

        hooks = {va: orig for va, orig, sym in m.CACHE_HOOKS if sym == "a76_bzero_phys_post"}
        self.assertEqual(set(hooks), {m.BZERO_POST_A_VA, m.BZERO_POST_B_VA})
        for va, orig in hooks.items():
            self.assertEqual(cbz_target(va, orig[0]), m.CACHE_DEFSYMS["a76_bzero_phys_next"])
        unmap = m.CACHE_DEFSYMS["a76_bzero_phys_unmap"]
        self.assertEqual(unmap, m.BZERO_POST_A_VA + 4)  # site A falls through into the unmap
        self.assertEqual(m.branch_target(m.BZERO_POST_B_VA + 4, hooks[m.BZERO_POST_B_VA][1]), unmap)

    def test_unknown_site_is_refused_before_any_write(self) -> None:
        for va, orig, _ in (*m.CACHE_HOOKS, *m.CACHE_PATCHES):
            kc = image()
            struct.pack_into("<I", kc, m.off(va) + 4 * (len(orig) - 1), NOP)
            before = bytes(kc)
            with self.assertRaises(RuntimeError):
                m.ensure_cache_support(kc, *fake_code(), allow_already_patched=True)
            self.assertEqual(bytes(kc), before)


class TestShimAge(unittest.TestCase):
    """make_bundle refuses a kernel whose EL1 shim predates the emulation userland needs."""

    def setUp(self) -> None:
        self.kc = bytearray(max(m.off(m.EL0_SYNC_VECTOR_VA), m.off(m.LSE2_CALL_VA)) + 4)
        m.wr32(self.kc, m.EL0_SYNC_VECTOR_VA, m.enc_b(m.EL0_SYNC_VECTOR_VA, m.XNU_EL0_SYNC_STUB_VA))
        m.wr32(self.kc, m.LSE2_CALL_VA, m.enc_bl(m.LSE2_CALL_VA, m.LSE2_ALIGN_FAULT_VA))

    def test_old_shim_is_refused(self) -> None:
        with self.assertRaisesRegex(ValueError, "FRINTTS.*unaligned atomics.*--reinject"):
            q8b_kernel.require_current_shim(self.kc)

    def test_one_missing_part_is_enough(self) -> None:
        m.wr32(self.kc, m.EL0_SYNC_VECTOR_VA, m.enc_b(m.EL0_SYNC_VECTOR_VA, m.CACHE_VA))
        with self.assertRaisesRegex(ValueError, "lacks unaligned atomics:"):
            q8b_kernel.require_current_shim(self.kc)

    def test_current_shim_passes(self) -> None:
        m.wr32(self.kc, m.EL0_SYNC_VECTOR_VA, m.enc_b(m.EL0_SYNC_VECTOR_VA, m.CACHE_VA))
        m.wr32(self.kc, m.LSE2_CALL_VA, m.enc_bl(m.LSE2_CALL_VA, m.CACHE_VA))
        q8b_kernel.require_current_shim(self.kc)

    def test_make_bundle_checks_first(self) -> None:
        source = (REPO_ROOT / "malum-xlate" / "q8b" / "make_bundle.py").read_text()
        self.assertLess(source.index("q8b_kernel.require_current_shim(img)"),
                        source.index("q8b_kernel.patch_cache_maintenance(img)"))


def assembles() -> bool:
    try:
        m.binutils()
    except RuntimeError:
        return False
    return True


@unittest.skipUnless(assembles(), "neither aarch64 binutils nor LLVM found (LLVM_BIN)")
class TestQ8bBundle(unittest.TestCase):
    def test_bundle_kernel_gets_the_hooks_whatever_its_age(self) -> None:
        kc = image()
        self.assertEqual(q8b_kernel.patch_cache_maintenance(kc), len(m.CACHE_HOOKS) + len(m.CACHE_PATCHES))
        for va, orig, _ in m.CACHE_HOOKS:
            target = m.branch_target(va, m.rd32(kc, va))
            self.assertTrue(target is not None and m.CACHE_VA <= target < m.CACHE_VA + m.CACHE_SLOT)
        once = bytes(kc)
        self.assertEqual(q8b_kernel.patch_cache_maintenance(kc), 0)  # an image that has them already
        self.assertEqual(bytes(kc), once)

    def test_make_bundle_applies_them(self) -> None:
        source = (REPO_ROOT / "malum-xlate" / "q8b" / "make_bundle.py").read_text()
        self.assertIn("q8b_kernel.patch_cache_maintenance(img)", source)


@unittest.skipUnless(assembles(), "neither aarch64 binutils nor LLVM found (LLVM_BIN)")
class TestCacheLink(unittest.TestCase):
    def test_links_inside_the_slot(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            code, syms = m.link_cache_support(Path(td))
        self.assertLessEqual(len(code), m.CACHE_SLOT)
        for _, _, sym in m.CACHE_HOOKS:
            self.assertIn(sym, syms)
            self.assertTrue(m.CACHE_VA <= syms[sym] < m.CACHE_VA + len(code))
        words = struct.unpack(f"<{len(code) // 4}I", code)
        self.assertIn(0xD53B0029, words)  # mrs x9, ctr_el0: the stride comes from DminLine
        self.assertNotIn(0x91020000, words)  # add x0, x0, #0x80: no fixed 128-byte stride

    def test_attribute_rewrites_match_assembler(self) -> None:
        # b.eq keeps the original b.ne's offset, so it is checked as a raw word.
        sources = {
            0xFFFFFE000A0924DC: ("tst w25, #0xc", None, "nop", "nop"),
            0xFFFFFE000A0925A8: ("tst w23, #0xc", "cset w8, ne", "nop"),
        }
        patches = {va: new for va, _, new in m.CACHE_PATCHES}
        self.assertEqual(set(patches), set(sources))
        self.assertEqual(patches[0xFFFFFE000A0924DC][1], 0x54FFF660)  # b.eq 0xfffffe000a0923ac
        with tempfile.TemporaryDirectory() as td:
            for va, lines in sources.items():
                src, obj, bin_ = (Path(td) / f"{va:x}.{e}" for e in ("S", "o", "bin"))
                src.write_text("\n".join(line or "nop" for line in lines) + "\n")
                tools = m.binutils()
                subprocess.run([*tools["as"], str(src), "-o", str(obj)], check=True)
                subprocess.run([tools["objcopy"], "-O", "binary", str(obj), str(bin_)], check=True)
                words = struct.unpack(f"<{len(lines)}I", bin_.read_bytes())
                for got, want, line in zip(words, patches[va], lines):
                    if line is not None:
                        self.assertEqual(got, want, line)

    def test_kernel_references_resolve(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            code, _ = m.link_cache_support(Path(td))
        words = struct.unpack(f"<{len(code) // 4}I", code)
        branches, data = set(), set()
        for i, w in enumerate(words):
            pc = m.CACHE_VA + 4 * i
            target = m.branch_target(pc, w)
            if target is not None:
                branches.add(target)
            if (w & 0x9F000000) == 0x90000000:  # adrp, then ldr x / add on the same register
                imm = (((w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3)
                page = (pc & ~0xFFF) + ((imm - (1 << 21) if imm & (1 << 20) else imm) << 12)
                nxt = words[i + 1]
                lo12 = ((nxt >> 10) & 0xFFF) * (8 if (nxt & 0xFFC00000) == 0xF9400000 else 1)
                data.add(page + lo12)
        globals_ = {v for k, v in m.CACHE_DEFSYMS.items() if not k.endswith(("_resume", "_next", "_unmap"))}
        self.assertEqual(data, globals_)
        resumes = {v for k, v in m.CACHE_DEFSYMS.items() if k.endswith(("_resume", "_next", "_unmap"))}
        self.assertLessEqual(resumes, branches)
        self.assertEqual(m.CACHE_DEFSYMS["a76_wimg_to_pte_resume"], m.WIMG_TO_PTE_VA + 4)


if __name__ == "__main__":
    unittest.main()
