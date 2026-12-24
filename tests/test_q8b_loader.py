#!/usr/bin/env python3
"""Deterministic tests for the Q8B bundle packer (q8b_bundle.py) and the loader's layout code
(q8b_layout.c, driven through tests/q8b_layout_harness.c built with the host C compiler).

The QEMU end-to-end check is malum-xlate/q8b/qemu_smoke.py; it needs QEMU, edk2 and LLVM and runs
here only when MALUM_Q8B_QEMU=1.
"""
from __future__ import annotations

import calendar
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
Q8B_DIR = REPO_ROOT / "malum-xlate" / "q8b"
sys.path.insert(0, str(Q8B_DIR))

import q8b_bundle as qb  # noqa: E402

CC = shutil.which("cc") or shutil.which("clang")


def minimal_elf(loads: list[tuple[int, int, int]]) -> bytes:
    """ELF64 LE header plus PT_LOAD program headers (vaddr, filesz, memsz)."""
    ehdr = bytearray(64)
    ehdr[:6] = b"\x7fELF\x02\x01"
    struct.pack_into("<Q", ehdr, 0x20, 64)
    struct.pack_into("<HH", ehdr, 0x36, 56, len(loads))
    ph = b"".join(struct.pack("<IIQQQQQQ", 1, 5, 0, v, v, f, m, 0x1000) for v, f, m in loads)
    return bytes(ehdr) + ph


def sample_bundle(kernel: bytes = b"\x1f\x20\x03\xd5" * 64, **kw) -> bytes:
    el2_bin = b"\xaa" * 0x40
    elf = minimal_elf([(0x40080000, 0x40, 0x40), (0x40080040, 0, 0x2000)])
    args = dict(el2_elf=elf, el2_bin=el2_bin, kernel=kernel, entry_offset=0, console="pl011:0x9000000",
                mem_size=0x10000000, cmdline="-v")
    args.update(kw)
    return qb.build(**args)


