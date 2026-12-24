#!/usr/bin/env python3
"""Pack the Radxa Dragon Q8B boot bundle (\\malum\\bundle.bin) read by the UEFI loader.

The layouts mirror q8b_abi.h; tests/test_q8b_loader.py checks both sides against each other. The
C validator in q8b_layout.c is the authority on what the loader accepts; this module only rejects
inputs it cannot represent.

Managed range layout, as offsets from phys_base (the Pi 5 packer uses the same kernel offset, so the
default virt_base maps the kernel to its link address 0xfffffe0007004000). Each item starts 16 KiB aligned:
  0x0               TrustCache (optional; XNU requires it below the kernel)
  0xFC000           console relay page (optional; q8b_dt.py relay console), zero-filled
  0x100000          kernel image (entry at kernel_offset + --entry-offset)
  next              boot_args (4 KiB)
  next              ramdisk (optional)
  next              GPU firmware: SQE, then GMU (optional; /chosen/malum-gpu-fw)
  next              Bluetooth firmware (optional; /chosen/malum-bt-fw)
  next              DeviceTree (optional; q8b_dt.py)
  top_of_kernel     end + 64 KiB, rounded up to 4 MiB
"""
from __future__ import annotations

import argparse
import re
import struct
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

# DeviceTree factory (q8b_dt.build_dt bound to a stock DT and profile): (tc_offset, tc_size, rd_offset, rd_size,
# gpu_fw) -> (blob, [(kind, width, offset, addend)]); gpu_fw is (sqe_offset, sqe_size, gmu_offset, gmu_size) or None.
# With Bluetooth firmware it also gets bt_fw=(offset, size, file name).
GpuFwPlace = tuple[int, int, int, int]
BtFwPlace = tuple[int, int, str]
DtFactory = Callable[..., tuple[bytes, list[tuple[int, int, int, int]]]]
BT_FW_NAME = re.compile(r"BT_RAM_CODE_MT7925_1_[0-9a-f]{1,2}_hdr\.bin")
BT_FW_MAX = 4 << 20  # mt7925_bt.hpp kMaxFirmwareSize
# MT7925 Wi-Fi: patch and RAM code (linux-firmware mediatek/mt7925/), placed as (offset, size, offset, size)
WifiFwPlace = tuple[int, int, int, int]
WIFI_FW_FILES = ("WIFI_MT7925_PATCH_MCU_1_1_hdr.bin", "WIFI_RAM_CODE_MT7925_1_1.bin")
WIFI_FW_MAX = 4 << 20

ABI_VERSION = 10
BUNDLE_MAGIC = 0x4238514D
HEADER_FMT = "<6I6Q2IQ2Q2IQ2I"
SEGMENT_FMT = "<IIQQQQ"
FIXUP_FMT = "<IHBBQQ"

SEG_EL2_STUB = 1
SEG_MANAGED = 2

FIX_PHYS = 1
FIX_TIMEBASE = 2
FIX_FB_BASE = 3
FIX_FB_SIZE = 4
FIX_FB_STRIDE = 5
FIX_FB_WIDTH = 6
FIX_FB_HEIGHT = 7
FIX_FB_DEPTH = 8
FIX_FB_PRESENT = 9
FIX_NVME_BAR0 = 10
FIX_NVME_BAR0_SIZE = 11
FIX_USB_DMA = 12
FIX_AUDIO_BUF = 22  # memory for the audio DSP below 4 GiB
AUDIO_BUF_BYTES = 0x4000  # q8b_layout.h MQ8B_AUDIO_BUF_BYTES
FIX_ETH0_BAR0, FIX_ETH0_BAR0_SIZE, FIX_ETH0_BAR4, FIX_ETH0_BAR4_SIZE = 13, 14, 15, 16  # TC956x function 0 (G10)
FIX_ETH1_BAR0, FIX_ETH1_BAR0_SIZE, FIX_ETH1_BAR4, FIX_ETH1_BAR4_SIZE = 17, 18, 19, 20  # TC956x function 1
FIX_UNIX_TIME = 21
FIX_WIFI_BAR0, FIX_WIFI_BAR0_SIZE = 23, 24  # MT7925 (G10); in bundles with the Wi-Fi probe only
FIX_WIFI_DMA = 25  # its DMA memory below 4 GiB, from probe level 4 on
WIFI_DMA_BYTES = 0x40000  # q8b_layout.h MQ8B_WIFI_DMA_BYTES


