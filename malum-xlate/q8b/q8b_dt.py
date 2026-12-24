"""Apple DeviceTree for the Q8B bundle, derived from the stock DeviceTree.vma2macosap.

Values that depend on where the UEFI loader places the managed range (phys_base) or on the
firmware's CNTFRQ_EL0 are written as unique sentinels, then located in the serialized blob and
turned into bundle fixups, so one bundle works for whatever region the memory map offers.

Profiles:
  qemu  QEMU virt (PL011 0x09000000, GICv3 0x08000000): runs the same loader path end to end.
  q8b   Radxa Dragon Q8B (SC8280XP GICv3 0x17a00000).

Console modes:
  pl011  uart0 is the profile's real PL011 (QEMU only; the Q8B has none).
  relay  uart0 is an unused RAM page below the kernel (q8b_bundle.CONSOLE_PAGE_OFFSET), so XNU's
         pl011 driver registers without touching device MMIO; q8b_kernel.patch_console_relay sends
         serial_putc to the EL2 stub. Required on the Q8B: a PL011 driver must not touch the GENI SE.

/arm-io ranges map child 0 to ARM_IO_BASE and every reg is an offset from it. ARM_IO_BASE is kept
nonzero like the stock tree's, and below CONSOLE_PAGE_OFFSET so the relay page offset
(phys_base + CONSOLE_PAGE_OFFSET - ARM_IO_BASE) is a non-negative fixup addend.
"""
from __future__ import annotations

import os
import struct
import sys
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
from appledt import DeviceTree  # noqa: E402
from nvram import NVRAMBootSpec, empty_bank  # noqa: E402

import q8b_bundle as qb  # noqa: E402

# Nodes for vmapple paravirtual devices with no counterpart on either target (malum_pack.py drops the
# same set on the Pi 5). Their regs would land on unrelated MMIO through the arm-io ranges.
DROP_ARM_IO = ("pcie", "aes", "avp-ctrr", "avp-rtc", "avp-sealed-registers", "gfx", "pl061-buttons",
               "pvpanic", "iosurface-mapper")


ARM_IO_BASE = 0x1000
ARM_IO_SIZE = (1 << 40) - ARM_IO_BASE  # covers device MMIO and DRAM, which holds the relay page


@dataclass(frozen=True)
class Profile:
    gic: tuple[int, ...]  # GICD, GICR, GITS (physical address, size) pairs
    uart_pa: int | None  # real PL011, None if the platform has none
    rtc_pa: int | None  # PL031, None: a page of RAM stands in (q8b_bundle.rtc_page)
    product: str
    soc: str
    # cpuN reg and the virtual MPIDR are n << shift, matching the physical MPIDR and GICR_TYPER affinity
    # (AppleARMGICv3 and XNU's find_gicr_pe_base match GICR_TYPER[47:32] against them)
    cpu_aff_shift: int = 0
    # The core (its MPIDR >> cpu_aff_shift) that is XNU's CPU n. This build's scheduler knows no core types and takes
    # the idle CPU with the lowest number, so the fast ones come first; CPU 0 is the core the firmware starts.
    cores: tuple[int, ...] = tuple(range(8))


PROFILES = {
    "qemu": Profile((0x08000000, 0x10000, 0x080A0000, 0x400000, 0x08080000, 0x20000),
                    0x09000000, 0x09010000, "QEMU virt (Q8B loader test)", "QEMU virt"),
    # QEMU virt with -smp 113: vCPU 16n has MPIDR n << 8 (GICv3 clusters of 16), the board's layout for n < 8.
    # GICR covers exactly the 113 frames QEMU implements: AppleARMGICv3 reads every frame up to the region end
    # when a frame matches no CPU, and QEMU aborts reads past the last one.
    "qemu-aff1": Profile((0x08000000, 0x10000, 0x080A0000, 113 * 0x20000, 0x08080000, 0x20000),
                         0x09000000, 0x09010000, "QEMU virt (Q8B loader test)", "QEMU virt", 8, (0, 4, 5, 6, 7, 1, 2, 3)),
    # SC8280XP: GICD 0x17a00000, GICR 0x17a60000 (8 x 0x20000), ITS 0x17a40000 (Linux sc8280xp.dtsi).
    "q8b": Profile((0x17A00000, 0x10000, 0x17A60000, 0x100000, 0x17A40000, 0x20000),
                   None, None, "Radxa Dragon Q8B", "Qualcomm SC8280XP", 8,
                   (0, 4, 5, 6, 7, 1, 2, 3)),  # 0-3: Cortex-A78C, 4-7: Cortex-X1C
}

_SENTINEL64 = 0x4D51384200000000
_SENTINEL32 = 0x4D510000


