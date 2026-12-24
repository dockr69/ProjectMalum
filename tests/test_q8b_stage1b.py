#!/usr/bin/env python3
"""Deterministic tests for the Q8B Stage 1b host code: q8b_dt.py (DeviceTree + fixups), q8b_kernel.py
(serial relay and PAuth-off patches) and the TrustCache / console page / DeviceTree layout in q8b_bundle.build.

The real-kernel QEMU run is malum-xlate/q8b/qemu_xnu.py; it needs the extracted 26B131 inputs.
"""
from __future__ import annotations

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parent.parent
Q8B_DIR = REPO_ROOT / "malum-xlate" / "q8b"
sys.path.insert(0, str(REPO_ROOT / "malum-xlate"))
sys.path.insert(0, str(Q8B_DIR))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import appledt  # noqa: E402
import q8b_bundle as qb  # noqa: E402
import q8b_dt  # noqa: E402
import q8b_kernel as qk  # noqa: E402
from test_q8b_loader import HarnessTestCase, minimal_elf  # noqa: E402

PHYS = 0x8E104000
TIMEBASE = 19_200_000
NVME_BAR0, NVME_SIZE = 0x8000000000, 0x4000  # a 64-bit BAR above 4 GiB


def prop(name: str, value: bytes) -> bytes:
    return name.encode().ljust(32, b"\0") + struct.pack("<I", len(value)) + value + bytes(-len(value) & 3)


def node(name: str, props: list[bytes] = (), kids: list[bytes] = ()) -> bytes:
    allp = [prop("name", name.encode() + b"\0"), *props]
    return struct.pack("<2I", len(allp), len(kids)) + b"".join(allp) + b"".join(kids)


def stock_dt(extra_chosen: list[bytes] = ()) -> bytes:
    """The subset of DeviceTree.vma2macosap that build_dt edits, plus nodes it must drop."""
    cpus = [node(f"cpu{i}", [prop("reg", struct.pack("<I", i)),
                             prop("timebase-frequency", struct.pack("<Q", 24_000_000))]) for i in range(10)]
    arm_io = node("arm-io", [prop("ranges", bytes(24))], [
        node("uart0", [prop("reg", bytes(16)), prop("compatible", b"arm,pl011\0")]),
        node("gic", [prop("reg", bytes(48))]),
        node("pl031-rtc", [prop("reg", bytes(16))]),
        node("pcie"), node("gfx"), node("aes")])
    return node("device-tree", [prop("clock-frequency", bytes(4))], [
        node("chosen", list(extra_chosen), [node("memory-map")]),
        node("memory", [prop("reg", bytes(16))]),
        node("product", [prop("product-name", b"VirtualMac2,1\0")]),
        node("defaults", [prop("has-xart", bytes(4))]),
        node("cpus", [], cpus), arm_io, node("port-virtual-1")])


# a GOP mode whose stride is wider than width * 4, as real firmware reports (display/GPU plan, Review Focus 2)
FB = {qb.FIX_FB_BASE: 0x8C600000, qb.FIX_FB_SIZE: 7680 * 1200, qb.FIX_FB_STRIDE: 7680, qb.FIX_FB_WIDTH: 1800,
      qb.FIX_FB_HEIGHT: 1200, qb.FIX_FB_DEPTH: 32, qb.FIX_FB_PRESENT: 1}


# G10 Ethernet: BAR0, BAR0 size, BAR4, BAR4 size of TC956x function 0, then function 1 (fixup kinds 13..20)
ETH = (0x40100000, 0x10000, 0x40200000, 0x80000, 0x40300000, 0x10000, 0x40400000, 0x80000)

# G10 Wi-Fi: the MT7925's BAR0 and its size (fixup kinds 23, 24), and its DMA pool (25)
WIFI = (0x420000000, 0x200000)
WIFI_DMA = 0xC8600000


def apply(blob: bytes, fixups: list[tuple[int, int, int, int]]) -> appledt.DeviceTree:
    out = bytearray(blob)
    for kind, width, off, addend in fixups:
        value = {qb.FIX_PHYS: PHYS + addend, qb.FIX_TIMEBASE: TIMEBASE, qb.FIX_NVME_BAR0: NVME_BAR0,
                 qb.FIX_NVME_BAR0_SIZE: NVME_SIZE, qb.FIX_USB_DMA: 1, qb.FIX_AUDIO_BUF: 0xF0000000, **FB,
                 **{13 + i: v for i, v in enumerate(ETH)},
                 qb.FIX_WIFI_BAR0: WIFI[0], qb.FIX_WIFI_BAR0_SIZE: WIFI[1], qb.FIX_WIFI_DMA: WIFI_DMA}[kind]
        out[off:off + width] = value.to_bytes(width, "little")
    return appledt.DeviceTree(bytes(out))


def bt_image() -> bytes:
    """An MT7925 patch image with one section of 300 bytes (layout: malum-kext/mt7925_bt_fw.hpp)."""
    head = bytearray(32 + 64 + 64)
    struct.pack_into("<I", head, 32 + 12, 1)
    struct.pack_into("<I", head, 96 + 4, len(head))
    struct.pack_into("<I", head, 96 + 16, 300)
    return bytes(head) + bytes(range(100)) * 3


def build(profile: str = "q8b", console: str = "relay", **kw):
    args = dict(mem_size=0xBC000000, tc_offset=0, tc_size=0x5000, random_seed=bytes(256))
    args.update(kw)
    return q8b_dt.build_dt(stock_dt(), profile, console=console, **args)