@dataclass(frozen=True)
class UsbGadget:
    """A device-capable SC8280XP DWC3 (Linux sc8280xp.dtsi): core MMIO, Qualcomm qscratch glue, apps_smmu SID."""
    core: int
    qscratch: int
    sid: int


USB_CORE_SIZE = 0xCD00
USB_QSCRATCH_SIZE = 0x400
# usb_2 (0xa400000, multiport) is host-only
USB_GADGETS = {"usb0": UsbGadget(0xA600000, 0xA6F8800, 0x820), "usb1": UsbGadget(0xA800000, 0xA8F8800, 0x860)}

CONSOLE_KINDS = {"none": 0, "pl011": 1, "geni": 2}
WATCHDOG_MODES = {"none": 0, "report": 1, "disable": 2}  # q8b_abi.h MQ8B_WDT_*
GIC_RELAY_MODES = {"off": 0, "auto": 1, "force": 2}  # q8b_abi.h MQ8B_RELAY_*
PCIE_SMMU_MODES = {"none": 0, "leave": 1, "bypass": 2}  # q8b_abi.h MQ8B_PSMMU_*

KERNEL_OFFSET = 0x100000
CONSOLE_PAGE_OFFSET = KERNEL_OFFSET - 0x4000
RTC_PAGE_OFFSET = CONSOLE_PAGE_OFFSET + 0x2000  # in the same 16 KiB page
DEFAULT_VIRT_BASE = 0xFFFFFE0006F04000  # malum_pack.py VIRT_BASE
DEFAULT_MEM_SIZE = 0xBC000000  # malum_pack.py MEM_SIZE
PHYS_ALIGN = 32 << 20  # XNU maps the kernel with 32 MiB L2 blocks; PA and VA must agree modulo this
BOOT_ARGS_SIZE = 0x1000
BOOT_LINE_LENGTH = 1024


@dataclass(frozen=True)
class Segment:
    kind: int
    data: bytes
    mem_size: int
    load_offset: int = 0


@dataclass(frozen=True)
class Fixup:
    kind: int
    segment: int
    width: int
    offset: int
    addend: int = 0


def align_up(v: int, a: int) -> int:
    return (v + a - 1) & ~(a - 1)


def pack_bundle(*, segments: list[Segment], fixups: list[Fixup], console_kind: int, console_base: int,
                virt_base: int, phys_align: int, mem_size: int, kernel_entry_offset: int,
                boot_args_offset: int, wdt_mode: int = 0, wdt_base: int = 0, cpu_aff_shift: int = 0,
                gic_relay: int = 0, gicr_base: int = 0, gicr_size: int = 0, pcie_smmu_mode: int = 0,
                pcie_smmu_base: int = 0, usb_sid: int = 0) -> bytes:
    header_size = struct.calcsize(HEADER_FMT)
    data_off = align_up(header_size + len(segments) * struct.calcsize(SEGMENT_FMT)
                        + len(fixups) * struct.calcsize(FIXUP_FMT), 16)
    seg_table, payload = b"", b""
    for s in segments:
        if s.mem_size < len(s.data):
            raise ValueError("segment mem_size is smaller than its data")
        off = data_off + len(payload)
        seg_table += struct.pack(SEGMENT_FMT, s.kind, 0, off, len(s.data), s.mem_size, s.load_offset)
        payload += s.data + bytes(-len(s.data) % 16)
    fix_table = b"".join(struct.pack(FIXUP_FMT, f.kind, f.segment, f.width, 0, f.offset, f.addend)
                         for f in fixups)
    header = struct.pack(HEADER_FMT, BUNDLE_MAGIC, ABI_VERSION, header_size, len(segments), len(fixups),
                         console_kind, console_base, virt_base, phys_align, mem_size, kernel_entry_offset,
                         boot_args_offset, wdt_mode, cpu_aff_shift, wdt_base, gicr_base, gicr_size, gic_relay,
                         pcie_smmu_mode, pcie_smmu_base, usb_sid, 0)
    tables = header + seg_table + fix_table
    return tables + bytes(data_off - len(tables)) + payload