@unittest.skipUnless(CC, "no host C compiler")
class HarnessTestCase(unittest.TestCase):
    tmp: Path
    harness: Path

    @classmethod
    def setUpClass(cls) -> None:
        cls.tmp = Path(tempfile.mkdtemp(prefix="malum-q8b-test-"))
        cls.harness = cls.tmp / "harness"
        flags = ["-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", f"-I{Q8B_DIR}"]
        srcs = [str(REPO_ROOT / "tests" / "q8b_layout_harness.c"), str(Q8B_DIR / "q8b_layout.c")]
        san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        if subprocess.run([CC, *flags, *san, *srcs, "-o", str(cls.harness)], capture_output=True).returncode:
            subprocess.run([CC, *flags, *srcs, "-o", str(cls.harness)], check=True)

    @classmethod
    def tearDownClass(cls) -> None:
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def run_harness(self, *args: str) -> str:
        r = subprocess.run([str(self.harness), *args], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.strip()

    def validate(self, blob: bytes) -> str:
        p = self.tmp / "b.bin"
        p.write_bytes(blob)
        return self.run_harness("validate", str(p))


class TestAbi(HarnessTestCase):
    def test_c_layouts_match_python(self) -> None:
        got = dict(line.split() for line in self.run_harness("abi").splitlines())
        self.assertEqual(int(got["header"]), struct.calcsize(qb.HEADER_FMT))
        self.assertEqual(int(got["segment"]), struct.calcsize(qb.SEGMENT_FMT))
        self.assertEqual(int(got["fixup"]), struct.calcsize(qb.FIXUP_FMT))
        self.assertEqual(int(got["handoff"]), 176)
        self.assertEqual(int(got["header.console_base"]), 24)
        self.assertEqual(int(got["header.boot_args_offset"]), 64)
        self.assertEqual(int(got["fixup.offset"]), 8)
        self.assertEqual(int(got["handoff.mem_size"]), 48)
        self.assertEqual(int(got["handoff.fb_base"]), 56)
        self.assertEqual(int(got["handoff.fb_stride"]), 72)
        self.assertEqual(int(got["header.wdt_base"]), 80)
        self.assertEqual(int(got["handoff.wdt_base"]), 88)
        self.assertEqual(int(got["header.gicr_base"]), 88)
        self.assertEqual(int(got["header.gic_relay"]), 104)
        self.assertEqual(int(got["handoff.gicr_base"]), 104)
        self.assertEqual(int(got["handoff.gic_ds"]), 124)
        self.assertEqual(int(got["header.pcie_smmu_mode"]), 108)
        self.assertEqual(int(got["header.pcie_smmu_base"]), 112)
        self.assertEqual(int(got["handoff.pcie_smmu_base"]), 128)
        self.assertEqual(int(got["handoff.pcie_smmu_mode"]), 136)
        self.assertEqual(int(got["header"]), 128)
        self.assertEqual(int(got["header.usb_sid"]), 120)
        self.assertEqual(int(got["handoff.apps_smmu_base"]), 144)
        self.assertEqual(int(got["handoff.usb_sid"]), 152)
        self.assertEqual(int(got["handoff.usb_reserved"]), 156)
        self.assertEqual(int(got["handoff.usb_dma_cell"]), 160)
        self.assertEqual(int(got["handoff.gpucc_base"]), 168)  # gate G11 after ExitBootServices (stub)
        self.assertEqual(int(got["handoff"]), 176)

    def test_abi_version_10(self) -> None:
        got = dict(line.split() for line in self.run_harness("abi").splitlines())
        self.assertEqual(int(got["version"]), 10)
        self.assertEqual(qb.ABI_VERSION, 10)
        eth = [int(got[f"fix.eth{fn}_{name}"]) for fn in (0, 1) for name in ("bar0", "bar0_size", "bar4", "bar4_size")]
        self.assertEqual(eth, list(range(13, 21)))
        self.assertEqual(eth, [qb.FIX_ETH0_BAR0, qb.FIX_ETH0_BAR0_SIZE, qb.FIX_ETH0_BAR4, qb.FIX_ETH0_BAR4_SIZE,
                               qb.FIX_ETH1_BAR0, qb.FIX_ETH1_BAR0_SIZE, qb.FIX_ETH1_BAR4, qb.FIX_ETH1_BAR4_SIZE])
        self.assertEqual((int(got["fix.nvme_bar0"]), int(got["fix.nvme_bar0_size"]), int(got["fix.usb_dma"])),
                         (qb.FIX_NVME_BAR0, qb.FIX_NVME_BAR0_SIZE, qb.FIX_USB_DMA))

    def test_firmware_clock(self) -> None:
        """The clock XNU gets: EFI_TIME as UTC seconds; a clock earlier than the bundle (addend) does not count."""
        def seconds(*t: int, zone: int = 0x7FF) -> list[int]:
            raw = struct.pack("<HBBBBBxIhBx", *t, 0, zone, 0)
            return [int(v) for v in self.run_harness("time", raw.hex(), "1798000000").split()]
        for t in ((1970, 1, 1, 0, 0, 0), (2000, 2, 29, 23, 59, 59), (2026, 12, 23, 17, 45, 1), (2100, 3, 1, 0, 0, 0),
                  (2028, 12, 31, 12, 0, 0), (1972, 2, 29, 1, 2, 3)):
            want = calendar.timegm(t)
            self.assertEqual(seconds(*t), [want, max(want, 1798000000)])
        self.assertEqual(seconds(2026, 12, 23, 18, 0, 0, zone=-60)[0], calendar.timegm((2026, 12, 23, 17, 0, 0)))
        for bad in ((0, 0, 0, 0, 0, 0), (1969, 1, 1, 0, 0, 0), (2026, 13, 1, 0, 0, 0), (2026, 1, 1, 24, 0, 0)):
            self.assertEqual(seconds(*bad), [0, 1798000000])

    def test_wifi_bar_reaches_its_fixups(self) -> None:
        """G10 Wi-Fi (kinds 23, 24; 22 is the sound buffer): only bundles with the Wi-Fi probe carry them, so the ABI stays 10."""
        got = dict(line.split() for line in self.run_harness("abi").splitlines())
        self.assertEqual((int(got["fix.wifi_bar0"]), int(got["fix.wifi_bar0_size"])),
                         (qb.FIX_WIFI_BAR0, qb.FIX_WIFI_BAR0_SIZE))
        self.assertEqual((qb.FIX_WIFI_BAR0, qb.FIX_WIFI_BAR0_SIZE), (23, 24))
        self.assertEqual((int(got["fix.wifi_dma"]), int(got["wifi_dma_bytes"])), (qb.FIX_WIFI_DMA, qb.WIFI_DMA_BYTES))
        self.assertEqual(qb.FIX_WIFI_DMA, 25)
        out = self.run_harness("wifi", "0x420000000", "0x200000", "0xc8600000")
        self.assertEqual([int(v, 16) for v in out.split()], [0xc8600000, 0x420000000, 0x200000])

    def test_dma_memory_comes_from_the_filtered_regions(self) -> None:
        """efi_reserve.c: not from /reserved-memory, XNU's memory or an earlier reservation; 0 without room."""
        loader = Path(__file__).resolve().parent.parent / "malum-xlate/q8b"
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "efi_reserve_driver"
            subprocess.run([shutil.which("clang") or "cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                            "-fsanitize=address,undefined", "-I", loader, Path(__file__).parent / "efi_reserve_driver.c",
                            loader / "efi_reserve.c", loader / "q8b_layout.c", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        source = (loader / "efi_loader.c").read_text()
        order = [source.index(s) for s in ('out("[Q8B] G5 PASS managed range ")', "MQ8B_AUDIO_BUF_BYTES,",
                                           "MQ8B_WIFI_DMA_BYTES,")]
        self.assertEqual(order, sorted(order))

    def test_eth_functions_reach_their_fixups(self) -> None:
        """G10 Ethernet: each TC956x function's BARs go to its own four fixup kinds; a function UEFI did not
        enumerate gives zeros (the kext then creates no instance for it)."""
        got = self.run_harness("eth", "0x1000", "0x100", "0x40000000", "0x80000", "none")
        self.assertEqual([int(v, 16) for v in got.split()], [0x1000, 0x100, 0x40000000, 0x80000, 0, 0, 0, 0])
        got = self.run_harness("eth", "none", "0x2000", "0x200", "0x50000000", "0x80000")
        self.assertEqual([int(v, 16) for v in got.split()], [0, 0, 0, 0, 0x2000, 0x200, 0x50000000, 0x80000])


def fdt_blob(root: tuple) -> bytes:
    """Flattened device tree from (name, [(prop, bytes)], [children]) tuples."""
    strings, struct_block = bytearray(), bytearray()

    def name_off(name: str) -> int:
        key = name.encode() + b"\0"
        at = strings.find(key)
        if at < 0:
            at = len(strings)
            strings.extend(key)
        return at

    def emit(node: tuple) -> None:
        name, props, children = node
        struct_block.extend(struct.pack(">I", 1) + name.encode() + b"\0")
        struct_block.extend(bytes(-len(struct_block) % 4))
        for prop, value in props:
            struct_block.extend(struct.pack(">III", 3, len(value), name_off(prop)) + value)
            struct_block.extend(bytes(-len(struct_block) % 4))
        for child in children:
            emit(child)
        struct_block.extend(struct.pack(">I", 2))

    emit(root)
    struct_block.extend(struct.pack(">I", 9))
    rsv = 40
    so = rsv + 16
    st = so + len(struct_block)
    total = st + len(strings)
    header = struct.pack(">10I", 0xD00DFEED, total, so, st, rsv, 17, 16, 0, len(strings), len(struct_block))
    return header + bytes(16) + bytes(struct_block) + bytes(strings)


def cells(*values: int) -> bytes:
    return struct.pack(f">{len(values)}I", *values)


class TestRootCompatible(HarnessTestCase):
    """mq8b_fdt_root_compatible: the loader leaves Gunyah itself (SMC 0x02000121) only on an SC8280XP firmware DTB."""

    def has(self, root: tuple | None, compat: str = "qcom,sc8280xp", blob: bytes | None = None) -> str:
        path = self.tmp / "root.dtb"
        path.write_bytes(fdt_blob(root) if blob is None else blob)
        return self.run_harness("rootcompat", str(path), compat)

    def test_root_compatible(self) -> None:
        q8b = ("", [("model", b"Radxa Dragon Q8B\0"), ("compatible", b"radxa,dragon-q8b\0qcom,sc8280xp\0")],
               [("cpus", [], [])])
        self.assertEqual(self.has(q8b), "yes")
        self.assertEqual(self.has(("", [("compatible", b"linux,dummy-virt\0")], [])), "no")
        child_only = ("", [("compatible", b"radxa,other\0")], [("soc", [("compatible", b"qcom,sc8280xp\0")], [])])
        self.assertEqual(self.has(child_only), "no")
        self.assertEqual(self.has(None, blob=b"\0" * 64), "no")
        self.assertEqual(self.has(q8b, compat="qcom,sc8280"), "no")  # whole strings only


class TestReservedMemory(HarnessTestCase):
    """The managed range never overlaps the firmware DTB's /reserved-memory (DSP firmware qebspil starts lives
    there): mq8b_fdt_reserved_memory lists the regions, mq8b_subtract_regions cuts them out page-aligned."""

    def reserved(self, root: tuple, blob: bytes | None = None) -> str:
        path = self.tmp / "rsv.dtb"
        path.write_bytes(fdt_blob(root) if blob is None else blob)
        return self.run_harness("reserved", str(path))

    @staticmethod
    def board(children: list) -> tuple:
        rsv = ("reserved-memory", [("#address-cells", cells(2)), ("#size-cells", cells(2)), ("ranges", b"")],
               children)
        return ("", [("#address-cells", cells(2)), ("#size-cells", cells(2))], [("cpus", [], []), rsv])

    def test_lists_every_reg_entry(self) -> None:
        adsp = ("memory@86c00000", [("no-map", b""), ("reg", cells(0, 0x86C00000, 0, 0x2000000))], [])
        two = ("memory@90000000", [("reg", cells(0, 0x90000000, 0, 0x1000, 0, 0x90100000, 0, 0x2000))], [])
        cma = ("linux,cma", [("size", cells(0, 0x8000000)), ("reusable", b"")], [])  # dynamic: no reg
        self.assertEqual(self.reserved(self.board([adsp, two, cma])),
                         "0x86c00000+0x2000000 0x90000000+0x1000 0x90100000+0x2000")

    def test_no_reserved_memory_node_is_empty(self) -> None:
        qemu = ("", [("#address-cells", cells(2))], [("memory@40000000", [("reg", cells(0, 0x40000000, 1, 0))],
                                                       [])])
        self.assertEqual(self.reserved(qemu), "")

    def test_cell_counts_come_from_the_reserved_memory_node(self) -> None:
        rsv = ("reserved-memory", [("#address-cells", cells(1)), ("#size-cells", cells(1)), ("ranges", b"")],
               [("fw@80000000", [("reg", cells(0x80000000, 0x100000))], [])])
        self.assertEqual(self.reserved(("", [], [rsv])), "0x80000000+0x100000")

    def test_rejections(self) -> None:
        many = [(f"m@{i:x}", [("reg", cells(0, i << 20, 0, 0x1000))], []) for i in range(1, 70)]
        cases = {
            "not an FDT": self.reserved(("", [], []), blob=b"\0" * 64),
            "too many /reserved-memory regions": self.reserved(self.board(many)),
            "/reserved-memory reg is malformed":
                self.reserved(self.board([("m@1", [("reg", cells(0, 1, 0))], [])])),
        }
        for reason, got in cases.items():
            with self.subTest(reason):
                self.assertEqual(got, f"ERR {reason}")

    def subtract(self, regions: str, holes: str) -> str:
        return self.run_harness("subtract", regions, holes)

    def test_subtract_cuts_holes_out(self) -> None:
        self.assertEqual(self.subtract("0x80000000+0x10000000", "0x84000000+0x1000000"),
                         "0x80000000+0x4000000 0x85000000+0xb000000")
        self.assertEqual(self.subtract("0x80000000+0x100000", "0x7ff00000+0x200000"), "")  # swallowed
        self.assertEqual(self.subtract("0x80000000+0x100000", "0x7ff00000+0x180000"),
                         "0x80080000+0x80000")  # front cut
        self.assertEqual(self.subtract("0x80000000+0x100000", "0x900000000+0x1000"),
                         "0x80000000+0x100000")  # elsewhere
        self.assertEqual(self.subtract("0x80000000+0x100000 0x90000000+0x100000",
                                       "0x80080000+0x1000 0x90000000+0x1000"),
                         "0x80000000+0x80000 0x80081000+0x7f000 0x90001000+0xff000")

    def test_holes_are_widened_to_whole_pages(self) -> None:
        self.assertEqual(self.subtract("0x80000000+0x10000", "0x80001800+0x100"),
                         "0x80000000+0x1000 0x80002000+0xe000")

    def test_subtract_overflow_is_reported(self) -> None:
        holes = " ".join(f"{0x80000000 + i * 0x2000:#x}+0x1000" for i in range(1, 600))
        self.assertEqual(self.subtract("0x80000000+0x10000000", holes), "ERR too many regions")


class TestGicFromFdt(HarnessTestCase):
    """mq8b_fdt_gicv3_dist: the probe's GICv3 distributor lookup (gate G8)."""

    GIC_PROPS = [("compatible", b"qcom,gic\0arm,gic-v3\0"), ("reg", cells(0, 0x17A00000, 0, 0x10000))]

    def gic(self, root: tuple, blob: bytes | None = None) -> str:
        path = self.tmp / "gic.dtb"
        path.write_bytes(fdt_blob(root) if blob is None else blob)
        return self.run_harness("gic", str(path))

    def board(self, ranges: bytes | None = cells(0, 0, 0, 0, 0x10, 0)) -> tuple:
        # the SC8280XP layout: /soc@0 (identity ranges) / interrupt-controller@17a00000 / msi-controller
        its = ("msi-controller@17a40000", [("compatible", b"arm,gic-v3-its\0")], [])
        intc = ("interrupt-controller@17a00000", self.GIC_PROPS, [its])
        props = [("#address-cells", cells(2)), ("#size-cells", cells(2))]
        soc = ("soc@0", props if ranges is None else [("ranges", ranges), *props], [intc])  # no ranges: unmapped
        return ("", [("#address-cells", cells(2)), ("#size-cells", cells(2))], [("cpus", [], []), soc])

    def test_board_and_qemu_layouts(self) -> None:
        self.assertEqual(self.gic(self.board()), "0x17a00000")
        self.assertEqual(self.gic(self.board(ranges=b"")), "0x17a00000")
        qemu = ("", [("#address-cells", cells(2))],
                [("intc@8000000", [("compatible", b"arm,gic-v3\0"), ("reg", cells(0, 0x08000000, 0, 0x10000))],
                  [])])
        self.assertEqual(self.gic(qemu), "0x8000000")

    def test_rejections(self) -> None:
        good = fdt_blob(self.board())
        no_gic = ("", [], [("intc", [("compatible", b"arm,gic-400\0"), ("reg", cells(0, 1, 0, 1))], [])])
        cases = {
            "not an FDT": (None, b"\0" * 64),
            "FDT header out of bounds": (None, good[:-8]),
            "no arm,gic-v3 node": (no_gic, None),
            "GICv3 node sits behind a non-identity ranges": (self.board(ranges=cells(0, 0, 0, 0x100, 0x10, 0)), None),
            "GICv3 node sits behind a non-identity ranges ": (self.board(ranges=None), None),
            "GICv3 node has no usable reg": (("", [], [("gic", [("compatible", b"arm,gic-v3\0")], [])]), None),
        }
        for reason, (root, blob) in cases.items():
            with self.subTest(reason.strip()):
                self.assertEqual(self.gic(root, blob), f"ERR {reason.strip()}")

    def test_redistributor_is_the_second_reg_entry(self) -> None:
        props = [("compatible", b"qcom,gic\0arm,gic-v3\0"),
                 ("reg", cells(0, 0x17A00000, 0, 0x10000, 0, 0x17A60000, 0, 0x100000))]
        intc = ("interrupt-controller@17a00000", props, [])
        soc = ("soc@0", [("ranges", b""), ("#address-cells", cells(2)), ("#size-cells", cells(2))], [intc])
        root = ("", [("#address-cells", cells(2)), ("#size-cells", cells(2))], [soc])
        path = self.tmp / "gicr.dtb"
        path.write_bytes(fdt_blob(root))
        self.assertEqual(self.run_harness("gicr", str(path)), "0x17a60000+0x100000")
        path.write_bytes(fdt_blob(self.board()))  # GICD only
        self.assertEqual(self.run_harness("gicr", str(path)), "ERR GICv3 node has no redistributor reg")

    def test_truncated_structures_are_rejected(self) -> None:
        good = bytearray(fdt_blob(self.board()))
        size_struct = struct.unpack_from(">I", good, 36)[0]
        for cut in range(4, size_struct, 4):
            blob = bytearray(good)
            struct.pack_into(">I", blob, 36, cut)
            with self.subTest(cut=cut):
                self.assertTrue(self.gic(None, bytes(blob)).startswith(("ERR", "0x17a00000")))


class TestBar0Address(HarnessTestCase):
    """G10: GetBarAttributes' AddrRangeMin is cross-checked against the BAR in config space (UEFI 2.7:
    host = device - AddrTranslationOffset), so a firmware that reports the device address cannot hand XNU
    an address in the wrong window."""

    def bar0(self, lo: int, hi: int, range_min: int, xlat: int) -> str:
        return self.run_harness("bar0", hex(lo), hex(hi), hex(range_min), hex(xlat))

    def test_untranslated_64bit_bar(self) -> None:
        self.assertEqual(self.bar0(0x10000004, 0x80, 0x8010000000, 0), "ok 0x8010000000")

    def test_translated_window_conforming_firmware(self) -> None:
        xlat = (0x40000000 - 0x410000000) % 2**64  # fw DTB: PCI 0x40000000 -> CPU 0x4_10000000
        self.assertEqual(self.bar0(0x40100004, 0, 0x410100000, xlat), "ok 0x410100000")

    def test_translated_window_device_address_is_corrected(self) -> None:
        xlat = (0x40000000 - 0x410000000) % 2**64
        self.assertEqual(self.bar0(0x40100004, 0, 0x40100000, xlat), "corrected 0x410100000")

    def test_32bit_bar_ignores_the_next_dword(self) -> None:
        self.assertEqual(self.bar0(0x40100000, 0xDEAD, 0x40100000, 0), "ok 0x40100000")

    def test_disagreeing_or_io_bar_is_refused(self) -> None:
        self.assertEqual(self.bar0(0x40100004, 0, 0x50000000, 0), "mismatch")
        self.assertEqual(self.bar0(0x40100001, 0, 0x40100000, 0), "mismatch")


class TestGpuState(HarnessTestCase):
    """Gate G11: a gpucc GDSC is on when PWR_ON (bit 31) is set (Linux drivers/clk/qcom/gdsc.c)."""

    def test_gdsc_on_bit(self) -> None:
        self.assertEqual(self.run_harness("gdsc", "0x80000000"), "on")
        self.assertEqual(self.run_harness("gdsc", "0x00000001"), "off")
        self.assertEqual(self.run_harness("gdsc", "0xffffffff"), "on")
        self.assertEqual(self.run_harness("gdsc", "0x7fffffff"), "off")


class TestSmmu(HarnessTestCase):
    """Gate G9: the SMMU-500 stream routing and SMMUv3 global state decoders, and the FDT reg lookup."""

    EXIDENABLE, USFCFG, CLIENTPD = 1 << 3, 1 << 10, 1 << 0

    @staticmethod
    def smr(sid: int, mask: int = 0) -> int:
        return 1 << 31 | mask << 16 | sid

    def route(self, scr0: int, sid: int, pairs: list[tuple[int, int]]) -> str:
        return self.run_harness("smmu500", hex(scr0), hex(sid), *(f"{s:#x}:{c:#x}" for s, c in pairs))

    def test_smmu500_bypass_match(self) -> None:
        pairs = [(0, 0), (self.smr(0x800), 0x20005), (0, 0), (self.smr(0x820), 1 << 16)]
        self.assertEqual(self.route(self.USFCFG, 0x820, pairs), "bypass 3")

    def test_smmu500_translate_cb(self) -> None:
        pairs = [(self.smr(0x860), 0x00005)]
        self.assertEqual(self.route(self.USFCFG, 0x860, pairs), "translate 0")

    def test_smmu500_mask_matches(self) -> None:
        self.assertEqual(self.route(0, 0x861, [(self.smr(0x860, mask=0x1), 1 << 16)]), "bypass 0")

    def test_smmu500_unmatched_follows_usfcfg(self) -> None:
        pairs = [(self.smr(0x800), 1 << 16), (0x820, 1 << 16)]  # second SMR has VALID clear
        self.assertEqual(self.route(self.USFCFG, 0x820, pairs), "fault -1")
        self.assertEqual(self.route(0, 0x820, pairs), "bypass -1")

    def test_smmu500_clientpd_bypasses_all(self) -> None:
        pairs = [(self.smr(0x820), 2 << 16)]
        self.assertEqual(self.route(self.CLIENTPD | self.USFCFG, 0x820, pairs), "bypass -1")

    def test_smmu500_double_match_rejected(self) -> None:
        pairs = [(self.smr(0x800, mask=0x7F), 1 << 16), (self.smr(0x820), 0)]
        self.assertEqual(self.route(0, 0x820, pairs), "ERR stream matches more than one SMR")

    def test_smmu500_reserved_type_rejected(self) -> None:
        self.assertEqual(self.route(0, 0x820, [(self.smr(0x820), 3 << 16)]), "ERR S2CR TYPE is reserved")

    def test_smmu500_extended_ids(self) -> None:
        # EXIDENABLE: ID is bits 15:0, MASK 31:16, validity is S2CR.EXIDVALID (bit 10), not SMR bit 31
        exid_valid = 1 << 10
        pairs = [(0x8000_0820, 1 << 16), (0x0000_0820, exid_valid | 2 << 16)]
        self.assertEqual(self.route(self.EXIDENABLE, 0x820, pairs), "fault 1")
        self.assertEqual(self.route(self.EXIDENABLE | self.USFCFG, 0x8820, [(0x8820, exid_valid | 1 << 16)]),
                         "bypass 0")

    def test_gbpa_bypass_write_uses_incoming_attributes(self) -> None:
        # ABORT and UPDATE cleared then UPDATE set; SHCFG=01, MTCFG=0, ALLOCCFG=0 ("use incoming", so a
        # dma-coherent master stays coherent); PRIVCFG, INSTCFG and MemAttr kept as read
        self.assertEqual(self.run_harness("gbpa_write", "0x100000", "0"), "0x80001000")
        self.assertEqual(self.run_harness("gbpa_write", "0x1000", "0"), "0x80001000")
        self.assertEqual(self.run_harness("gbpa_write", "0x3f0f1f", "0"), "0x802f100f")  # non-shareable
        self.assertEqual(self.run_harness("gbpa_write", "0x3f3f15", "0"), "0x802f1005")  # not write-back
        self.assertEqual(self.run_harness("gbpa_write", "0x0", "1"), "0x80101000")

    def test_gbpa_bypass_keeps_a_coherent_override(self) -> None:
        # what the Q8B's BIOS leaves: write-back, outer shareable; without it NVMe DMA missed the CPU caches
        self.assertEqual(self.run_harness("gbpa_write", "0x10201f", "0"), "0x8000201f")
        self.assertEqual(self.run_harness("gbpa_write", "0x10201f", "1"), "0x8010201f")

    def test_gbpa_readback_decides_success(self) -> None:
        # a write-ignored GBPA reads back with ABORT still set: that is a failure, not "bypass"
        self.assertEqual(self.run_harness("gbpa_took", "0x0", "0x100000", "0"), "no")
        self.assertEqual(self.run_harness("gbpa_took", "0x1", "0x1000", "0"), "no")
        self.assertEqual(self.run_harness("gbpa_took", "0x0", "0x1000", "0"), "yes")
        self.assertEqual(self.run_harness("gbpa_took", "0x0", "0x101000", "1"), "yes")
        self.assertEqual(self.run_harness("gbpa_took", "0x0", "0x1000", "1"), "no")

    def test_smmuv3_global(self) -> None:
        self.assertEqual(self.run_harness("smmuv3", "0x1", "0x100000"), "translate")
        self.assertEqual(self.run_harness("smmuv3", "0x0", "0x100000"), "fault")
        self.assertEqual(self.run_harness("smmuv3", "0x0", "0x0"), "bypass")

    def board(self) -> tuple:
        # firmware DTB order: the Adreno SMMU shares apps_smmu's first compatible and comes first
        adreno = ("iommu@3da0000", [("compatible", b"qcom,sc8280xp-smmu-500\0qcom,adreno-smmu\0qcom,smmu-500\0"
                                                   b"arm,mmu-500\0"), ("reg", cells(0, 0x3DA0000, 0, 0x20000))], [])
        v3 = ("iommu@14f80000", [("compatible", b"arm,smmu-v3\0"), ("reg", cells(0, 0x14F80000, 0, 0x80000)),
                                 ("status", b"reserved\0")], [])
        apps = ("iommu@15000000", [("compatible", b"qcom,sc8280xp-smmu-500\0arm,mmu-500\0"),
                                   ("reg", cells(0, 0x15000000, 0, 0x100000))], [])
        props = [("#address-cells", cells(2)), ("#size-cells", cells(2))]
        soc = ("soc@0", [("ranges", b""), *props], [adreno, v3, apps])
        return ("", props, [soc])

    def find(self, *args: str) -> str:
        path = self.tmp / "smmu.dtb"
        path.write_bytes(fdt_blob(self.board()))
        return self.run_harness("findreg", str(path), *args)

    def test_find_reg_by_compatible(self) -> None:
        self.assertEqual(self.find("qcom,sc8280xp-smmu-500", "qcom,adreno-smmu"), "0x15000000")
        self.assertEqual(self.find("qcom,sc8280xp-smmu-500"), "0x3da0000")
        self.assertEqual(self.find("arm,smmu-v3"), "0x14f80000")
        self.assertEqual(self.find("qcom,sc8280xp-gpucc"), "ERR no node with that compatible")


class TestFramebufferCheck(HarnessTestCase):
    """mq8b_fb_usable: which GOP framebuffers the loader hands to the EL2 stub's screen console."""

    GOOD = dict(base=0x8C600000, size=1920 * 1080 * 4, stride=1920 * 4, width=1920, height=1080, depth=32,
                phys=0x90000000, mem=0xBC000000, stub=0x2000000, stub_bytes=0x10000)

    def fb(self, **changes: int) -> str:
        v = {**self.GOOD, **changes}
        return self.run_harness("fb", *(hex(v[k]) for k in ("base", "size", "stride", "width", "height", "depth",
                                                             "phys", "mem", "stub", "stub_bytes")))

    def test_accepts_a_separate_32bpp_framebuffer(self) -> None:
        self.assertEqual(self.fb(), "OK")
        self.assertEqual(self.fb(base=0x90000000 + 0xBC000000), "OK")  # directly after the managed range

    def test_rejections(self) -> None:
        cases = {
            "no framebuffer": dict(base=0),
            "not 32 bpp": dict(depth=0),
            "bad geometry": dict(stride=1919 * 4),
            "geometry exceeds the framebuffer size": dict(size=1920 * 1079 * 4),
            "bad base or size": dict(base=2**64 - 0x1000),
            "overlaps the managed range": dict(base=0x90000000 + 0xBC000000 - 4),
            "overlaps the EL2 stub": dict(base=0x2000000 + 0x10000 - 4, size=0x1000, stride=16, width=4, height=1),
        }
        for reason, change in cases.items():
            with self.subTest(reason):
                self.assertEqual(self.fb(**change), f"ERR {reason}")


class TestFramebufferForMacos(HarnessTestCase):
    """mq8b_fb_for_macos: the kext and WindowServer write BGRA, so only a BGRX GOP becomes the macOS display.
    An RGBX one would show red and blue swapped; it stays the stub's (grey) screen console only."""

    def test_only_bgrx_reaches_macos(self) -> None:
        self.assertEqual(self.run_harness("fbmacos", "1"), "yes")  # PixelBlueGreenRedReserved8BitPerColor
        for fmt in ("0", "2", "3"):  # RGBX, bit mask, BLT only
            with self.subTest(fmt):
                self.assertEqual(self.run_harness("fbmacos", fmt), "no")

    def test_loader_keeps_rgbx_from_the_device_tree(self) -> None:
        src = (REPO_ROOT / "malum-xlate/q8b/efi_loader.c").read_text()
        self.assertIn("mq8b_fb_for_macos(fb.pixel_format)", src)


class TestValidate(HarnessTestCase):
    def test_packed_bundle_is_accepted(self) -> None:
        self.assertEqual(self.validate(sample_bundle()), "OK")

    def mutate_header(self, blob: bytes, fmt_index: int, value: int) -> bytes:
        fields = list(struct.unpack_from(qb.HEADER_FMT, blob))
        fields[fmt_index] = value
        return struct.pack(qb.HEADER_FMT, *fields) + blob[struct.calcsize(qb.HEADER_FMT):]

    def segment_field(self, blob: bytes, index: int, field: int, value: int) -> bytes:
        off = struct.calcsize(qb.HEADER_FMT) + index * struct.calcsize(qb.SEGMENT_FMT)
        fields = list(struct.unpack_from(qb.SEGMENT_FMT, blob, off))
        fields[field] = value
        b = bytearray(blob)
        struct.pack_into(qb.SEGMENT_FMT, b, off, *fields)
        return bytes(b)

    def test_header_violations(self) -> None:
        good = sample_bundle()
        cases = {
            "bad bundle magic": (0, 0x12345678),
            "unsupported bundle version": (1, qb.ABI_VERSION + 1),
            "unexpected bundle header size": (2, 80),
            "bad segment count": (3, 0),
            "too many fixups": (4, 5000),
            "unknown console kind": (5, 3),
            "phys_align is not a power of two >= 16 KiB": (8, 0x3000000),
            "mem_size is not a nonzero multiple of 16 KiB": (9, 0x10001000),
            "kernel entry is not inside managed segment data": (10, 0x2),
            "boot_args is not inside a managed segment": (11, 0x8000000),
        }
        for reason, (idx, value) in cases.items():
            with self.subTest(reason):
                self.assertEqual(self.validate(self.mutate_header(good, idx, value)), f"ERR {reason}")

    def test_watchdog_fields(self) -> None:
        good = sample_bundle()
        self.assertEqual(self.validate(self.mutate_header(self.mutate_header(good, 12, 1), 14, 0x17C10000)), "OK")
        self.assertEqual(self.validate(self.mutate_header(good, 13, 8)), "OK")
        cases = {
            "unknown watchdog mode": [(12, 3)],
            "unsupported MPIDR affinity shift": [(13, 1)],
            "watchdog base does not match its mode": [(12, 1)],
            "watchdog base does not match its mode ": [(14, 0x17C10000)],
            "watchdog base does not match its mode  ": [(12, 2), (14, 0x17C10004)],
        }
        for reason, changes in cases.items():
            with self.subTest(reason):
                blob = good
                for idx, value in changes:
                    blob = self.mutate_header(blob, idx, value)
                self.assertEqual(self.validate(blob), f"ERR {reason.strip()}")

    def test_parse_watchdog(self) -> None:
        self.assertEqual(qb.parse_watchdog("none"), (0, 0))
        self.assertEqual(qb.parse_watchdog("report:0x17c10000"), (1, 0x17C10000))
        self.assertEqual(qb.parse_watchdog("disable:0x17c10000"), (2, 0x17C10000))
        for bad in ("report", "disable:0x17c10004", "none:0x17c10000", "pet:0x17c10000"):
            with self.subTest(bad), self.assertRaises(ValueError):
                qb.parse_watchdog(bad)

    def test_gic_relay_fields(self) -> None:
        good = sample_bundle()
        board = [(15, 0x17A60000), (16, 0x100000)]
        for mode in (1, 2):
            blob = good
            for idx, value in [*board, (17, mode)]:
                blob = self.mutate_header(blob, idx, value)
            self.assertEqual(self.validate(blob), "OK")
        cases = {
            "unknown GIC relay mode": [*board, (17, 3)],
            "GIC redistributor region does not match the relay mode": [(17, 1)],
            "GIC redistributor region does not match the relay mode ": board,
            "GIC redistributor region does not match the relay mode  ": [(15, 0x17A68000), (16, 0x100000), (17, 1)],
            "GIC redistributor region does not match the relay mode   ": [(15, 0x17A60000), (16, 0x10000), (17, 1)],
            "GIC redistributor region does not match the relay mode    ": [(15, 0x17A60000), (17, 2)],
            "GIC redistributor region does not match the relay mode     ":
                [(15, 0xFFFFFFFFFFFF0000), (16, 0x20000), (17, 2)],
        }
        for reason, changes in cases.items():
            with self.subTest(reason):
                blob = good
                for idx, value in changes:
                    blob = self.mutate_header(blob, idx, value)
                self.assertEqual(self.validate(blob), f"ERR {reason.strip()}")

    def test_pcie_smmu_fields(self) -> None:
        good = sample_bundle()
        for mode in (1, 2):
            self.assertEqual(self.validate(self.mutate_header(self.mutate_header(good, 18, mode), 19, 0x14F80000)), "OK")
        cases = {
            "unknown PCIe SMMU mode": [(18, 3), (19, 0x14F80000)],
            "PCIe SMMU base does not match its mode": [(18, 2)],
            "PCIe SMMU base does not match its mode ": [(18, 1)],
            "PCIe SMMU base does not match its mode  ": [(19, 0x14F80000)],
            "PCIe SMMU base does not match its mode   ": [(18, 2), (19, 0x14F88000)],
        }
        for reason, changes in cases.items():
            with self.subTest(reason):
                blob = good
                for idx, value in changes:
                    blob = self.mutate_header(blob, idx, value)
                self.assertEqual(self.validate(blob), f"ERR {reason.strip()}")

    def test_parse_pcie_smmu(self) -> None:
        self.assertEqual(qb.parse_pcie_smmu("none"), (0, 0))
        self.assertEqual(qb.parse_pcie_smmu("leave:0x14f80000"), (1, 0x14F80000))
        self.assertEqual(qb.parse_pcie_smmu("bypass:0x14f80000"), (2, 0x14F80000))
        for bad in ("bypass", "leave", "none:0x14f80000", "bypass:0x14f88000", "abort:0x14f80000", "bypass:x"):
            with self.subTest(bad), self.assertRaises(ValueError):
                qb.parse_pcie_smmu(bad)

    def test_parse_gic_relay(self) -> None:
        self.assertEqual(qb.parse_gic_relay("off"), (0, 0, 0))
        self.assertEqual(qb.parse_gic_relay("auto:0x17a60000:0x100000"), (1, 0x17A60000, 0x100000))
        self.assertEqual(qb.parse_gic_relay("force:0x080a0000:0xe20000"), (2, 0x080A0000, 0xE20000))
        for bad in ("auto", "on:0x17a60000:0x100000", "off:0x17a60000:0x100000", "auto:0x17a68000:0x100000",
                    "force:0x17a60000:0x10000", "auto:0x17a60000", "auto:x:y", "force:0x17a60000:0x20000000"):
            with self.subTest(bad), self.assertRaises(ValueError):
                qb.parse_gic_relay(bad)

    def test_console_without_base(self) -> None:
        good = sample_bundle()
        self.assertEqual(self.validate(self.mutate_header(good, 6, 0)), "ERR console has no base address")

    def test_segment_violations(self) -> None:
        good = sample_bundle()
        cases = [
            ((0, 0, 2), "ERR bundle has no EL2 stub segment"),
            ((1, 0, 1), "ERR more than one EL2 stub segment"),
            ((1, 0, 9), "ERR unknown segment kind"),
            ((1, 1, 1), "ERR segment reserved field is not zero"),
            ((1, 2, len(good)), "ERR segment data lies outside the bundle"),
            ((1, 4, 0x10), "ERR segment mem_size is smaller than file_size"),
            ((1, 5, 0x100800), "ERR managed segment is not 4 KiB aligned"),
            ((1, 5, 0x10000000 - 0x1000), "ERR managed segment extends past mem_size"),
            ((2, 5, 0x100000), "ERR managed segments overlap"),
            ((0, 5, 0x1000), "ERR EL2 stub segment has a load_offset"),
        ]
        for (index, field, value), want in cases:
            with self.subTest(want):
                self.assertEqual(self.validate(self.segment_field(good, index, field, value)), want)

    def test_fixup_violations(self) -> None:
        good = bytearray(sample_bundle())
        off = struct.calcsize(qb.HEADER_FMT) + 3 * struct.calcsize(qb.SEGMENT_FMT)
        orig = struct.unpack_from(qb.FIXUP_FMT, good, off)
        cases = [
            ((0, qb.FIX_WIFI_DMA + 1), "ERR unknown fixup kind"),
            ((1, 3), "ERR fixup names a missing segment"),
            ((2, 3), "ERR fixup width is not 4 or 8"),
            ((3, 1), "ERR fixup reserved field is not zero"),
            ((4, qb.BOOT_ARGS_SIZE - 4), "ERR fixup lies outside its segment"),
            ((4, 2**64 - 4), "ERR fixup lies outside its segment"),
        ]
        for (field, value), want in cases:
            with self.subTest(want):
                b = bytearray(good)
                fields = list(orig)
                fields[field] = value
                struct.pack_into(qb.FIXUP_FMT, b, off, *fields)
                self.assertEqual(self.validate(bytes(b)), want)

    def test_truncation_is_rejected(self) -> None:
        # Every length through the tables and the first data bytes, then a stride over the rest.
        good = sample_bundle()
        dense = struct.calcsize(qb.HEADER_FMT) + 3 * struct.calcsize(qb.SEGMENT_FMT) + 8 * 24 + 64
        for n in [*range(dense), *range(dense, len(good), 61), len(good) - 1]:
            with self.subTest(length=n):
                self.assertTrue(self.validate(good[:n]).startswith("ERR"))

    def test_random_corruption_never_crashes(self) -> None:
        # The harness is built with ASan/UBSan when the compiler supports it; any out-of-bounds read
        # or overflow aborts it and fails run_harness.
        good = sample_bundle()
        rng = random.Random(0x51384)
        tables = struct.calcsize(qb.HEADER_FMT) + 3 * struct.calcsize(qb.SEGMENT_FMT) + 8 * 24
        for _ in range(300):
            b = bytearray(good)
            for _ in range(rng.randint(1, 8)):
                b[rng.randrange(tables)] = rng.randrange(256)
            self.assertRegex(self.validate(bytes(b)), r"^(OK|ERR .+)$")


class TestPlace(HarnessTestCase):
    MB = 1 << 20

    def place(self, mem: int, align: int, virt: int, *regions: tuple[int, int]) -> str:
        return self.run_harness("place", hex(mem), hex(align), hex(virt), *(f"{s:#x}:{z:#x}" for s, z in regions))

    def test_congruent_to_virt_base(self) -> None:
        got = int(self.place(0x10000000, 32 * self.MB, qb.DEFAULT_VIRT_BASE, (0x80001000, 0x40000000)), 16)
        self.assertEqual((got - qb.DEFAULT_VIRT_BASE) % (32 * self.MB), 0)
        self.assertGreaterEqual(got, 0x80001000)
        self.assertLess(got - 0x80001000, 32 * self.MB)

    def test_lowest_fitting_region_wins(self) -> None:
        got = self.place(0x4000000, 32 * self.MB, 0, (0x200000000, 0x10000000), (0x90000000, 0x2000000),
                         (0xA0000000, 0x8000000))
        self.assertEqual(got, "0xa0000000")

    def test_adjacent_regions_are_merged(self) -> None:
        self.assertEqual(self.place(0x8000000, 32 * self.MB, 0, (0xA4000000, 0x4000000), (0xA0000000, 0x4000000)),
                         "0xa0000000")

    def test_no_fit(self) -> None:
        self.assertEqual(self.place(0x8000000, 32 * self.MB, 0, (0xA0000000, 0x7FFF000)), "NONE")
        self.assertEqual(self.place(0x8000000, 32 * self.MB, 0x1000000, (0xA0000000, 0x8000000)), "NONE")

    def test_regions_near_the_top_of_the_address_space(self) -> None:
        self.assertEqual(self.place(0x4000000, 32 * self.MB, 0, (2**64 - 0x2000000, 0x2000000 - 1)), "NONE")
        self.assertEqual(self.place(0x4000000, 32 * self.MB, 0, (2**64 - 0x1000, 0x2000)), "NONE")


class TestFixups(HarnessTestCase):
    def apply(self, blob: bytes, phys: int, fb_base: int = 0xE0000000) -> list[bytes]:
        p = self.tmp / "f.bin"
        p.write_bytes(blob)
        out = self.run_harness("fixup", str(p), hex(phys), "19200000", hex(fb_base), "0x7e9000", "7680",
                               "1920", "1080", "32")
        self.assertFalse(out.startswith("ERR"), out)
        return [bytes.fromhex(line) for line in out.splitlines()]

    def test_boot_args_fields(self) -> None:
        blob = sample_bundle()
        phys = 0x8E000000 + ((qb.DEFAULT_VIRT_BASE - 0x8E000000) % (32 << 20))
        ba = self.apply(blob, phys)[2]
        physbase, memsize, top = struct.unpack_from("<QQQ", ba, 16)
        self.assertEqual(struct.unpack_from("<HH", ba, 0), (2, 2))
        self.assertEqual(struct.unpack_from("<Q", ba, 8)[0], qb.DEFAULT_VIRT_BASE)
        self.assertEqual((physbase, memsize), (phys, 0x10000000))
        hdr = struct.unpack_from(qb.HEADER_FMT, blob)
        self.assertGreater(top, phys + hdr[11])
        self.assertEqual((top - phys) % 0x400000, 0)
        self.assertEqual(struct.unpack_from("<6Q", ba, 40), (0xE0000000, 1, 7680, 1920, 1080, 32))
        self.assertEqual(ba[0x6C:0x6F], b"-v\0")

    def test_without_gop_display_is_off(self) -> None:
        ba = self.apply(sample_bundle(), 0x90000000, fb_base=0)[2]
        self.assertEqual(struct.unpack_from("<2Q", ba, 40), (0, 0))

    def test_audio_buffer_is_below_4_gib(self) -> None:
        """The highest free page of XNU's size under the limit; XNU's own memory starts above it on the board."""
        def below(regions: str, size: str = "0x4000", limit: str = "0x100000000") -> str:
            return self.run_harness("below", regions, size, "0x4000", limit)
        self.assertEqual(below("0x140f04000+0x280000000"), "0")
        self.assertEqual(below("0x90000000+0x1000000 0xf0000000+0x43a000 0x140f04000+0x280000000"), "0xf0434000")
        self.assertEqual(below("0xf0000000+0x43a000 0x90000000+0x1000000"), "0xf0434000")
        self.assertEqual(below("0xc0000000+0x100000000"), "0xffffc000")  # reaches past the limit
        self.assertEqual(below("0x90001000+0x5000"), "0")  # no aligned page fits
        self.assertEqual(below("0x90001000+0x7000"), "0x90004000")
        self.assertEqual(below("0x90000000+0x4000", "0x8000"), "0")

    def test_four_byte_overflow_is_reported(self) -> None:
        b = bytearray(sample_bundle())
        off = struct.calcsize(qb.HEADER_FMT) + 3 * struct.calcsize(qb.SEGMENT_FMT)
        fields = list(struct.unpack_from(qb.FIXUP_FMT, b, off))
        fields[2] = 4  # physBase as a 4-byte field
        struct.pack_into(qb.FIXUP_FMT, b, off, *fields)
        p = self.tmp / "o.bin"
        p.write_bytes(bytes(b))
        out = self.run_harness("fixup", str(p), "0x880000000", "0", "0", "0", "0", "0", "0", "0")
        self.assertEqual(out, "ERR fixup value does not fit in 4 bytes")


class TestUsbGadget(HarnessTestCase):
    """USB gadget: the apps_smmu route of the chosen controller's stream, the stub's bypass S2CR, and the
    DT's dma flag (docs/superpowers/specs/2026-12-18-q8b-usb-ncm-design.md, Bring-up and loader)."""

    EXIDENABLE, USFCFG, CLIENTPD = 1 << 3, 1 << 10, 1 << 0

    def test_s2cr_bypass_for_sid(self) -> None:
        self.assertEqual(self.run_harness("s2cr_bypass", "0x3"), "0x10003 changed")  # translate, cb 3
        self.assertEqual(self.run_harness("s2cr_bypass", "0x20000"), "0x10000 changed")  # fault
        self.assertEqual(self.run_harness("s2cr_bypass", "0x10005"), "0x10005 already")
        self.assertEqual(self.run_harness("s2cr_bypass", "0x403"), "0x10403 changed")  # EXIDVALID kept

    def plan(self, scr0: int, pairs: list[tuple[int, int]], sid: int = 0x820) -> str:
        """The EL2 stub's route for the gadget's stream, read from a GR0 register image (sCR0, sIDR0.NUMSMRG,
        SMRs at 0x800, S2CRs at 0xc00) as the stub reads it after ExitBootServices."""
        return self.run_harness("usbroute", hex(scr0), hex(sid), *(f"{s:#x}:{c:#x}" for s, c in pairs))

    def test_usb_dma_plan(self) -> None:
        smr = 1 << 31 | 0x820
        self.assertEqual(self.plan(self.USFCFG, [(0, 0), (smr, 0x3)]), "switch 1")
        self.assertEqual(self.plan(self.USFCFG, [(smr, 2 << 16)]), "switch 0")
        self.assertEqual(self.plan(self.USFCFG, [(smr, 1 << 16)]), "ready")
        self.assertEqual(self.plan(0, []), "ready")
        self.assertEqual(self.plan(self.CLIENTPD | self.USFCFG, [(smr, 2 << 16)]), "ready")
        self.assertEqual(self.plan(self.USFCFG, []), "off unmatched")
        self.assertEqual(self.plan(0, [(1 << 31 | 0x800 | 0x7F << 16, 0), (smr, 0)]), "off multiple")
        self.assertEqual(self.plan(0, [(smr, 3 << 16)]), "off reserved")

    def test_usb_route_agrees_with_the_g9_report(self) -> None:
        """One matching rule for the loader's G9 report and the stub's route."""
        smr = 1 << 31 | 0x820
        cases = [(self.USFCFG, [(0, 0), (smr, 0x3)]), (self.USFCFG, [(smr, 1 << 16)]), (0, []),
                 (self.EXIDENABLE, [(0x820, 1 << 10 | 2 << 16)]), (self.EXIDENABLE, [(0x820, 2 << 16)])]
        for scr0, pairs in cases:
            with self.subTest(scr0=scr0, pairs=pairs):
                g9 = self.run_harness("smmu500", hex(scr0), "0x820", *(f"{s:#x}:{c:#x}" for s, c in pairs))
                kind, index = g9.split()
                want = "ready" if kind == "bypass" else f"switch {index}" if int(index) >= 0 else "off unmatched"
                self.assertEqual(self.plan(scr0, pairs), want)

    def test_el1_before_exit_boot_services_does_not_stop_the_boot(self) -> None:
        """Radxa's firmware runs UEFI at EL1 under Gunyah and hands over EL2 at ExitBootServices."""
        self.assertEqual(self.run_harness("elgate", "2"), "boot")
        self.assertEqual(self.run_harness("elgate", "1"), "boot")
        self.assertEqual(self.run_harness("elgate", "0"), "stop")
        self.assertEqual(self.run_harness("elgate", "3"), "stop")

    def test_dwc3_decoders(self) -> None:
        # GCTL.PRTCAPDIR bits 13:12 (1 host, 2 device, 3 OTG); DSTS.CONNECTSPD bits 2:0 (Linux dwc3 core.h)
        self.assertEqual(self.run_harness("dwc3", "0x2000", "0x0"), "device hs")
        self.assertEqual(self.run_harness("dwc3", "0x1000", "0x4"), "host ss")
        self.assertEqual(self.run_harness("dwc3", "0x3000", "0x1"), "otg fs")
        self.assertEqual(self.run_harness("dwc3", "0x0", "0x5"), "unset ssp")
        self.assertEqual(self.run_harness("dwc3", "0x2000", "0x2"), "device speed2")

    def test_usb_sid_must_fit_16_bits(self) -> None:
        b = bytearray(sample_bundle())
        struct.pack_into("<I", b, 120, 0x10000)
        p = self.tmp / "usbsid.bin"
        p.write_bytes(bytes(b))
        self.assertEqual(self.run_harness("validate", str(p)), "ERR USB gadget stream ID is not a 16-bit SID")

    def test_usb_gadget_default_none(self) -> None:
        self.assertIsNone(qb.parse_usb_gadget("none"))
        self.assertEqual(qb.parse_usb_gadget("usb0"), qb.UsbGadget(0xA600000, 0xA6F8800, 0x820))
        self.assertEqual(qb.parse_usb_gadget("usb1"), qb.UsbGadget(0xA800000, 0xA8F8800, 0x860))
        for bad in ("usb2", "", "usb"):
            with self.subTest(bad), self.assertRaises(ValueError):
                qb.parse_usb_gadget(bad)
        hdr = struct.unpack_from(qb.HEADER_FMT, sample_bundle())
        self.assertEqual(hdr[-2:], (0, 0))
        hdr = struct.unpack_from(qb.HEADER_FMT, sample_bundle(usb_gadget=qb.parse_usb_gadget("usb0")))
        self.assertEqual(hdr[-2:], (0x820, 0))


class TestPacker(unittest.TestCase):
    def test_elf_extent_includes_bss(self) -> None:
        elf = minimal_elf([(0x40080000, 0x1E1C, 0x1E1C), (0x40081E40, 0, 0x20160)])
        self.assertEqual(qb.elf_load_extent(elf), (0x1E1C, 0x21FA0))

    def test_el2_binary_must_match_elf(self) -> None:
        with self.assertRaises(ValueError):
            sample_bundle(el2_bin=b"\xaa" * 0x30)

    def test_cmdline_limit(self) -> None:
        with self.assertRaises(ValueError):
            sample_bundle(cmdline="x" * 1024)
        sample_bundle(cmdline="x" * 1023)

    def test_entry_offset_checks(self) -> None:
        for bad in (2, 256, -4):
            with self.subTest(bad), self.assertRaises(ValueError):
                sample_bundle(entry_offset=bad)

    def test_console_specs(self) -> None:
        self.assertEqual(qb.parse_console("geni:0x884000"), (2, 0x884000))
        self.assertEqual(qb.parse_console("none"), (0, 0))
        for bad in ("geni", "uart:0x1", "pl011:"):
            with self.subTest(bad), self.assertRaises(ValueError):
                qb.parse_console(bad)

    def test_kernel_too_large_for_mem_size(self) -> None:
        with self.assertRaises(ValueError):
            sample_bundle(kernel=b"\0" * 0x400000, mem_size=0x400000)


@unittest.skipUnless(os.environ.get("MALUM_Q8B_QEMU") == "1", "set MALUM_Q8B_QEMU=1 to run the QEMU smoke test")
class TestQemuSmoke(unittest.TestCase):
    def test_smoke(self) -> None:
        r = subprocess.run([sys.executable, str(Q8B_DIR / "qemu_smoke.py")], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()



class TestGicrCovers(HarnessTestCase):
    """mq8b_gicr_covers: the bundle's redistributor range (the stub's GIC relay writes there) must lie inside the one
    the firmware describes, or the relay pokes memory that is not the GIC."""

    def covers(self, fw: tuple[int, int], bundle: tuple[int, int]) -> str:
        return self.run_harness("gicrcover", *(hex(v) for v in (*fw, *bundle)))

    def test_q8b_values_match(self) -> None:
        self.assertEqual(self.covers((0x17A60000, 0x100000), (0x17A60000, 0x100000)), "OK")
        self.assertEqual(self.covers((0x17A60000, 0x100000), (0x17A60000, 0x20000)), "OK")

    def test_mismatches(self) -> None:
        msg = "ERR the bundle's GICR range is not inside the firmware's"
        self.assertEqual(self.covers((0x17A60000, 0x100000), (0x17A80000, 0x100000)), msg)
        self.assertEqual(self.covers((0x17A60000, 0x100000), (0x17A40000, 0x20000)), msg)
        self.assertEqual(self.covers((0xFFFFFFFFFFFF0000, 0x10000), (0xFFFFFFFFFFFF0000, 0x20000)), msg)
        self.assertEqual(self.covers((0x17A60000, 0), (0x17A60000, 0)), "ERR empty GICR range")