class TestDeviceTree(unittest.TestCase):
    def test_fixups_are_zeroed_and_resolve_to_runtime_values(self) -> None:
        blob, fixups = build(rd_offset=0x5000000, rd_size=0x200000)
        for _kind, width, off, _ in fixups:
            self.assertEqual(blob[off:off + width], bytes(width))
        dt = apply(blob, fixups)
        u64 = lambda p, n: struct.unpack("<Q", dt.get(p, n)[:8])[0]  # noqa: E731
        self.assertEqual(u64("/device-tree/chosen", "dram-base"), PHYS)
        self.assertEqual(struct.unpack("<QQ", dt.get("/device-tree/memory", "reg")), (PHYS, 0xBC000000))
        self.assertEqual(struct.unpack("<QQ", dt.get("/device-tree/chosen/memory-map", "TrustCache")),
                         (PHYS, 0x5000))
        self.assertEqual(struct.unpack("<QQ", dt.get("/device-tree/chosen", "boot-ramdmg-extents")),
                         (PHYS + 0x5000000, 0x200000))
        self.assertEqual(struct.unpack("<I", dt.get("/device-tree", "clock-frequency"))[0], TIMEBASE)
        self.assertEqual(u64("/device-tree/cpus/cpu0", "timebase-frequency"), TIMEBASE)
        uart_off, _ = struct.unpack("<QQ", dt.get("/device-tree/arm-io/uart0", "reg"))
        self.assertEqual(q8b_dt.ARM_IO_BASE + uart_off, PHYS + qb.CONSOLE_PAGE_OFFSET)

    def test_q8b_addresses_and_dropped_nodes(self) -> None:
        dt = apply(*build())
        base = struct.unpack("<3Q", dt.get("/device-tree/arm-io", "ranges"))[1]
        gic = struct.unpack("<6Q", dt.get("/device-tree/arm-io/gic", "reg"))
        self.assertEqual([base + gic[i] for i in (0, 2, 4)], [0x17A00000, 0x17A60000, 0x17A40000])
        self.assertEqual(gic[3], 8 * 0x20000)
        rtc = struct.unpack("<2Q", dt.get("/device-tree/arm-io/pl031-rtc", "reg"))  # the RAM stand-in
        self.assertEqual((base + rtc[0], rtc[1]), (PHYS + qb.RTC_PAGE_OFFSET, 0x1000))
        for gone in ("/device-tree/arm-io/pcie", "/device-tree/arm-io/gfx",
                     "/device-tree/port-virtual-1", "/device-tree/cpus/cpu1"):
            self.assertNotIn(gone, dt.nodes)
        self.assertNotIn("has-xart", dt.nodes["/device-tree/defaults"])
        self.assertEqual(dt.get("/device-tree/product", "product-name"), b"Radxa Dragon Q8B\0")

    def test_dt_has_malum_nvme_node(self) -> None:
        blob, fixups = build()
        kinds = {k for k, *_ in fixups}
        self.assertTrue({qb.FIX_NVME_BAR0, qb.FIX_NVME_BAR0_SIZE} <= kinds)
        self.assertTrue(all(w == 8 for k, w, *_ in fixups if k in (qb.FIX_NVME_BAR0, qb.FIX_NVME_BAR0_SIZE)))
        dt = apply(blob, fixups)
        self.assertEqual(dt.get("/device-tree/chosen/malum-nvme", "name"), b"malum-nvme\0")
        self.assertEqual(struct.unpack("<QQ", dt.get("/device-tree/chosen/malum-nvme", "reg")),
                         (NVME_BAR0, NVME_SIZE))

    def test_dt_has_malum_eth_node(self) -> None:
        blob, fixups = build()
        kinds = [k for k, *_ in fixups if 13 <= k <= 20]
        self.assertEqual(sorted(kinds), list(range(13, 21)))
        self.assertTrue(all(w == 8 for k, w, *_ in fixups if 13 <= k <= 20))
        dt = apply(blob, fixups)
        self.assertEqual(dt.get("/device-tree/chosen/malum-eth", "name"), b"malum-eth\0")
        self.assertEqual(struct.unpack("<8Q", dt.get("/device-tree/chosen/malum-eth", "reg")), ETH)

    def test_dt_has_malum_gpu_fw_node(self) -> None:
        """GPU P0 Task 4: SQE and GMU firmware as <phys size> pairs, phys through FIX_PHYS (no new ABI)."""
        blob, fixups = build(gpu_fw=(0x5100000, 0x1234, 0x5104000, 0x5678))
        dt = apply(blob, fixups)
        node = "/device-tree/chosen/malum-gpu-fw"
        self.assertEqual(dt.get(node, "name"), b"malum-gpu-fw\0")
        self.assertEqual(struct.unpack("<4Q", dt.get(node, "reg")),
                         (PHYS + 0x5100000, 0x1234, PHYS + 0x5104000, 0x5678))
        blob, fixups = build()
        self.assertIsNone(apply(blob, fixups).nodes.get(node))

    def test_dt_has_malum_audio_node(self) -> None:
        """The audio DSP's sample buffer, only on request: a loader that does not know the fixup refuses the bundle."""
        blob, fixups = build(audio_buffer=True)
        node = "/device-tree/chosen/malum-audio"
        self.assertEqual(struct.unpack("<2Q", apply(blob, fixups).get(node, "reg")), (0xF0000000, 0x4000))
        blob, fixups = build()
        self.assertNotIn(node, apply(blob, fixups).nodes)
        self.assertNotIn(qb.FIX_AUDIO_BUF, {k for k, *_ in fixups})

    def test_dt_has_malum_usb_node(self) -> None:
        blob, fixups = build(usb_gadget=qb.parse_usb_gadget("usb0"))
        self.assertIn((qb.FIX_USB_DMA, 4), {(k, w) for k, w, *_ in fixups})
        dt = apply(blob, fixups)
        node = "/device-tree/chosen/malum-usb"
        self.assertEqual(dt.get(node, "name"), b"malum-usb\0")
        self.assertEqual(struct.unpack("<4Q", dt.get(node, "reg")), (0xA600000, 0xCD00, 0xA6F8800, 0x400))
        self.assertEqual(struct.unpack("<I", dt.get(node, "sid"))[0], 0x820)
        self.assertEqual(struct.unpack("<I", dt.get(node, "dma"))[0], 1)
        self.assertNotIn(node, apply(*build()).nodes)

    def test_make_bundle_usb_gadget_reaches_header_and_dt(self) -> None:
        from unittest import mock
        import make_bundle
        seen = {}

        def fake_build(**kw):
            seen.update(kw)
            return b""

        with mock.patch.object(make_bundle.qb, "build", fake_build), \
                mock.patch.multiple(make_bundle.q8b_kernel, patch_pauth_off=mock.DEFAULT,
                                    patch_reset_mpidr=mock.DEFAULT, patch_avp_fixed_devices=mock.DEFAULT,
                                    patch_cache_maintenance=mock.DEFAULT, require_current_shim=mock.DEFAULT,
                                    patch_console_relay=mock.DEFAULT):
            common = dict(el2_elf=b"", el2_bin=b"", kernel=b"", stock_dt=stock_dt(), trustcache=b"",
                          profile="q8b", console="relay", mem_size=0xBC000000, random_seed=bytes(256))
            make_bundle.make_bundle(**common)
            self.assertIsNone(seen["usb_gadget"])
            make_bundle.make_bundle(**common, usb_gadget="usb1")
        self.assertEqual(seen["usb_gadget"], qb.UsbGadget(0xA800000, 0xA8F8800, 0x860))
        dt = apply(*seen["devicetree"](0, 0x5000, 0, 0))
        self.assertEqual(struct.unpack("<I", dt.get("/device-tree/chosen/malum-usb", "sid"))[0], 0x860)

    def test_dt_has_malum_wifi_node_only_with_the_probe(self) -> None:
        """Without the node the bundle has no Wi-Fi fixup and the loader leaves the card alone."""
        node = "/device-tree/chosen/malum-wifi"
        blob, fixups = build()
        self.assertFalse({qb.FIX_WIFI_BAR0, qb.FIX_WIFI_BAR0_SIZE} & {k for k, *_ in fixups})
        self.assertNotIn(node, apply(blob, fixups).nodes)
        dt = apply(*build(wifi=True))
        self.assertEqual(dt.get(node, "name"), b"malum-wifi\0")
        self.assertEqual(struct.unpack("<QQ", dt.get(node, "reg")), WIFI)

    def test_make_bundle_wifi_node_follows_the_boot_arg(self) -> None:
        import make_bundle
        for args, want in (("", False), ("-v malum_wifi_probe=0", False), ("malum_wifi_probe=1", True),
                           ("-v malum_wifi_probe=2", True)):
            with self.subTest(args):
                self.assertEqual(make_bundle.wants_wifi(f"serial=3 {args}"), want)

    def test_the_wifi_driver_switch_brings_everything_the_card_needs(self) -> None:
        import make_bundle
        for args, want in (("", 0), ("malum_q8b_wifi=0", 0), ("malum_q8b_wifi=1", 8),
                           ("malum_q8b_wifi=1 malum_wifi_probe=2", 8), ("malum_wifi_probe=3", 3),
                           ("malum_wifi=native", 0)):
            with self.subTest(args):
                self.assertEqual(make_bundle.wifi_level(f"serial=3 {args}"), want)
                self.assertEqual(make_bundle.wants_wifi(f"serial=3 {args}"), want > 0)

    def test_dt_has_wifi_dma_memory_from_probe_4(self) -> None:
        node = "/device-tree/chosen/malum-wifi"
        for level in (1, 3):
            blob, fixups = build(wifi=level)
            self.assertNotIn(qb.FIX_WIFI_DMA, [k for k, *_ in fixups])
            self.assertNotIn("dma", apply(blob, fixups).nodes[node])
        dt = apply(*build(wifi=4))
        self.assertEqual(struct.unpack("<Q", dt.get(node, "dma")), (WIFI_DMA,))

    def test_bundle_places_the_wifi_firmware_in_the_kernel_data(self) -> None:
        dt = apply(*build(wifi=6, wifi_fw=(0x1000000, 188192, 0x1030000, 1391224)))
        node = "/device-tree/chosen/malum-wifi-fw"
        self.assertEqual(struct.unpack("<4Q", dt.get(node, "reg")),
                         (PHYS + 0x1000000, 188192, PHYS + 0x1030000, 1391224))
        self.assertNotIn(node, apply(*build(wifi=6)).nodes)

    def test_wifi_firmware_is_checked(self) -> None:
        qb.check_wifi_fw(bytes(96), bytes(36))
        for patch, ram in ((bytes(95), bytes(36)), (bytes(96), bytes(35)), (bytes(qb.WIFI_FW_MAX + 1), bytes(36))):
            with self.assertRaises(ValueError):
                qb.check_wifi_fw(patch, ram)

    def test_make_bundle_reads_the_probe_level(self) -> None:
        import make_bundle
        for args, want in (("", 0), ("malum_wifi_probe=0", 0), ("-v malum_wifi_probe=8", 8), ("malum_wifi_probe=x", 0),
                           ("malum_wifi_probe=2 malum_wifi_probe=7", 2)):
            with self.subTest(args):
                self.assertEqual(make_bundle.wifi_probe_level(f"serial=3 {args}"), want)

    def test_dt_has_malum_fb_node(self) -> None:
        dt = apply(*build())
        node = "/device-tree/chosen/malum-fb"
        self.assertEqual(dt.get(node, "name"), b"malum-fb\0")
        self.assertEqual(struct.unpack("<QQ", dt.get(node, "reg")), (0x8C600000, 7680 * 1200))
        got = {k: struct.unpack("<I", dt.get(node, k))[0] for k in ("stride", "width", "height", "depth")}
        self.assertEqual(got, {"stride": 7680, "width": 1800, "height": 1200, "depth": 32})

    def test_qemu_pl011_console_is_the_real_uart(self) -> None:
        dt = apply(*build("qemu", "pl011", cpus=4))
        uart_off, _ = struct.unpack("<QQ", dt.get("/device-tree/arm-io/uart0", "reg"))
        self.assertEqual(q8b_dt.ARM_IO_BASE + uart_off, 0x09000000)
        self.assertEqual(dt.get("/device-tree/cpus/cpu3", "state"), b"waiting\x00")
        self.assertNotIn("/device-tree/cpus/cpu4", dt.nodes)
        self.assertEqual(dt.get("/device-tree/cpus/cpu3", "reg"), struct.pack("<I", 3))

    def test_cpu_reg_is_the_physical_mpidr(self) -> None:
        # GICR_TYPER on the SC8280XP reports Aff1 = core, and XNU matches it against cpuN reg and MPIDR
        for profile, console in (("q8b", "relay"), ("qemu-aff1", "pl011")):
            dt = apply(*build(profile, console, cpus=8))
            regs = [struct.unpack("<I", dt.get(f"/device-tree/cpus/cpu{i}", "reg"))[0] for i in range(8)]
            self.assertEqual(regs, [core << 8 for core in (0, 4, 5, 6, 7, 1, 2, 3)], profile)  # the fast ones first

    def test_rejected_configurations(self) -> None:
        with self.assertRaises(ValueError):
            build("q8b", "pl011")  # the Q8B has no PL011
        for cpus in (0, 9):
            with self.subTest(cpus=cpus), self.assertRaises(ValueError):
                build(cpus=cpus)

    def test_sentinel_collision_is_detected(self) -> None:
        clash = prop("clash", struct.pack("<Q", 0x4D51384200000001))  # the second 64-bit sentinel
        with self.assertRaisesRegex(ValueError, "not unique"):
            q8b_dt.build_dt(stock_dt([clash]), "q8b", console="relay", mem_size=0xBC000000, tc_offset=0,
                            tc_size=0x5000, random_seed=bytes(256))