def elf_load_extent(elf: bytes) -> tuple[int, int]:
    """(file bytes, memory bytes) spanned by an ELF64 LE image's PT_LOAD segments, from the lowest vaddr."""
    if elf[:4] != b"\x7fELF" or elf[4] != 2 or elf[5] != 1:
        raise ValueError("not a little-endian ELF64 file")
    phoff, = struct.unpack_from("<Q", elf, 0x20)
    phentsize, phnum = struct.unpack_from("<HH", elf, 0x36)
    loads = []
    for i in range(phnum):
        p_type, _flags, _off, vaddr, _paddr, filesz, memsz, _align = struct.unpack_from(
            "<IIQQQQQQ", elf, phoff + i * phentsize)
        if p_type == 1:
            loads.append((vaddr, filesz, memsz))
    if not loads:
        raise ValueError("ELF has no PT_LOAD segments")
    base = min(v for v, _, _ in loads)
    file_end = max(v + f for v, f, _ in loads if f)
    mem_end = max(v + m for v, _, m in loads)
    return file_end - base, mem_end - base


def boot_args(*, virt_base: int, mem_size: int, top_of_kernel_offset: int, dt_va: int, dt_size: int,
              cmdline: str, segment: int) -> tuple[bytes, list[Fixup]]:
    """XNU arm64 boot_args (revision 2, version 2) and the fixups the loader resolves at run time."""
    line = cmdline.encode()
    if len(line) >= BOOT_LINE_LENGTH:
        raise ValueError(f"boot-args are {len(line)} bytes; XNU's CommandLine holds at most 1023 + NUL")
    ba = bytearray(BOOT_ARGS_SIZE)
    struct.pack_into("<HH", ba, 0, 2, 2)
    struct.pack_into("<QQ", ba, 8, virt_base, 0)  # physBase: fixup
    struct.pack_into("<QQ", ba, 24, mem_size, 0)  # topOfKernelData: fixup
    struct.pack_into("<Q", ba, 0x60, dt_va)
    struct.pack_into("<I", ba, 0x68, dt_size)
    ba[0x6C:0x6C + len(line)] = line
    struct.pack_into("<QQ", ba, 0x470, 0, mem_size)  # bootFlags, memSizeActual
    fixups = [
        Fixup(FIX_PHYS, segment, 8, 16),
        Fixup(FIX_PHYS, segment, 8, 32, top_of_kernel_offset),
        # boot_args.Video: v_baseAddr, v_display, v_rowBytes, v_width, v_height, v_depth
        Fixup(FIX_FB_BASE, segment, 8, 40),
        Fixup(FIX_FB_PRESENT, segment, 8, 48),
        Fixup(FIX_FB_STRIDE, segment, 8, 56),
        Fixup(FIX_FB_WIDTH, segment, 8, 64),
        Fixup(FIX_FB_HEIGHT, segment, 8, 72),
        Fixup(FIX_FB_DEPTH, segment, 8, 80),
    ]
    return bytes(ba), fixups