class _Fixups:
    """Hands out sentinels and later resolves them to (kind, width, offset, addend) entries."""

    def __init__(self) -> None:
        self.pending: list[tuple[bytes, int, int, int]] = []

    def u64(self, kind: int, addend: int = 0) -> int:
        v = _SENTINEL64 | len(self.pending)
        self.pending.append((struct.pack("<Q", v), kind, 8, addend))
        return v

    def u32(self, kind: int) -> int:
        v = _SENTINEL32 | len(self.pending)
        self.pending.append((struct.pack("<I", v), kind, 4, 0))
        return v

    def resolve(self, blob: bytes) -> tuple[bytes, list[tuple[int, int, int, int]]]:
        out = bytearray(blob)
        fixups = []
        for needle, kind, width, addend in self.pending:
            at = out.find(needle)
            if at < 0 or out.find(needle, at + 1) >= 0:
                raise ValueError(f"DT sentinel {needle.hex()} is missing or not unique")
            out[at:at + width] = bytes(width)
            fixups.append((kind, width, at, addend))
        return bytes(out), fixups


def _drop(dt: DeviceTree, path: str) -> None:
    parent = path.rsplit("/", 1)[0]
    if path in dt.children.get(parent, []):
        dt.children[parent].remove(path)
        del dt.nodes[path]
        dt.children.pop(path, None)


def _add_node(dt: DeviceTree, parent: str, name: str) -> str:
    path = f"{parent}/{name}"
    if path in dt.nodes:
        raise ValueError(f"DeviceTree already has {path}")
    dt.nodes[path] = {}
    dt.set(path, "name", name.encode() + b"\0")
    dt.children[path] = []
    dt.children[parent].append(path)
    return path


# /chosen/root-matching: IOFindBSDRoot prefers it over rd=. It picks the APFS volume with the System role,
# because the OS and iSC containers come up as disk2/disk3 in either order (as malum_pack.py on the Pi 5).
# Identity AVPBooter writes on a real virtual Mac (its USB_SERIAL_NUMBER line: CPID:FE00 BDID:20) and the
# syscfg strings it fills; ours are synthetic and name the port, so userland sees no empty serial, model or
# region. unique-chip-id (ECID) stays 0: installed images' keybags may depend on it.
SERIAL = b"MALUMQ8B01"
MLB_SERIAL = b"MALUMQ8BMLB000001"
MODEL_NUMBER = b"Q8B01LL/A"
REGION = b"LL/A"
CHIP_ID, BOARD_ID = 0xFE00, 0x20

ROOT_MATCH_SYSTEM = (b"<dict><key>IOProviderClass</key><string>AppleAPFSVolume</string><key>IOPropertyMatch</key>"
                     b"<dict><key>Role</key><array><string>System</string></array></dict></dict>\x00")