def fileset(symbols: dict[str, int], size: int = 0x40000) -> bytearray:
    """Flat fileset kernelcache: a header with one LC_FILESET_ENTRY whose Mach-O has an LC_SYMTAB."""
    img = bytearray(size)
    entry_id = b"com.apple.kernel\0"
    fe_size = (32 + len(entry_id) + 7) & ~7
    fe = struct.pack("<IIQQI", qk.FILESET_ENTRY, fe_size, qk.LINK_BASE + 0x1000, 0x1000, 32) + bytes(4)
    fe = (fe + entry_id).ljust(fe_size, b"\0")
    struct.pack_into("<8I", img, 0, qk.MH_MAGIC_64, 0x0100000C, 0, 0xC, 1, len(fe), 0, 0)
    img[32:32 + len(fe)] = fe
    names = b"\0" + b"".join(n.encode() + b"\0" for n in symbols)
    symoff, stroff = 0x2000, 0x3000
    struct.pack_into("<8I", img, 0x1000, qk.MH_MAGIC_64, 0x0100000C, 0, 2, 1, 24, 0, 0)
    struct.pack_into("<6I", img, 0x1000 + 32, qk.LC_SYMTAB, 24, symoff, len(symbols), stroff, len(names))
    strx = 1
    for i, (name, value) in enumerate(symbols.items()):
        struct.pack_into("<IBBHQ", img, symoff + 16 * i, strx, 0x0F, 1, 0, value)
        strx += len(name) + 1
    img[stroff:stroff + len(names)] = names
    return img


PUTC = qk.LINK_BASE + 0x10004
GETC = qk.LINK_BASE + 0x10100
CONS_GETC = qk.LINK_BASE + 0x10200
CONS_OPS = qk.LINK_BASE + 0x20000


def kernel_image(**overrides) -> bytearray:
    img = fileset({"_serial_putc": PUTC, "_serial_getc": GETC, "_cons_ops": CONS_OPS, **overrides})
    struct.pack_into("<5I", img, PUTC - qk.LINK_BASE, *qk.SERIAL_PUTC_PROLOGUE)
    struct.pack_into("<4I", img, GETC - qk.LINK_BASE, *qk.SERIAL_GETC_PROLOGUE)
    struct.pack_into("<I", img, PUTC - 4 - qk.LINK_BASE, 0x14000123)  # b <serial_putc_options>
    # auth chained pointer to the thunk: target offset in bits 0..29, auth bit 63
    struct.pack_into("<Q", img, CONS_OPS - qk.LINK_BASE, (1 << 63) | (0xD7E1 << 32) | (PUTC - 4 - qk.LINK_BASE))
    struct.pack_into("<7I", img, CONS_GETC - qk.LINK_BASE, *qk.CONS_GETC_PROLOGUE)
    struct.pack_into("<Q", img, CONS_OPS + 8 - qk.LINK_BASE, (1 << 63) | (0xA51F << 32) | (CONS_GETC - qk.LINK_BASE))
    return img


class TestConsoleRelayPatch(unittest.TestCase):
    def test_patch(self) -> None:
        img = kernel_image()
        self.assertEqual(qk.patch_console_relay(img), PUTC)
        off = PUTC - qk.LINK_BASE
        self.assertEqual(struct.unpack_from("<I", img, off - 4)[0], qk.NOP)
        self.assertEqual(struct.unpack_from("<5I", img, off), qk.CONSOLE_RELAY)
        # input half: with uart0 on a RAM page XNU's pl011 getc reads FR = 0 (RXFE clear) and floods the tty
        # with NULs, so serial_getc asks the stub instead
        self.assertEqual(struct.unpack_from("<4I", img, GETC - qk.LINK_BASE), qk.CONSOLE_GETC_RELAY)
        # cons_ops[0].getc walks the pl011 ops itself instead of calling serial_getc
        self.assertEqual(struct.unpack_from("<8I", img, CONS_GETC - qk.LINK_BASE), qk.CONS_GETC_RELAY)

    def test_refusals_leave_the_image_unchanged(self) -> None:
        cases = {}
        img = kernel_image()
        struct.pack_into("<I", img, PUTC - qk.LINK_BASE + 4, 0)
        cases["prologue"] = img
        img = kernel_image()
        struct.pack_into("<I", img, GETC - qk.LINK_BASE + 4, 0)
        cases["getc prologue"] = img
        img = kernel_image()
        struct.pack_into("<I", img, CONS_GETC - qk.LINK_BASE + 20, 0)
        cases["cons getc prologue"] = img
        img = kernel_image()
        struct.pack_into("<I", img, PUTC - 4 - qk.LINK_BASE, qk.NOP)
        cases["thunk is not a branch"] = img
        img = kernel_image()
        struct.pack_into("<Q", img, CONS_OPS - qk.LINK_BASE, 0x8000)
        cases["cons_ops points elsewhere"] = img
        cases["missing symbol"] = fileset({"_serial_putc": PUTC})
        cases["missing getc"] = fileset({"_serial_putc": PUTC, "_cons_ops": CONS_OPS})
        for what, img in cases.items():
            with self.subTest(what):
                before = bytes(img)
                with self.assertRaises(ValueError):
                    qk.patch_console_relay(img)
                self.assertEqual(bytes(img), before)

    def test_relay_encoding_matches_the_assembler(self) -> None:
        llvm_mc = shutil.which("llvm-mc", path=os.environ.get("LLVM_BIN")) or shutil.which("llvm-mc")
        if not llvm_mc:
            self.skipTest("llvm-mc not found (set LLVM_BIN)")
        src = "mov x1, x0\nmovz x0, #0x0008\nmovk x0, #0x7777, lsl #16\nhvc #0\nret\nnop\n"
        r = subprocess.run([llvm_mc, "-triple=aarch64", "-show-encoding"], input=src, capture_output=True,
                           text=True, check=True)
        words = [int.from_bytes(bytes(int(b, 16) for b in enc.split(",")), "little")
                 for enc in re.findall(r"encoding: \[([^\]]+)\]", r.stdout)]
        self.assertEqual(tuple(words[:5]), qk.CONSOLE_RELAY)
        self.assertEqual(words[5], qk.NOP)
        self.assertEqual((qk.CONSOLE_RELAY[1] >> 5) & 0xFFFF | ((qk.CONSOLE_RELAY[2] >> 5) & 0xFFFF) << 16,
                         qk.HVC_CONSOLE_PUTC)
        src = "movz x0, #0x0009\nmovk x0, #0x7777, lsl #16\nhvc #0\nret\n"
        r = subprocess.run([llvm_mc, "-triple=aarch64", "-show-encoding"], input=src, capture_output=True,
                           text=True, check=True)
        words = [int.from_bytes(bytes(int(b, 16) for b in enc.split(",")), "little")
                 for enc in re.findall(r"encoding: \[([^\]]+)\]", r.stdout)]
        self.assertEqual(tuple(words), qk.CONSOLE_GETC_RELAY)
        src = ("mov x1, x0\nmovz x0, #0x0009\nmovk x0, #0x7777, lsl #16\nhvc #0\ntbz w0, #31, #12\n"
               "tbz w1, #0, #8\nb #-20\nret\n")
        r = subprocess.run([llvm_mc, "-triple=aarch64", "-show-encoding"], input=src, capture_output=True,
                           text=True, check=True)
        words = [int.from_bytes(bytes(int(b, 16) for b in enc.split(",")), "little")
                 for enc in re.findall(r"encoding: \[([^\]]+)\]", r.stdout)]
        self.assertEqual(tuple(words), qk.CONS_GETC_RELAY)
        self.assertEqual(qk.HVC_CONSOLE_GETC, qk.HVC_CONSOLE_PUTC + 1)