def parse_console(spec: str) -> tuple[int, int]:
    kind, _, base = spec.partition(":")
    if kind not in CONSOLE_KINDS:
        raise ValueError(f"unknown console kind {kind!r}; expected one of {sorted(CONSOLE_KINDS)}")
    if kind == "none":
        return 0, 0
    if not base:
        raise ValueError(f"console {kind} needs a base address, e.g. {kind}:0x884000")
    return CONSOLE_KINDS[kind], int(base, 0)


def parse_watchdog(spec: str) -> tuple[int, int]:
    """none, report:<base> or disable:<base> (APSS watchdog, Q8B 0x17c10000) -> (MQ8B_WDT_*, base)."""
    mode, _, base = spec.partition(":")
    if mode not in WATCHDOG_MODES:
        raise ValueError(f"unknown watchdog mode {mode!r}; expected one of {sorted(WATCHDOG_MODES)}")
    if mode == "none":
        if base:
            raise ValueError("watchdog none takes no base address")
        return 0, 0
    value = int(base, 0) if base else 0
    if value == 0 or value & 0xFFF:
        raise ValueError(f"watchdog {mode} needs a 4 KiB-aligned base address, e.g. {mode}:0x17c10000")
    return WATCHDOG_MODES[mode], value


def parse_gic_relay(spec: str) -> tuple[int, int, int]:
    """'off', or 'auto|force:<GICR base>:<GICR size>' -> (mode, base, size)."""
    mode, _, rest = spec.partition(":")
    if mode not in GIC_RELAY_MODES:
        raise ValueError(f"unknown GIC relay mode {mode!r}; expected off, auto or force")
    if mode == "off":
        if rest:
            raise ValueError("GIC relay off takes no redistributor region")
        return 0, 0, 0
    base_s, _, size_s = rest.partition(":")
    try:
        base, size = int(base_s, 0), int(size_s, 0)
    except ValueError:
        raise ValueError(f"GIC relay {mode} needs <GICR base>:<GICR size>, e.g. {mode}:0x17a60000:0x100000") from None
    if base <= 0 or base & 0xFFFF or size <= 0 or size % 0x20000 or size > 0x10000000:
        raise ValueError("GICR base must be 64 KiB aligned and its size a nonzero multiple of 128 KiB up to 256 MiB")
    return GIC_RELAY_MODES[mode], base, size


def parse_pcie_smmu(spec: str) -> tuple[int, int]:
    """none, leave:<base> or bypass:<base> (PCIe SMMUv3, Q8B 0x14f80000) -> (MQ8B_PSMMU_*, base)."""
    mode, _, base = spec.partition(":")
    if mode not in PCIE_SMMU_MODES:
        raise ValueError(f"unknown PCIe SMMU mode {mode!r}; expected one of {sorted(PCIE_SMMU_MODES)}")
    if mode == "none":
        if base:
            raise ValueError("PCIe SMMU none takes no base address")
        return 0, 0
    try:
        value = int(base, 0) if base else 0
    except ValueError:
        value = 0
    if value <= 0 or value & 0xFFFF:
        raise ValueError(f"PCIe SMMU {mode} needs a 64 KiB-aligned base address, e.g. {mode}:0x14f80000")
    return PCIE_SMMU_MODES[mode], value


def parse_usb_gadget(spec: str) -> UsbGadget | None:
    """none, usb0 or usb1 -> the controller the kext runs as a USB gadget (None: no gadget)."""
    if spec == "none":
        return None
    if spec not in USB_GADGETS:
        raise ValueError(f"unknown USB gadget {spec!r}; expected none, {', '.join(sorted(USB_GADGETS))}")
    return USB_GADGETS[spec]


def check_gpu_fw(sqe: bytes, gmu: bytes) -> None:
    """Shape checks only (the kext parses both): SQE dwords after its 4-byte header, GMU block headers."""
    if len(sqe) < 8 or len(sqe) % 4:
        raise ValueError(f"SQE firmware is {len(sqe)} bytes; expected a whole number of dwords, at least 8 bytes")
    if len(gmu) < 16:
        raise ValueError(f"GMU firmware is {len(gmu)} bytes; it has to hold at least one 16-byte block header")