def build_dt(stock: bytes, profile: str, *, console: str, mem_size: int, tc_offset: int, tc_size: int,
             cpus: int = 1, rd_offset: int = 0, rd_size: int = 0, random_seed: bytes | None = None,
             usb_gadget: qb.UsbGadget | None = None, root_matching: bool = False,
             gpu_fw: qb.GpuFwPlace | None = None, wifi: int = 0, audio_buffer: bool = False,
             bt_fw: qb.BtFwPlace | None = None, wifi_fw: qb.WifiFwPlace | None = None) -> tuple[bytes, list[tuple[int, int, int, int]]]:
    """Returns the serialized DT and its fixups as (kind, width, offset_in_blob, addend). root_matching: boot
    from the APFS System-role volume (ROOT_MATCH_SYSTEM)."""
    p = PROFILES[profile]
    if not 1 <= cpus <= 8:
        raise ValueError("cpus must be 1..8")
    if console not in ("pl011", "relay") or (console == "pl011" and p.uart_pa is None):
        raise ValueError(f"console {console!r} is not available on profile {profile!r}")
    dt = DeviceTree(stock)
    dt.resolve_placeholders()
    for name, value in (("serial-number", SERIAL), ("mlb-serial-number", MLB_SERIAL),
                        ("model-number", MODEL_NUMBER), ("region-info", REGION)):
        dt.set("/device-tree", name, value.ljust(0x20, b"\0"))
    dt.set_u32("/device-tree/chosen", "chip-id", CHIP_ID)
    dt.set_u32("/device-tree/chosen", "board-id", BOARD_ID)
    fx = _Fixups()

    dt.set_u32("/device-tree", "clock-frequency", fx.u32(qb.FIX_TIMEBASE))
    dt.set("/device-tree", "platform-name", b"vma2macos\x00")
    dt.put_u64("/device-tree/chosen", "dram-base", fx.u64(qb.FIX_PHYS))
    dt.put_u64("/device-tree/chosen", "dram-size", mem_size)
    dt.put("/device-tree/chosen", "random-seed", random_seed if random_seed is not None else os.urandom(256))
    dt.put("/device-tree/chosen", "protected-data-access", bytes(4))
    dt.put("/device-tree/chosen", "sepfw-load-at-boot", bytes(4))
    for path, name in (("/device-tree/defaults", "has-xart"), ("/device-tree/defaults", "force-sep-nonce"),
                       ("/device-tree/filesystems-props", "isc_size")):
        dt.nodes.get(path, {}).pop(name, None)
    nv = NVRAMBootSpec(format="chrp-v2", bank_size=0x4000, bank_count=1, common_end=0x2000)
    dt.put("/device-tree/chosen", "nvram-proxy-data", empty_bank(nv))
    for name, value in (("nvram-bank-size", 0x4000), ("nvram-bank-count", 1), ("nvram-current-bank", 0),
                        ("nvram-total-size", 0x4000)):
        dt.put("/device-tree/chosen", name, struct.pack("<I", value))
    dt.set("/device-tree/memory", "reg", struct.pack("<QQ", fx.u64(qb.FIX_PHYS), mem_size))
    # XNU requires the TrustCache below the kernel (arm_vm_init: "TrustCache region is in an
    # unexpected place"), so it sits at phys_base below the kernel offset.
    dt.put("/device-tree/chosen/memory-map", "TrustCache",
           struct.pack("<QQ", fx.u64(qb.FIX_PHYS, tc_offset), tc_size))
    if root_matching:
        dt.put("/device-tree/chosen", "root-matching", ROOT_MATCH_SYSTEM)
    if rd_size:
        dt.put("/device-tree/chosen", "boot-ramdmg-size", struct.pack("<Q", rd_size))
        dt.put("/device-tree/chosen", "boot-ramdmg-extents",
               struct.pack("<QQ", fx.u64(qb.FIX_PHYS, rd_offset), rd_size))

    # Gate G10: the loader writes the first UEFI-enumerated NVMe BAR0 here (0, 0 without one) for the
    # Malum kext; little-endian like every other reg in this tree.
    nvme = _add_node(dt, "/device-tree/chosen", "malum-nvme")
    dt.set(nvme, "reg", struct.pack("<QQ", fx.u64(qb.FIX_NVME_BAR0), fx.u64(qb.FIX_NVME_BAR0_SIZE)))
    # Gate G10 Ethernet: BAR0, BAR0 size, BAR4, BAR4 size of TC956x function 0 then 1 (all 0 for a function UEFI
    # did not enumerate), for the kext's MalumQ8BEthernet instances.
    eth = _add_node(dt, "/device-tree/chosen", "malum-eth")
    dt.set(eth, "reg", b"".join(struct.pack("<Q", fx.u64(kind)) for kind in range(qb.FIX_ETH0_BAR0, qb.FIX_ETH1_BAR4_SIZE + 1)))
    # Gate G10 Wi-Fi: the MT7925's BAR0 and size. The fixups make the loader touch the card, so only for the probe.
    if wifi:
        node = _add_node(dt, "/device-tree/chosen", "malum-wifi")
        dt.set(node, "reg", struct.pack("<QQ", fx.u64(qb.FIX_WIFI_BAR0), fx.u64(qb.FIX_WIFI_BAR0_SIZE)))
        if wifi >= 4:  # the probe levels with DMA
            dt.set(node, "dma", struct.pack("<Q", fx.u64(qb.FIX_WIFI_DMA)))
    # MT7925 Wi-Fi firmware, placed as the GPU's: <phys size> of the patch, then of the RAM code. Absent: none.
    if wifi_fw is not None:
        patch_offset, patch_size, ram_offset, ram_size = wifi_fw
        node = _add_node(dt, "/device-tree/chosen", "malum-wifi-fw")
        dt.set(node, "reg", struct.pack("<4Q", fx.u64(qb.FIX_PHYS, patch_offset), patch_size,
                                        fx.u64(qb.FIX_PHYS, ram_offset), ram_size))
    # The GOP framebuffer as the loader read it (all 0 without GOP), for the kext's display (Stage 3a). The
    # kext checks it (32 bpp, stride >= width * 4) itself: it sees the mode, the loader's checks are for G6.
    fb = _add_node(dt, "/device-tree/chosen", "malum-fb")
    dt.set(fb, "reg", struct.pack("<QQ", fx.u64(qb.FIX_FB_BASE), fx.u64(qb.FIX_FB_SIZE)))
    for name, kind in (("stride", qb.FIX_FB_STRIDE), ("width", qb.FIX_FB_WIDTH), ("height", qb.FIX_FB_HEIGHT),
                       ("depth", qb.FIX_FB_DEPTH)):
        dt.set(fb, name, struct.pack("<I", fx.u32(kind)))

    # GPU firmware (GPU P0 Task 4): SQE then GMU image as <phys size> pairs inside the kernel data, which XNU
    # leaves alone (below topOfKernelData); phys through FIX_PHYS, so the bundle ABI is unchanged. Absent: none.
    if gpu_fw is not None:
        sqe_offset, sqe_size, gmu_offset, gmu_size = gpu_fw
        fw = _add_node(dt, "/device-tree/chosen", "malum-gpu-fw")
        dt.set(fw, "reg", struct.pack("<4Q", fx.u64(qb.FIX_PHYS, sqe_offset), sqe_size,
                                      fx.u64(qb.FIX_PHYS, gmu_offset), gmu_size))

    # MT7925 Bluetooth firmware, placed as the GPU's: <phys size> and the file's name. Absent: none.
    if bt_fw is not None:
        offset, size, name = bt_fw
        bt = _add_node(dt, "/device-tree/chosen", "malum-bt-fw")
        dt.set(bt, "reg", struct.pack("<2Q", fx.u64(qb.FIX_PHYS, offset), size))
        dt.set(bt, "file", name.encode().ljust(64, b"\0"))

    # USB gadget (ABI 6): the controller the kext runs under IOUSBDeviceFamily, and whether its stream reaches
    # memory untranslated after the EL2 stub (the loader's apps_smmu check, fixup 12). Absent: no gadget.
    if usb_gadget is not None:
        usb = _add_node(dt, "/device-tree/chosen", "malum-usb")
        dt.set(usb, "reg", struct.pack("<4Q", usb_gadget.core, qb.USB_CORE_SIZE, usb_gadget.qscratch,
                                       qb.USB_QSCRATCH_SIZE))
        dt.set(usb, "sid", struct.pack("<I", usb_gadget.sid))
        dt.set(usb, "dma", struct.pack("<I", fx.u32(qb.FIX_USB_DMA)))

    # Sample buffer of the HDMI audio (malum-kext/q8b_audio_kext.cpp): base 0 if the loader found none
    if audio_buffer:
        audio = _add_node(dt, "/device-tree/chosen", "malum-audio")
        dt.set(audio, "reg", struct.pack("<2Q", fx.u64(qb.FIX_AUDIO_BUF), qb.AUDIO_BUF_BYTES))

    dt.set("/device-tree/product", "product-name", p.product.encode() + b"\0")
    dt.put("/device-tree/product", "product-soc-name", p.soc.encode() + b"\0")

    for i in range(cpus, 32):
        _drop(dt, f"/device-tree/cpus/cpu{i}")
    for i in range(cpus):
        node = f"/device-tree/cpus/cpu{i}"
        for name in ("timebase-frequency", "clock-frequency", "fixed-frequency"):
            dt.set(node, name, struct.pack("<Q", fx.u64(qb.FIX_TIMEBASE)))
        dt.set(node, "state", b"running\x00" if i == 0 else b"waiting\x00")
        dt.set(node, "reg", struct.pack("<I", p.cores[i] << p.cpu_aff_shift))

    dt.set("/device-tree/arm-io", "ranges", struct.pack("<QQQ", 0, ARM_IO_BASE, ARM_IO_SIZE))
    gic = [v - ARM_IO_BASE if i % 2 == 0 else v for i, v in enumerate(p.gic)]
    dt.set("/device-tree/arm-io/gic", "reg", struct.pack(f"<{len(gic)}Q", *gic))
    if console == "pl011":
        uart_off = p.uart_pa - ARM_IO_BASE
    else:
        uart_off = fx.u64(qb.FIX_PHYS, qb.CONSOLE_PAGE_OFFSET - ARM_IO_BASE)
    dt.set("/device-tree/arm-io/uart0", "reg", struct.pack("<QQ", uart_off, 0x1000))
    # Without any clock IOKit waits for one for tens of seconds: a RAM page with the firmware's time stands in.
    rtc = p.rtc_pa - ARM_IO_BASE if p.rtc_pa is not None else fx.u64(qb.FIX_PHYS, qb.RTC_PAGE_OFFSET - ARM_IO_BASE)
    dt.set("/device-tree/arm-io/pl031-rtc", "reg", struct.pack("<QQ", rtc, 0x1000))
    for name in DROP_ARM_IO:
        _drop(dt, f"/device-tree/arm-io/{name}")
    _drop(dt, "/device-tree/port-virtual-1")
    return fx.resolve(dt.serialize())