PAUTH_TEXT = (0x1000, 0x2000)
PAUTH_BOOT = 0x1100
PAUTH_MASKS = (0x1400, 0x1480, 0x1500, 0x1580, 0x1600)
ORR_X0_X1 = 0xAA010000
BIC_X4_X4_X1 = 0x8A210084


def pauth_image() -> bytearray:
    """The 26B131 SCTLR_EL1 sites in miniature: boot constant + msr, four OR paths, one BIC path."""
    img = bytearray(0x4000)
    struct.pack_into("<5I", img, PAUTH_BOOT, *qk._movk_seq(0, qk.SCTLR_EL1_BOOT), qk.MSR_SCTLR_EL1)
    for off in PAUTH_MASKS[:4]:
        struct.pack_into("<6I", img, off, *qk._movk_seq(1, qk.SCTLR_EL1_PAUTH), ORR_X0_X1, qk.MSR_SCTLR_EL1)
    struct.pack_into("<7I", img, PAUTH_MASKS[4], *qk._movk_seq(1, qk.SCTLR_EL1_PAUTH), 0xD5381004,
                     BIC_X4_X4_X1, qk.MSR_SCTLR_EL1 | 4)  # mrs x4, sctlr_el1; bic; msr sctlr_el1, x4
    return img


class TestPAuthOffPatch(unittest.TestCase):
    def test_patch(self) -> None:
        img = pauth_image()
        sites = qk.patch_pauth_off(img, PAUTH_TEXT)
        self.assertEqual(sites, sorted(qk.LINK_BASE + o for o in (PAUTH_BOOT, *PAUTH_MASKS)))
        boot = struct.unpack_from("<4I", img, PAUTH_BOOT)
        value = sum(((w >> 5) & 0xFFFF) << (16 * ((w >> 21) & 3)) for w in boot)
        self.assertEqual(value, 0x120010003414593D)
        self.assertEqual(value & qk.SCTLR_EL1_PAUTH, 0)
        for off in PAUTH_MASKS:
            self.assertEqual(struct.unpack_from("<4I", img, off), qk._movk_seq(1, 0))
        self.assertEqual(struct.unpack_from("<I", img, PAUTH_MASKS[0] + 20)[0], qk.MSR_SCTLR_EL1)

    def test_refusals_leave_the_image_unchanged(self) -> None:
        cases = {}
        img = pauth_image()
        struct.pack_into("<I", img, PAUTH_BOOT + 8, 0)
        cases["boot constant changed"] = (img, PAUTH_TEXT)
        img = pauth_image()
        struct.pack_into("<I", img, PAUTH_MASKS[2], 0)
        cases["a mask site is missing"] = (img, PAUTH_TEXT)
        img = pauth_image()
        struct.pack_into("<I", img, 0x1E00, qk.MSR_SCTLR_EL1 | 3)
        cases["msr sctlr_el1 without a known constant"] = (img, PAUTH_TEXT)
        cases["text range outside the image"] = (pauth_image(), (0x1000, 0x10000))
        cases["sites outside the text range"] = (pauth_image(), (0x2000, 0x1000))
        for what, (img, text) in cases.items():
            with self.subTest(what):
                before = bytes(img)
                with self.assertRaises(ValueError):
                    qk.patch_pauth_off(img, text)
                self.assertEqual(bytes(img), before)

    def test_encodings_match_the_assembler(self) -> None:
        llvm_mc = shutil.which("llvm-mc", path=os.environ.get("LLVM_BIN")) or shutil.which("llvm-mc")
        if not llvm_mc:
            self.skipTest("llvm-mc not found (set LLVM_BIN)")
        src = ("movk x0, #0x1200, lsl #48\nmovk x0, #0x1000, lsl #32\nmovk x0, #0xfc14, lsl #16\n"
               "movk x0, #0x793d\nmsr sctlr_el1, x0\nmovk x1, #0xc800, lsl #16\n")
        r = subprocess.run([llvm_mc, "-triple=aarch64", "-show-encoding"], input=src, capture_output=True,
                           text=True, check=True)
        words = [int.from_bytes(bytes(int(b, 16) for b in enc.split(",")), "little")
                 for enc in re.findall(r"encoding: \[([^\]]+)\]", r.stdout)]
        self.assertEqual(tuple(words[:5]), qk._movk_seq(0, qk.SCTLR_EL1_BOOT) + (qk.MSR_SCTLR_EL1,))
        self.assertEqual(words[5], qk._movk_seq(1, qk.SCTLR_EL1_PAUTH)[2])


class AvpFixedDevicesTests(unittest.TestCase):
    """AppleVirtualPlatform's fixed device addresses, which are Qualcomm registers on the board."""
    TEXT = (0x1000, 0x2000)
    BL, CBZ = 0x940040B7, 0xB40011E0

    def image(self) -> tuple[bytearray, list[int]]:
        img, calls = bytearray(struct.pack("<I", qk.NOP) * 0x1000), []
        for i, (_, words) in enumerate(qk.AVP_FIXED_DEVICES):
            at = 0x1400 + 0x100 * i
            struct.pack_into(f"<{len(words) + 2}I", img, at, *words, self.BL, self.CBZ)
            calls.append(at + 4 * len(words))
        return img, calls

    def test_each_call_becomes_a_null_descriptor(self) -> None:
        img, calls = self.image()
        self.assertEqual(qk.patch_avp_fixed_devices(img, self.TEXT), [qk.LINK_BASE + at for at in calls])
        for at in calls:
            self.assertEqual(struct.unpack_from("<2I", img, at), (0xD2800000, self.CBZ))

    def test_refusals_leave_the_image_unchanged(self) -> None:
        for what, offset, word in (("no call", 0, qk.NOP), ("result not checked", 4, qk.NOP)):
            for call in range(3):
                with self.subTest(what, call=call):
                    img, calls = self.image()
                    struct.pack_into("<I", img, calls[call] + offset, word)
                    before = bytes(img)
                    with self.assertRaises(ValueError):
                        qk.patch_avp_fixed_devices(img, self.TEXT)
                    self.assertEqual(bytes(img), before)