def check_wifi_fw(patch: bytes, ram: bytes) -> None:
    """Size checks only (the kext parses both)."""
    for name, image, least in zip(WIFI_FW_FILES, (patch, ram), (96, 36)):
        if not least <= len(image) <= WIFI_FW_MAX:
            raise ValueError(f"{name} is {len(image)} bytes; expected {least} to {WIFI_FW_MAX}")


def check_bt_fw(name: str, image: bytes) -> None:
    """The kext asks for the image by its linux-firmware name; header, section maps and payloads must be whole."""
    if not BT_FW_NAME.fullmatch(name):
        raise ValueError(f"Bluetooth firmware is named {name}; expected linux-firmware's {BT_FW_NAME.pattern}")
    if not 96 <= len(image) <= BT_FW_MAX:
        raise ValueError(f"Bluetooth firmware is {len(image)} bytes; expected 96 to {BT_FW_MAX}")
    sections = struct.unpack_from("<I", image, 44)[0]
    if not sections or 96 + 64 * sections > len(image):
        raise ValueError(f"Bluetooth firmware names {sections} sections, which do not fit")
    for i in range(sections):
        offset = struct.unpack_from("<I", image, 96 + 64 * i + 4)[0]
        size = struct.unpack_from("<I", image, 96 + 64 * i + 16)[0]
        if offset > len(image) or size > len(image) - offset:
            raise ValueError(f"Bluetooth firmware section {i} reaches past the end of the file")


def rtc_page() -> bytes:
    """The console page with a PL031's registers at RTC_PAGE_OFFSET, in plain RAM: the loader writes the time to its
    data register, and XNU reads it once at boot. Enabled, and with the PrimeCell identification."""
    page = bytearray(0x4000)
    at = RTC_PAGE_OFFSET - CONSOLE_PAGE_OFFSET
    struct.pack_into("<I", page, at + 0x0C, 1)
    struct.pack_into("<8I", page, at + 0xFE0, 0x31, 0x10, 0x04, 0x00, 0x0D, 0xF0, 0x05, 0xB1)
    return bytes(page)