class TestResetMpidrPatch(unittest.TestCase):
    TEXT = (0x1000, 0x2000)

    def image(self) -> bytearray:
        img = bytearray(struct.pack("<I", qk.NOP) * 0x1000)
        struct.pack_into("<2I", img, 0x1400, qk.MRS_MPIDR_X15, qk.AND_X0_X15_FF)
        return img

    def test_patch(self) -> None:
        img = self.image()
        self.assertEqual(qk.patch_reset_mpidr(img, self.TEXT), qk.LINK_BASE + 0x1404)
        self.assertEqual(struct.unpack_from("<2I", img, 0x1400), (qk.MRS_MPIDR_X15, qk.AND_X0_X15_FFFF))

    def test_refusals_leave_the_image_unchanged(self) -> None:
        twice = self.image()
        struct.pack_into("<2I", twice, 0x1800, qk.MRS_MPIDR_X15, qk.AND_X0_X15_FF)
        cases = {"site twice": (twice, self.TEXT), "site outside the text range": (self.image(), (0x2000, 0x1000)),
                 "text range outside the image": (self.image(), (0x1000, 0x10000))}
        for what, (img, text) in cases.items():
            with self.subTest(what):
                before = bytes(img)
                with self.assertRaises(ValueError):
                    qk.patch_reset_mpidr(img, text)
                self.assertEqual(bytes(img), before)

    def test_encodings_match_the_assembler(self) -> None:
        llvm_mc = shutil.which("llvm-mc", path=os.environ.get("LLVM_BIN")) or shutil.which("llvm-mc")
        if not llvm_mc:
            self.skipTest("llvm-mc not found (set LLVM_BIN)")
        src = "mrs x15, mpidr_el1\nand x0, x15, #0xff\nand x0, x15, #0xffff\n"
        r = subprocess.run([llvm_mc, "-triple=aarch64", "-show-encoding"], input=src, capture_output=True,
                           text=True, check=True)
        words = [int.from_bytes(bytes(int(b, 16) for b in enc.split(",")), "little")
                 for enc in re.findall(r"encoding: \[([^\]]+)\]", r.stdout)]
        self.assertEqual(words, [qk.MRS_MPIDR_X15, qk.AND_X0_X15_FF, qk.AND_X0_X15_FFFF])


class TestEmulateDs0Patch(unittest.TestCase):
    def image(self, sites: int) -> bytearray:
        img = bytearray(struct.pack("<I", qk.NOP) * 0x400)
        for i in range(sites):
            struct.pack_into("<I", img, 0x100 + 0x200 * i, qk.MOV_W9_IGROUPR0)
        return img

    def test_patch(self) -> None:
        img = self.image(2)
        self.assertEqual(qk.patch_emulate_ds0(img), [qk.LINK_BASE + 0x100, qk.LINK_BASE + 0x300])
        self.assertEqual(struct.unpack_from("<I", img, 0x100)[0], qk.MOV_W9_ALL_GROUP1)
        self.assertEqual(struct.unpack_from("<I", img, 0x300)[0], qk.MOV_W9_ALL_GROUP1)

    def test_refuses_unless_both_sites(self) -> None:
        for n in (0, 1, 3):
            with self.subTest(sites=n):
                img = self.image(n)
                before = bytes(img)
                with self.assertRaises(ValueError):
                    qk.patch_emulate_ds0(img)
                self.assertEqual(bytes(img), before)

    def test_encodings_match_the_assembler(self) -> None:
        llvm_mc = shutil.which("llvm-mc", path=os.environ.get("LLVM_BIN")) or shutil.which("llvm-mc")
        if not llvm_mc:
            self.skipTest("llvm-mc not found (set LLVM_BIN)")
        src = "mov w9, #0x81ffffff\nmov w9, #0xffffffff\n"
        r = subprocess.run([llvm_mc, "-triple=aarch64", "-show-encoding"], input=src, capture_output=True,
                           text=True, check=True)
        words = [int.from_bytes(bytes(int(b, 16) for b in enc.split(",")), "little")
                 for enc in re.findall(r"encoding: \[([^\]]+)\]", r.stdout)]
        self.assertEqual(words, [qk.MOV_W9_IGROUPR0, qk.MOV_W9_ALL_GROUP1])


class TestMakeBundleKext(unittest.TestCase):
    """make_bundle --kext: the q8b kext goes into the kernel before the Q8B patches, and boot-args enable it."""

    def run_make_bundle(self, kext, profile: str = "qemu") -> tuple[list[str], dict]:
        import make_bundle as mb
        calls: list[str] = []
        captured: dict = {}

        def patch(name: str):
            return lambda img, *a, **k: calls.append(f"{name}:{bytes(img[:4]).hex()}")

        def kext_step(kernel: bytes) -> bytes:
            calls.append(f"kext:{kernel[:4].hex()}")
            return b"KEXT" + kernel[4:]

        with mock.patch.object(mb.q8b_kernel, "patch_pauth_off", patch("pauth")), \
                mock.patch.object(mb.q8b_kernel, "patch_cache_maintenance"), \
                mock.patch.object(mb.q8b_kernel, "require_current_shim"), \
                mock.patch.object(mb.q8b_kernel, "patch_reset_mpidr", patch("mpidr")), \
                mock.patch.object(mb.q8b_kernel, "patch_avp_fixed_devices", patch("avp")), \
                mock.patch.object(mb.q8b_kernel, "patch_console_relay", patch("relay")), \
                mock.patch.object(mb.qb, "build", lambda **kw: captured.update(kw) or b""):
            mb.make_bundle(el2_elf=b"", el2_bin=b"", kernel=b"\0" * 16, stock_dt=b"", trustcache=b"",
                           profile=profile, console="relay", kext=kext_step if kext else None)
        return calls, captured

    def test_cmdline_has_malum_q8b_with_kext(self) -> None:
        calls, captured = self.run_make_bundle(kext=True)
        self.assertEqual(calls[0], "kext:00000000")  # the kext build sees the unpatched kernel
        self.assertTrue(all(c.endswith(":4b455854") for c in calls[1:]))  # patches run on its output
        self.assertIn(" malum_q8b=1", captured["cmdline"])
        self.assertEqual(captured["kernel"][:4], b"KEXT")

    def test_thermal_guard_only_on_the_board(self) -> None:
        # QEMU has no tsens at the SC8280XP addresses: the kext's thermal guard is off there, on by default on the board
        _, captured = self.run_make_bundle(kext=True)
        self.assertIn(" malum_thermal=0", captured["cmdline"])
        _, captured = self.run_make_bundle(kext=True, profile="q8b")
        self.assertNotIn("malum_thermal", captured["cmdline"])

    def test_pcie_smmu_default_per_profile(self) -> None:
        import make_bundle as mb
        self.assertEqual(mb.STUB_PCIE_SMMU["q8b"], "bypass:0x14f80000")  # firmware DTB smmu@14f80000, arm,smmu-v3
        self.assertEqual(mb.STUB_PCIE_SMMU["qemu"], "none")
        _, captured = self.run_make_bundle(kext=False)
        self.assertEqual(captured["pcie_smmu"], "none")

    def test_no_kext_no_boot_arg(self) -> None:
        calls, captured = self.run_make_bundle(kext=False)
        self.assertNotIn("malum_q8b", captured["cmdline"])
        self.assertFalse(any(c.startswith("kext") for c in calls))


class TestQemuXnuRoot(unittest.TestCase):
    """qemu_xnu.py's NVMe root path: every Rootfs TrustCache and the extra tools go into one TrustCache, and
    --root-dev/--extra-args reach make_bundle (the board bundle's options, make_bundle.py)."""

    def bundle_kwargs(self, argv: list[str]) -> tuple[dict, list]:
        import qemu_xnu
        args = qemu_xnu.parse_args(["--kernel", "k.img", "--dt", "dt.bin", *argv])
        blobs: list = []
        with mock.patch.object(qemu_xnu.make_bundle, "trustcache_blob",
                               lambda paths, extra=(): blobs.append((list(paths), list(extra))) or b"TC"):
            kwargs = qemu_xnu.bundle_kwargs(args)
        return kwargs, blobs

    def test_single_trustcache_still_works(self) -> None:
        kwargs, blobs = self.bundle_kwargs(["--trustcache", "a.trustcache"])
        self.assertEqual(blobs, [([Path("a.trustcache")], [])])
        self.assertEqual(kwargs["trustcache"], b"TC")
        self.assertEqual((kwargs["root_dev"], kwargs["extra_args"]), ("", ""))

    def test_root_options_reach_make_bundle(self) -> None:
        kwargs, blobs = self.bundle_kwargs(["--trustcache", "a.tc", "b.tc", "--extra-bins", "apfs_grow",
                                            "apfs_grow_xart", "--root-dev", "system", "--extra-args=-s"])
        self.assertEqual(blobs, [([Path("a.tc"), Path("b.tc")], [Path("apfs_grow"), Path("apfs_grow_xart")])])
        self.assertEqual((kwargs["root_dev"], kwargs["extra_args"]), ("system", "-s"))


class TestQemuXnuSerialScript(unittest.TestCase):
    """qemu_xnu.py --send: each PATTERN=>LINE step answers once, in order, after its pattern shows up in the
    serial output that follows the previous step; --until ends the run."""

    def test_steps_fire_in_order_once(self) -> None:
        import qemu_xnu
        script = qemu_xnu.SerialScript(["root# =>mount", "root# =>reboot"], until="rebooting")
        self.assertEqual(script.feed("boot...\n"), [])
        self.assertEqual(script.feed("localhost:/ root# "), ["mount\r"])
        self.assertEqual(script.feed("/dev/disk3s1 on / ...\n"), [])  # the old prompt does not count again
        self.assertEqual(script.feed("localhost:/ ro"), [])
        self.assertEqual(script.feed("ot# "), ["reboot\r"])  # a pattern split across reads still matches
        self.assertFalse(script.done)
        self.assertEqual(script.feed("rebooting\n"), [])
        self.assertTrue(script.done)

    def test_until_alone(self) -> None:
        import qemu_xnu
        script = qemu_xnu.SerialScript([], until="root# ")
        self.assertEqual(script.feed("x root# "), [])
        self.assertTrue(script.done)
        self.assertFalse(qemu_xnu.SerialScript([], until=None).done)

    def test_malformed_step(self) -> None:
        import qemu_xnu
        with self.assertRaises(ValueError):
            qemu_xnu.SerialScript(["no arrow"], until=None)


class TestQemuXnuKext(unittest.TestCase):
    """qemu_xnu.py --kext/--nvme: the QEMU arguments and the log checks (lines from a real --nvme run)."""

    LOG = "\n".join([
        "[Q8B] G10 NVMe 0000:00:03.0 1b36:0010 BAR0=0x0000008000008000 size=0x0000000000004000 "
        "xlat=0x0000000000000000 -> handed to XNU (memory + bus master on)",
        "[MALUM-Q8B] SC8280XP driver suite starting",
        "[Q8B-NVME] controller was enabled by firmware; reset",
        "[Q8B-NVME] Online! 1b36:0000 'QEMU NVMe Ctrl' fw=10.2.2 131072 blks x 512B (64 MiB) TRIM=1",
        "[Q8B-NVME] block device MalumQ8BNVMe registered",
        '[Q8B-NVME] LBA1 signature "EFI PART"',
    ])

    def test_nvme_args(self) -> None:
        import qemu_xnu
        self.assertEqual(qemu_xnu.nvme_args(None), ())
        args = qemu_xnu.nvme_args(Path("/tmp/disk.img"))
        self.assertIn("nvme,serial=malum,drive=nvm", args)
        self.assertTrue(any(a.startswith("if=none,id=nvm,format=raw,file=") for a in args))

    def test_kext_checks_pass_on_a_full_log(self) -> None:
        import qemu_xnu
        self.assertTrue(all(ok for ok, _ in qemu_xnu.kext_checks(self.LOG, nvme=True)))

    def test_kext_checks_fail_per_missing_line(self) -> None:
        import qemu_xnu
        for line in self.LOG.splitlines():
            with self.subTest(line=line[:40]):
                log = self.LOG.replace(line, "")
                self.assertFalse(all(ok for ok, _ in qemu_xnu.kext_checks(log, nvme=True)))

    def test_smmu_checks_bypass(self) -> None:
        import qemu_xnu
        log = "[Q8B-EL2] G9 pcie_smmu CR0=0x0 GBPA=0x1000 -> bypass, GBPA=0x1000\n" + self.LOG
        self.assertTrue(all(ok for ok, _ in qemu_xnu.smmu_checks(log, abort_test=False)))
        self.assertFalse(all(ok for ok, _ in qemu_xnu.smmu_checks(self.LOG, abort_test=False)))

    def test_smmu_checks_abort_control(self) -> None:
        import qemu_xnu
        blocked = ("[Q8B-EL2] G9 pcie_smmu CR0=0x0 GBPA=0x1000 -> abort (test build), GBPA=0x101000\n"
                   "[Q8B-NVME] admin command 0x09 timed out after 1000 ms (DMA blocked?)\n")
        self.assertTrue(all(ok for ok, _ in qemu_xnu.smmu_checks(blocked, abort_test=True)))
        # the control fails if the SSD came online anyway, or if nothing timed out
        self.assertFalse(all(ok for ok, _ in qemu_xnu.smmu_checks(blocked + self.LOG, abort_test=True)))
        self.assertFalse(all(ok for ok, _ in qemu_xnu.smmu_checks(blocked.splitlines()[0], abort_test=True)))

    # every OSMetaClass is registered before the first stage (lock-order race, see nvme_core)
    CLASSES = "[MALUM-Q8B] OSMetaClasses registered (ok=1)\n[MALUM-Q8B] Stage 3a: GOP framebuffer display...\n"

    def test_display_checks_need_classes_before_the_first_stage(self) -> None:
        import qemu_xnu
        tail = "[Q8B-DISP] no usable GOP framebuffer: none (headless boot?)\n"
        swapped = "\n".join(reversed(self.CLASSES.splitlines())) + "\n"
        failed = self.CLASSES.replace("ok=1", "ok=0")
        for log in (swapped + tail, failed + tail, tail):
            with self.subTest(log=log[:40]):
                self.assertFalse(all(ok for ok, _ in qemu_xnu.display_checks(log, gop=False)))

    def test_display_checks_with_gop(self) -> None:
        import qemu_xnu
        log = (self.CLASSES +
               "[Q8B-DISP] GOP 1280x800 stride 5120 @ 0x7e000000\n"
               "[Q8B-DISP] framebuffer word 0 = 0x00000000; test write 0xffffffff read back 0xffffffff (live memory)\n"
               "[Q8B-DISP] IOBootFramebuffer attached\n"
               "[MALUM-IOMFB] MalumHDMIFramebuffer created (1280x800 stride 5120), starting\n")
        self.assertTrue(all(ok for ok, _ in qemu_xnu.display_checks(log, gop=True)))
        for line in log.splitlines():
            with self.subTest(line=line[:30]):
                self.assertFalse(all(ok for ok, _ in qemu_xnu.display_checks(log.replace(line, ""), gop=True)))

    def test_display_checks_without_gop(self) -> None:
        import qemu_xnu
        log = self.CLASSES + "[Q8B-DISP] no usable GOP framebuffer: none (headless boot?)\n"
        self.assertTrue(all(ok for ok, _ in qemu_xnu.display_checks(log, gop=False)))
        self.assertFalse(all(ok for ok, _ in qemu_xnu.display_checks(log + "[Q8B-DISP] IOBootFramebuffer attached\n",
                                                                     gop=False)))

    def test_usb_checks(self) -> None:
        import qemu_xnu
        log = ("[Q8B-USB] controller registered\n"
               "[Q8B-USB] configured (configuration 1)\n"
               "[Q8B-USB] function AppleUSBDeviceNCMControl attached\n"
               "[Q8B-USB] network interface en1 attached\n")
        self.assertTrue(all(ok for ok, _ in qemu_xnu.usb_checks(log)))
        for line in log.splitlines():
            with self.subTest(line=line[:30]):
                self.assertFalse(all(ok for ok, _ in qemu_xnu.usb_checks(log.replace(line, ""))))
        self.assertFalse(all(ok for ok, _ in qemu_xnu.usb_checks(log + "panic(cpu 0 caller 0x0): x\n")))
        # Before userland (configd names interfaces) the interface exists without a BSD name.
        pending = log.replace("network interface en1 attached", "network interface (BSD name pending) attached")
        self.assertTrue(all(ok for ok, _ in qemu_xnu.usb_checks(pending)))

    def test_dhcp_checks(self) -> None:
        import qemu_xnu
        log = ("[Q8B-ETH] dhcp: eMAC0 DISCOVER -> OFFER 10.77.0.10\n"
               "[Q8B-ETH] dhcp: eMAC0 REQUEST -> ACK 10.77.0.10\n"
               "[Q8B-ETH] dhcp: eMAC0 network stack sends from 10.77.0.10 (ethertype 0x0806): lease in use\n"
               "[Q8B-ETH] dhcp: eMAC1 DISCOVER -> OFFER 10.77.1.10\n"
               "[Q8B-ETH] dhcp: eMAC1 REQUEST -> ACK 10.77.1.10\n"
               "[Q8B-ETH] dhcp: eMAC1 network stack sends from 10.77.1.10 (ethertype 0x0800): lease in use\n")
        self.assertTrue(all(ok for ok, _ in qemu_xnu.dhcp_checks(log)))
        for line in log.splitlines():
            if "OFFER" in line:
                continue  # implied by the ACK
            with self.subTest(line=line[:50]):
                self.assertFalse(all(ok for ok, _ in qemu_xnu.dhcp_checks(log.replace(line, ""))))
        self.assertEqual(len(qemu_xnu.dhcp_checks(log)), 4)

    def test_eth_checks(self) -> None:
        import qemu_xnu
        log = ("[Q8B-ETH] crossover test backend (QEMU): eMAC0 <-> eMAC1\n"
               "[Q8B-ETH] eMAC0 controller MalumQ8BEthernet attached\n"
               "[Q8B-ETH] eMAC1 controller MalumQ8BEthernet attached\n"
               "[Q8B-ETH] controllers up: mask 0x3 of 0x3 brought up\n"
               "[Q8B-ETH] crossover self-test: frame 0->1 received\n"
               "[Q8B-ETH] crossover self-test: frame 1->0 received\n")
        self.assertTrue(all(ok for ok, _ in qemu_xnu.eth_checks(log)))
        for line in log.splitlines():
            with self.subTest(line=line[:40]):
                self.assertFalse(all(ok for ok, _ in qemu_xnu.eth_checks(log.replace(line, ""))))
        self.assertFalse(all(ok for ok, _ in qemu_xnu.eth_checks(log + "panic(cpu 0 caller 0x0): x\n")))
        lost = log.replace("frame 1->0 received", "frame 1->0 lost (sent=1 dropped=1)")
        self.assertFalse(all(ok for ok, _ in qemu_xnu.eth_checks(lost)))

    def test_kext_checks_without_nvme(self) -> None:
        import qemu_xnu
        log = "[MALUM-Q8B] SC8280XP driver suite starting\n[Q8B-NVME] no NVMe in the DeviceTree\n"
        self.assertTrue(all(ok for ok, _ in qemu_xnu.kext_checks(log, nvme=False)))
        self.assertFalse(all(ok for ok, _ in qemu_xnu.kext_checks(log.splitlines()[0], nvme=False)))