def build(*, el2_elf: bytes, el2_bin: bytes, kernel: bytes, entry_offset: int, console: str,
          mem_size: int = DEFAULT_MEM_SIZE, virt_base: int = DEFAULT_VIRT_BASE, cmdline: str = "",
          trustcache: bytes = b"", ramdisk: bytes = b"", devicetree: DtFactory | None = None,
          console_page: bool = False, watchdog: str = "none", cpu_aff_shift: int = 0,
          gic_relay: str = "off", pcie_smmu: str = "none", usb_gadget: UsbGadget | None = None,
          gpu_fw: tuple[bytes, bytes] | None = None, rtc_time: int | None = None,
          bt_fw: tuple[str, bytes] | None = None, wifi_fw: tuple[bytes, bytes] | None = None) -> bytes:
    """rtc_time: put a PL031 stand-in into the console page; this time counts if the firmware's clock is earlier."""
    file_bytes, mem_bytes = elf_load_extent(el2_elf)
    psmmu_mode, psmmu_base = parse_pcie_smmu(pcie_smmu)
    wdt_mode, wdt_base = parse_watchdog(watchdog)
    relay_mode, gicr_base, gicr_size = parse_gic_relay(gic_relay)
    if cpu_aff_shift not in (0, 8):
        raise ValueError("cpu_aff_shift must be 0 (MPIDR Aff0 = CPU) or 8 (Aff1 = CPU)")
    if file_bytes != len(el2_bin):
        raise ValueError(f"EL2 binary is {len(el2_bin)} bytes but its ELF loads {file_bytes}")
    if not 0 <= entry_offset < len(kernel) or entry_offset & 3:
        raise ValueError("kernel entry offset must be a 4-byte aligned offset inside the kernel image")
    tc_limit = CONSOLE_PAGE_OFFSET if console_page else KERNEL_OFFSET
    if len(trustcache) > tc_limit:
        raise ValueError(f"TrustCache is {len(trustcache)} bytes; at most {tc_limit:#x} fit below the kernel")
    page = 0x4000
    ba_offset = align_up(KERNEL_OFFSET + len(kernel), page)
    rd_offset = ba_offset + page
    fw_end = align_up(rd_offset + len(ramdisk), page)
    fw_place: GpuFwPlace | None = None
    if gpu_fw is not None:
        sqe, gmu = gpu_fw
        check_gpu_fw(sqe, gmu)
        gmu_offset = align_up(fw_end + len(sqe), page)
        fw_place = (fw_end, len(sqe), gmu_offset, len(gmu))
        fw_end = align_up(gmu_offset + len(gmu), page)
    bt_place: BtFwPlace | None = None
    if bt_fw is not None:
        check_bt_fw(*bt_fw)
        bt_place = (fw_end, len(bt_fw[1]), bt_fw[0])
        fw_end = align_up(fw_end + len(bt_fw[1]), page)
    extra: dict = {"bt_fw": bt_place} if bt_place else {}
    if wifi_fw is not None:
        check_wifi_fw(*wifi_fw)
        ram_offset = align_up(fw_end + len(wifi_fw[0]), page)
        extra["wifi_fw"] = (fw_end, len(wifi_fw[0]), ram_offset, len(wifi_fw[1]))
        fw_end = align_up(ram_offset + len(wifi_fw[1]), page)
    dt_offset = fw_end
    dt_blob, dt_fixups = (devicetree(0, len(trustcache), rd_offset, len(ramdisk), fw_place, **extra) if devicetree
                          else (b"", []))
    top = align_up(dt_offset + len(dt_blob) + 0x10000, 0x400000)
    if top > mem_size:
        raise ValueError("kernel, boot_args, ramdisk, firmware and DeviceTree do not fit in mem_size")
    ba, ba_fixups = boot_args(virt_base=virt_base, mem_size=mem_size, top_of_kernel_offset=top,
                              dt_va=virt_base + dt_offset if dt_blob else 0, dt_size=len(dt_blob),
                              cmdline=cmdline, segment=2)
    segments = [Segment(SEG_EL2_STUB, el2_bin, mem_bytes),
                Segment(SEG_MANAGED, kernel, align_up(len(kernel), page), KERNEL_OFFSET),
                Segment(SEG_MANAGED, ba, BOOT_ARGS_SIZE, ba_offset)]
    fixups = list(ba_fixups)
    if trustcache:
        segments.append(Segment(SEG_MANAGED, trustcache, align_up(len(trustcache), page), 0))
    if console_page:
        segments.append(Segment(SEG_MANAGED, b"" if rtc_time is None else rtc_page(), 0x4000, CONSOLE_PAGE_OFFSET))
        if rtc_time is not None:
            fixups.append(Fixup(FIX_UNIX_TIME, len(segments) - 1, 4, RTC_PAGE_OFFSET - CONSOLE_PAGE_OFFSET, rtc_time))
    if ramdisk:
        segments.append(Segment(SEG_MANAGED, ramdisk, align_up(len(ramdisk), page), rd_offset))
    if gpu_fw is not None and fw_place is not None:
        segments.append(Segment(SEG_MANAGED, gpu_fw[0], align_up(len(gpu_fw[0]), page), fw_place[0]))
        segments.append(Segment(SEG_MANAGED, gpu_fw[1], align_up(len(gpu_fw[1]), page), fw_place[2]))
    if bt_fw is not None and bt_place is not None:
        segments.append(Segment(SEG_MANAGED, bt_fw[1], align_up(len(bt_fw[1]), page), bt_place[0]))
    if wifi_fw is not None:
        place = extra["wifi_fw"]
        segments.append(Segment(SEG_MANAGED, wifi_fw[0], align_up(len(wifi_fw[0]), page), place[0]))
        segments.append(Segment(SEG_MANAGED, wifi_fw[1], align_up(len(wifi_fw[1]), page), place[2]))
    if dt_blob:
        segments.append(Segment(SEG_MANAGED, dt_blob, align_up(len(dt_blob), page), dt_offset))
        fixups += [Fixup(kind, len(segments) - 1, width, off, addend) for kind, width, off, addend in dt_fixups]
    console_kind, console_base = parse_console(console)
    return pack_bundle(
        segments=segments,
        fixups=fixups, console_kind=console_kind, console_base=console_base, virt_base=virt_base,
        phys_align=PHYS_ALIGN, mem_size=mem_size, kernel_entry_offset=KERNEL_OFFSET + entry_offset,
        boot_args_offset=ba_offset, wdt_mode=wdt_mode, wdt_base=wdt_base, cpu_aff_shift=cpu_aff_shift,
        gic_relay=relay_mode, gicr_base=gicr_base, gicr_size=gicr_size, pcie_smmu_mode=psmmu_mode,
        pcie_smmu_base=psmmu_base, usb_sid=usb_gadget.sid if usb_gadget else 0)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--el2-elf", type=Path, required=True, help="Q8B EL2 stub ELF (for its .bss extent)")
    ap.add_argument("--el2-bin", type=Path, required=True, help="the same stub as a flat binary")
    ap.add_argument("--kernel", type=Path, required=True, help="kernel image loaded at phys_base + 0x100000")
    ap.add_argument("--entry-offset", type=lambda s: int(s, 0), default=0,
                    help="entry point as an offset into the kernel image")
    ap.add_argument("--console", default="geni:0x884000",
                    help="EL2 stub console: geni:<base> (Q8B uart17, default), pl011:<base> or none")
    ap.add_argument("--mem-size", type=lambda s: int(s, 0), default=DEFAULT_MEM_SIZE)
    ap.add_argument("--cpu-aff-shift", type=int, choices=(0, 8), default=8,
                    help="physical MPIDR of logical CPU n is n << shift: 8 on the Q8B (default), 0 on QEMU virt")
    ap.add_argument("--watchdog", default="none",
                    help="APSS watchdog after ExitBootServices: none (default), report:<base> or disable:<base>")
    ap.add_argument("--gic-relay", default="off",
                    help="timer relay through the virtual GIC: off (default), auto:<GICR base>:<size> "
                         "(on if GICD_CTLR.DS = 0) or force:<GICR base>:<size>")
    ap.add_argument("--pcie-smmu", default="none",
                    help="PCIe SMMUv3 before XNU: none (default), leave:<base> (report only) or bypass:<base>")
    ap.add_argument("--virt-base", type=lambda s: int(s, 0), default=DEFAULT_VIRT_BASE)
    ap.add_argument("--cmdline", default="", help="XNU boot-args")
    ap.add_argument("-o", "--output", type=Path, required=True)
    args = ap.parse_args()
    blob = build(el2_elf=args.el2_elf.read_bytes(), el2_bin=args.el2_bin.read_bytes(),
                 kernel=args.kernel.read_bytes(), entry_offset=args.entry_offset, console=args.console,
                 mem_size=args.mem_size, virt_base=args.virt_base, cmdline=args.cmdline,
                 watchdog=args.watchdog, cpu_aff_shift=args.cpu_aff_shift, gic_relay=args.gic_relay,
                 pcie_smmu=args.pcie_smmu)
    tmp = args.output.with_name(args.output.name + ".tmp")
    tmp.write_bytes(blob)
    tmp.replace(args.output)
    print(f"[Q8B] wrote {args.output} ({len(blob):,} bytes)")


if __name__ == "__main__":
    main()