class TestGpuFirmwareFiles(unittest.TestCase):
    def test_read_gpu_fw(self) -> None:
        import tempfile

        import make_bundle
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp)
            (d / "a660_sqe.fw").write_bytes(b"\x01" * 8)
            with self.assertRaises(SystemExit) as cm:
                make_bundle.read_gpu_fw(d)
            self.assertIn("a660_gmu.bin", str(cm.exception))
            (d / "a660_gmu.bin").write_bytes(b"\x02" * 16)
            self.assertEqual(make_bundle.read_gpu_fw(d), (b"\x01" * 8, b"\x02" * 16))


class TestBundleLayout(HarnessTestCase):
    def test_usb_dma_cell_is_found_for_the_stub(self) -> None:
        """Final review finding 8: the stub clears the DT dma cell when its S2CR write does not take, so the
        loader must find where fixup 12 lands: in the DT segment, at the fixup's offset."""
        usb0 = qb.USB_GADGETS["usb0"]
        blob = self.bundle(usb_gadget=usb0, devicetree=lambda *_: build(mem_size=0x10000000, usb_gadget=usb0))
        p = self.tmp / "usb.bin"
        p.write_bytes(blob)
        hdr = struct.unpack_from(qb.HEADER_FMT, blob)
        fix_at = struct.calcsize(qb.HEADER_FMT) + hdr[3] * struct.calcsize(qb.SEGMENT_FMT)
        fixups = [struct.unpack_from(qb.FIXUP_FMT, blob, fix_at + i * struct.calcsize(qb.FIXUP_FMT))
                  for i in range(hdr[4])]
        want = [(f[1], f[4]) for f in fixups if f[0] == qb.FIX_USB_DMA]
        self.assertEqual(len(want), 1)
        self.assertEqual(want[0][0], hdr[3] - 1)  # the DT is the last segment
        self.assertEqual(self.run_harness("fixfind", str(p), str(qb.FIX_USB_DMA)).split(),
                         [str(want[0][0]), str(want[0][1])])
        p.write_bytes(self.bundle())
        self.assertEqual(self.run_harness("fixfind", str(p), str(qb.FIX_USB_DMA)).strip(), "none")

    def bundle(self, **kw) -> bytes:
        elf = minimal_elf([(0x40080000, 0x40, 0x40), (0x40080040, 0, 0x2000)])
        args = dict(el2_elf=elf, el2_bin=b"\xaa" * 0x40, kernel=b"\x1f\x20\x03\xd5" * 64, entry_offset=0,
                    console="geni:0x884000", mem_size=0x10000000, cmdline="-v", trustcache=b"\x01" * 0x5000,
                    console_page=True, devicetree=lambda *_: build(mem_size=0x10000000))
        args.update(kw)
        return qb.build(**args)

    def segments(self, blob: bytes) -> list[tuple]:
        h = struct.unpack_from(qb.HEADER_FMT, blob)
        base = struct.calcsize(qb.HEADER_FMT)
        return [struct.unpack_from(qb.SEGMENT_FMT, blob, base + i * struct.calcsize(qb.SEGMENT_FMT))
                for i in range(h[3])]

    def test_layout_is_accepted_by_the_loader_validator(self) -> None:
        for rtc_time, file_size in ((None, 0), (1798000000, 0x4000)):  # zeroed console page, or with the RTC stand-in
            blob = self.bundle(rtc_time=rtc_time)
            self.assertEqual(self.validate(blob), "OK")
            loads = {s[5]: s for s in self.segments(blob) if s[0] == qb.SEG_MANAGED}
            self.assertEqual(loads[0][3], 0x5000)  # TrustCache at phys_base
            self.assertEqual(loads[qb.CONSOLE_PAGE_OFFSET][3:5], (file_size, 0x4000))
        self.assertIn(qb.KERNEL_OFFSET, loads)

    def test_dt_fixups_land_in_the_dt_segment(self) -> None:
        blob = self.bundle()
        p = self.tmp / "dt.bin"
        p.write_bytes(blob)
        out = self.run_harness("fixup", str(p), hex(PHYS), str(TIMEBASE), "0", "0", "0", "0", "0", "0")
        segs = out.splitlines()
        dt = appledt.DeviceTree(bytes.fromhex(segs[-1]))  # zero padding after the tree is accepted
        self.assertEqual(struct.unpack("<Q", dt.get("/device-tree/chosen", "dram-base"))[0], PHYS)
        ba = bytes.fromhex(segs[2])
        dt_offset = [s[5] for s in self.segments(blob)][-1]
        self.assertEqual(struct.unpack_from("<Q", ba, 0x60)[0], qb.DEFAULT_VIRT_BASE + dt_offset)

    def test_gpu_firmware_segments(self) -> None:
        """The firmware files become managed segments below topOfKernelData, and the DT points at them."""
        sqe, gmu = bytes(range(256)) * 9 + b"\x55" * 4, b"\x10" * 0x4100
        blob = self.bundle(gpu_fw=(sqe, gmu), ramdisk=b"\x77" * 0x3000,
                           devicetree=lambda tc, ts, ro, rs, gf: build(mem_size=0x10000000, gpu_fw=gf))
        self.assertEqual(self.validate(blob), "OK")
        p = self.tmp / "gpufw.bin"
        p.write_bytes(blob)
        out = self.run_harness("fixup", str(p), hex(PHYS), str(TIMEBASE), "0", "0", "0", "0", "0", "0")
        self.assertFalse(out.startswith("ERR"), out)
        lines = out.splitlines()
        dt = appledt.DeviceTree(bytes.fromhex(lines[-1]))
        sqe_pa, sqe_size, gmu_pa, gmu_size = struct.unpack("<4Q", dt.get("/device-tree/chosen/malum-gpu-fw", "reg"))
        self.assertEqual((sqe_size, gmu_size), (len(sqe), len(gmu)))
        segs = self.segments(blob)
        by_load = {s[5]: i for i, s in enumerate(segs) if s[0] == qb.SEG_MANAGED}
        for pa, data in ((sqe_pa, sqe), (gmu_pa, gmu)):
            off = pa - PHYS
            self.assertEqual(off % 0x4000, 0)
            self.assertEqual(bytes.fromhex(lines[by_load[off]])[:len(data)], data)
        ram_end = max(s[5] + s[4] for s in segs if s[0] == qb.SEG_MANAGED and s[5] < sqe_pa - PHYS)
        self.assertGreaterEqual(sqe_pa - PHYS, ram_end)  # after the ramdisk, nothing overlaps
        self.assertGreaterEqual(gmu_pa - PHYS, sqe_pa - PHYS + len(sqe))
        top = struct.unpack_from("<Q", bytes.fromhex(lines[2]), 32)[0] - PHYS  # boot_args topOfKernelData
        self.assertLessEqual(gmu_pa - PHYS + len(gmu), top)  # XNU leaves it alone

    def test_gpu_firmware_is_checked(self) -> None:
        for bad in ((b"", b"\x10" * 16), (b"\x01\x02\x03", b"\x10" * 16), (b"\0" * 8, b"\x10" * 15)):
            with self.assertRaises(ValueError):
                self.bundle(gpu_fw=bad)

    def test_bt_firmware_segment(self) -> None:
        """--bt-fw, alone and beside --gpu-fw: a managed segment below topOfKernelData and its DT node."""
        image = bt_image()
        name = "BT_RAM_CODE_MT7925_1_1_hdr.bin"
        sqe, gmu = bytes(range(256)) * 9, b"\x10" * 0x4100
        for gpu in (None, (sqe, gmu)):
            with self.subTest(gpu=gpu is not None):
                blob = self.bundle(gpu_fw=gpu, bt_fw=(name, image), ramdisk=b"\x77" * 0x3000,
                                   devicetree=lambda tc, ts, ro, rs, gf, **kw: build(mem_size=0x10000000, gpu_fw=gf,
                                                                                     **kw))
                self.assertEqual(self.validate(blob), "OK")
                p = self.tmp / "btfw.bin"
                p.write_bytes(blob)
                out = self.run_harness("fixup", str(p), hex(PHYS), str(TIMEBASE), "0", "0", "0", "0", "0", "0")
                self.assertFalse(out.startswith("ERR"), out)
                lines = out.splitlines()
                dt = appledt.DeviceTree(bytes.fromhex(lines[-1]))
                pa, size = struct.unpack("<2Q", dt.get("/device-tree/chosen/malum-bt-fw", "reg"))
                self.assertEqual(dt.get("/device-tree/chosen/malum-bt-fw", "file"), name.encode().ljust(64, b"\0"))
                self.assertEqual(size, len(image))
                off = pa - PHYS
                self.assertEqual(off % 0x4000, 0)
                managed = [s for s in self.segments(blob) if s[0] == qb.SEG_MANAGED]
                by_load = {s[5]: i for i, s in enumerate(self.segments(blob)) if s[0] == qb.SEG_MANAGED}
                self.assertEqual(bytes.fromhex(lines[by_load[off]])[:len(image)], image)
                for s in managed:  # nothing overlaps it
                    self.assertTrue(s[5] == off or s[5] + s[4] <= off or s[5] >= off + size, hex(s[5]))
                top = struct.unpack_from("<Q", bytes.fromhex(lines[2]), 32)[0] - PHYS
                self.assertLessEqual(off + size, top)
                if gpu:
                    reg = struct.unpack("<4Q", dt.get("/device-tree/chosen/malum-gpu-fw", "reg"))
                    self.assertLessEqual(reg[2] + reg[3], pa)

    def test_without_bt_firmware_nothing_changes(self) -> None:
        sqe, gmu = b"\x01" * 16, b"\x02" * 32
        dt = lambda tc, ts, ro, rs, gf: build(mem_size=0x10000000, gpu_fw=gf)  # noqa: E731
        with_none = self.bundle(gpu_fw=(sqe, gmu), devicetree=dt, bt_fw=None)
        self.assertEqual(with_none, self.bundle(gpu_fw=(sqe, gmu), devicetree=dt))
        self.assertNotIn(b"malum-bt-fw", with_none)

    def test_bt_firmware_is_checked(self) -> None:
        good = bt_image()
        for name, image in (("BT_RAM_CODE_MT7925_1_1_hdr.bin", good[:-1]),  # a section is cut
                            ("BT_RAM_CODE_MT7925_1_1_hdr.bin", good[:80]),
                            ("BT_RAM_CODE_MT7925_1_1_hdr.bin", bytes(96)),  # no sections
                            ("BT_RAM_CODE_MT7925_1_1_hdr.bin", good + bytes(4 << 20)),
                            ("mt7925.bin", good)):
            with self.assertRaises(ValueError, msg=f"{name} {len(image)}"):
                self.bundle(bt_fw=(name, image))

    def test_read_bt_fw(self) -> None:
        import make_bundle
        p = self.tmp / "BT_RAM_CODE_MT7925_1_1_hdr.bin"
        p.write_bytes(bt_image())
        self.assertEqual(make_bundle.read_bt_fw(p), (p.name, bt_image()))
        with self.assertRaises(SystemExit):
            make_bundle.read_bt_fw(self.tmp / "absent.bin")

    def nvme_reg(self, bar0: str, size: str) -> tuple[int, int]:
        p = self.tmp / "nvme.bin"
        p.write_bytes(self.bundle())
        out = self.run_harness("fixup", str(p), hex(PHYS), str(TIMEBASE), "0", "0", "0", "0", "0", "0", bar0, size)
        self.assertFalse(out.startswith("ERR"), out)
        dt = appledt.DeviceTree(bytes.fromhex(out.splitlines()[-1]))
        return struct.unpack("<QQ", dt.get("/device-tree/chosen/malum-nvme", "reg"))

    def test_nvme_fixups_applied(self) -> None:
        self.assertEqual(self.nvme_reg(hex(NVME_BAR0), hex(NVME_SIZE)), (NVME_BAR0, NVME_SIZE))

    def test_nvme_fixups_zero_without_controller(self) -> None:
        self.assertEqual(self.nvme_reg("none", "0"), (0, 0))

    def test_dt_malum_fb_zero_without_gop(self) -> None:
        p = self.tmp / "fb.bin"
        p.write_bytes(self.bundle())
        out = self.run_harness("fixup", str(p), hex(PHYS), str(TIMEBASE), "0", "0", "0", "0", "0", "0")
        self.assertFalse(out.startswith("ERR"), out)
        dt = appledt.DeviceTree(bytes.fromhex(out.splitlines()[-1]))
        node = "/device-tree/chosen/malum-fb"
        self.assertEqual(struct.unpack("<QQ", dt.get(node, "reg")), (0, 0))
        self.assertEqual([dt.get(node, k) for k in ("stride", "width", "height", "depth")], [bytes(4)] * 4)

    def test_trustcache_must_fit_below_the_console_page(self) -> None:
        with self.assertRaises(ValueError):
            self.bundle(trustcache=b"\x01" * (qb.CONSOLE_PAGE_OFFSET + 1))
        self.bundle(trustcache=b"\x01" * qb.CONSOLE_PAGE_OFFSET)

    def test_empty_segments(self) -> None:
        def rewrite(blob: bytes, index: int, field: int, value: int) -> bytes:
            off = struct.calcsize(qb.HEADER_FMT) + index * struct.calcsize(qb.SEGMENT_FMT)
            fields = list(struct.unpack_from(qb.SEGMENT_FMT, blob, off))
            fields[field] = value
            b = bytearray(blob)
            struct.pack_into(qb.SEGMENT_FMT, b, off, *fields)
            return bytes(b)
        blob = self.bundle()
        page = next(i for i, s in enumerate(self.segments(blob)) if s[5] == qb.CONSOLE_PAGE_OFFSET and s[0] == 2)
        self.assertEqual(self.validate(rewrite(blob, page, 4, 0)), "ERR segment is empty")
        self.assertEqual(self.validate(rewrite(blob, 0, 3, 0)), "ERR EL2 stub segment has no data")


if __name__ == "__main__":
    unittest.main()


class TestScmPassThrough(unittest.TestCase):
    """The Q8B stub passes on only the GPU SMMU aperture SCM call and its availability query (q8b_scm.h)."""

    def test_allow_list(self) -> None:
        cc = shutil.which("clang")
        if not cc:
            self.skipTest("no clang")
        root = Path(__file__).resolve().parent.parent
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "scm"
            subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", root / "malum-xlate",
                            root / "tests" / "q8b_scm_driver.c", "-o", exe], check=True)
            r = subprocess.run([exe], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout)
        self.assertIn("PASS q8b_scm", r.stdout)

    def test_kext_uses_the_same_ids(self) -> None:
        root = Path(__file__).resolve().parent.parent
        kext = (root / "malum-kext" / "gpu_a690_accel.cpp").read_text()
        for v in ("0x42000601", "0x42000c1b", "0x02000c1b"):
            self.assertIn(v, kext)
            self.assertIn(v, (root / "malum-xlate" / "q8b" / "q8b_scm.h").read_text())
