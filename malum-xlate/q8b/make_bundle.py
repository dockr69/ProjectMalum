#!/usr/bin/env python3
"""Build \\malum\\bundle.bin with the real kernel: EL2 stub + translated vma2 kernelcache + TrustCache
+ q8b_dt.py DeviceTree, for the Q8B (profile q8b, GENI console, serial relay) or for QEMU (qemu_xnu.py).

Inputs come from the documented pipeline: extract_ipsw.py (stock DT, TrustCaches), malum_xlate.py and
inject_el1_shim.py (vma2_arm64_e.img), build_q8b.py (EL2 stub ELF + flat binary). --kext also builds the
q8b Malum kext into the kernel (malum-kext/build_malum_kext.py --target q8b; needs clang++, ld.lld,
llvm-objcopy and llvm-nm on PATH) and adds the boot-arg malum_q8b=1 that enables it.
"""
from __future__ import annotations

import argparse
import subprocess
import sys
import tempfile
import time
from collections.abc import Callable
from pathlib import Path

Q8B_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(Q8B_DIR))
sys.path.insert(0, str(Q8B_DIR.parent))

import q8b_bundle as qb  # noqa: E402
import q8b_dt  # noqa: E402
import q8b_kernel  # noqa: E402
import trustcache  # noqa: E402
from extract_ipsw import unwrap_im4p  # noqa: E402

# vma2 26B131 start: VA 0xfffffe0009ed0480, image linked at 0xfffffe0007004000 (malum_el2.c KERNEL_ENTRY_PA)
ENTRY_OFFSET = 0x09ED0480 - 0x07004000
# malum_pack.py's boot-args; make_bundle() appends cpus=<n>
CMDLINE = "debug=0x14e serial=3 -v -noprogressonce keepsyms=1 -vm_compressor_wk_sw"
STUB_CONSOLE = {"q8b": "geni:0x884000", "qemu": "pl011:0x9000000", "qemu-aff1": "pl011:0x9000000"}
APSS_WDT = 0x17C10000  # SC8280XP watchdog@17c10000, "qcom,apss-wdt-sc8280xp", "qcom,kpss-wdt" (firmware DTB)
STUB_WATCHDOG = {"q8b": f"report:{APSS_WDT:#x}", "qemu": "none", "qemu-aff1": "none"}
# Timer relay through the virtual GIC (gate G8): auto on the board (on exactly when GICD_CTLR.DS = 0)
GIC_RELAY = {"q8b": "auto", "qemu": "off", "qemu-aff1": "off"}
PCIE_SMMU = 0x14F80000  # SC8280XP smmu@14f80000, "arm,smmu-v3" (firmware DTB), in front of the PCIe RCs
STUB_PCIE_SMMU = {"q8b": f"bypass:{PCIE_SMMU:#x}", "qemu": "none", "qemu-aff1": "none"}
KEXT_BUILD = Q8B_DIR.parent.parent / "malum-kext" / "build_malum_kext.py"


def trustcache_blob(paths: list[Path], extra_bins: list[Path] = ()) -> bytes:
    """One external TrustCache: every module in paths (IM4P or raw) merged, plus the CDHashes of extra_bins
    (ad-hoc-signed tools on the image, such as apfs_grow), as trustcache.merged_blob."""
    modules = []
    for path in paths:
        raw = path.read_bytes()
        modules.append(unwrap_im4p(raw) if raw[:1] == b"\x30" else raw)
    return trustcache.merged_blob(modules, [h for b in extra_bins for h in trustcache.macho_cdhashes(b.read_bytes())])


def inject_q8b_kext(kernel: bytes, kc_ref: Path, usb_loopback: bool = False, eth_crossover: bool = False,
                    xhci_qemu: bool = False) -> bytes:
    """The kernel with the q8b kext linked into FairPlayIOKit's dead RX/RW space and bsd_init's
    IOFindBSDRoot call hooked (build_malum_kext.py --target q8b). kc_ref supplies the KPI addresses."""
    with tempfile.TemporaryDirectory(prefix="malum-q8b-kext-") as tmp:
        kc_in, kc_out = Path(tmp) / "in.img", Path(tmp) / "out.img"
        kc_in.write_bytes(kernel)
        subprocess.run([sys.executable, str(KEXT_BUILD), "--target", "q8b", "--kc-ref", str(kc_ref),
                        "--kc-in", str(kc_in), "--kc-out", str(kc_out), "--build-dir", str(Path(tmp) / "build"),
                        *(["--usb-loopback"] if usb_loopback else []),
                        *(["--eth-crossover"] if eth_crossover else []),
                        *(["--xhci-qemu"] if xhci_qemu else [])],
                       check=True)
        return kc_out.read_bytes()


def wifi_probe_level(cmdline: str) -> int:
    """malum_wifi_probe as the kext reads it (the first one counts), 0 if absent or not a number."""
    for a in cmdline.split():
        if a.startswith("malum_wifi_probe="):
            value = a.split("=", 1)[1]
            return int(value) if value.isdigit() else 0
    return 0


def wifi_level(cmdline: str) -> int:
    """How much the kext needs of the MT7925 hand-over: the probe's level, and everything for the driver."""
    for a in cmdline.split():
        if a.startswith("malum_q8b_wifi="):
            if a == "malum_q8b_wifi=1":
                return 8
            break
    return wifi_probe_level(cmdline)


def wants_wifi(cmdline: str) -> bool:
    """True if the boot-args ask for the MT7925: then the DT gets /chosen/malum-wifi and the loader the fixups."""
    return wifi_level(cmdline) > 0


def make_bundle(*, el2_elf: bytes, el2_bin: bytes, kernel: bytes, stock_dt: bytes, trustcache: bytes,
                profile: str, console: str, mem_size: int = qb.DEFAULT_MEM_SIZE, cmdline: str = CMDLINE,
                random_seed: bytes | None = None, pauth_off: bool = True, watchdog: str | None = None,
                cpus: int = 1, gic_relay: str | None = None, pcie_smmu: str | None = None,
                kext: Callable[[bytes], bytes] | None = None, usb_gadget: str = "none", root_dev: str = "",
                extra_args: str = "", gpu_fw: tuple[bytes, bytes] | None = None,
                hdmi_audio: bool = False, bt_fw: tuple[str, bytes] | None = None,
                wifi_fw: tuple[bytes, bytes] | None = None) -> bytes:
    """console: "relay" (XNU serial_putc -> HVC -> stub console) or "pl011" (XNU drives QEMU's PL011).
    pauth_off: clear SCTLR_EL1.EnI*/EnD* (needed on PAuth cores such as the Q8B's; RES0 on Cortex-A76).
    cpus: CPUs in the DT and in boot-args cpus=; above 1 the stub relays PSCI CPU_ON (Stage 2).
    gic_relay: off, auto or force (default per profile); the redistributor region comes from the profile.
    pcie_smmu: none, leave:<base> or bypass:<base> (default per profile: bypass on the board).
    kext: builds the q8b kext into the untouched kernel (inject_q8b_kext) before the Q8B patches; the boot-arg
    malum_q8b=1 then enables it (QEMU profiles add malum_thermal=0: no tsens there).
    usb_gadget: none (default), usb0 or usb1: the controller the kext runs as a USB gadget (/chosen/malum-usb,
    and the loader's apps_smmu check of its stream).
    root_dev: "" (XNU waits for a root device), "system" (the APFS System-role volume, /chosen/root-matching) or
    a BSD name such as disk0s3 (rd=). extra_args: more boot-args, e.g. -s for the first single-user boot.
    gpu_fw: (a660_sqe.fw, a660_gmu.bin) contents for /chosen/malum-gpu-fw (read_gpu_fw); never committed.
    hdmi_audio: the loader sets memory aside for the audio DSP (/chosen/malum-audio); needs a loader that knows it.
    bt_fw: (file name, contents) of the MT7925 Bluetooth patch for /chosen/malum-bt-fw (read_bt_fw).
    wifi_fw: the MT7925 Wi-Fi patch and RAM code for /chosen/malum-wifi-fw (read_wifi_fw)."""
    gadget = qb.parse_usb_gadget(usb_gadget)
    relay = GIC_RELAY[profile] if gic_relay is None else gic_relay
    if relay != "off":
        gicr_base, gicr_size = q8b_dt.PROFILES[profile].gic[2:4]
        relay = f"{relay}:{gicr_base:#x}:{gicr_size:#x}"
    img = bytearray(kext(kernel) if kext else kernel)
    if kext:
        cmdline = f"{cmdline} malum_q8b=1"
        if profile != "q8b":
            cmdline = f"{cmdline} malum_thermal=0"  # no tsens behind the SC8280XP addresses under QEMU
    if root_dev and root_dev != "system":
        cmdline = f"{cmdline} rd={root_dev}"
    if extra_args:
        cmdline = f"{cmdline} {extra_args.strip()}"
    if pauth_off:
        q8b_kernel.patch_pauth_off(img)
    q8b_kernel.require_current_shim(img)
    q8b_kernel.patch_cache_maintenance(img)  # 64-byte D-cache lines, no coherent fabric
    q8b_kernel.patch_reset_mpidr(img)  # cpuN reg / MPIDR carry Aff1 on the Q8B
    q8b_kernel.patch_avp_fixed_devices(img)
    if console == "relay":
        q8b_kernel.patch_console_relay(img)

    def dt(tc_offset: int, tc_size: int, rd_offset: int, rd_size: int, fw: qb.GpuFwPlace | None = None,
           bt_fw: qb.BtFwPlace | None = None, wifi_fw: qb.WifiFwPlace | None = None):
        return q8b_dt.build_dt(stock_dt, profile, console=console, mem_size=mem_size, tc_offset=tc_offset,
                               tc_size=tc_size, cpus=cpus, rd_offset=rd_offset, rd_size=rd_size,
                               random_seed=random_seed, usb_gadget=gadget, root_matching=root_dev == "system",
                               gpu_fw=fw, wifi=wifi_level(cmdline), audio_buffer=hdmi_audio, bt_fw=bt_fw,
                               wifi_fw=wifi_fw)

    return qb.build(el2_elf=el2_elf, el2_bin=el2_bin, kernel=bytes(img), entry_offset=ENTRY_OFFSET,
                    console=STUB_CONSOLE[profile], mem_size=mem_size, cmdline=f"{cmdline} cpus={cpus}",
                    trustcache=trustcache, cpu_aff_shift=q8b_dt.PROFILES[profile].cpu_aff_shift,
                    devicetree=dt, console_page=console == "relay",
                    watchdog=STUB_WATCHDOG[profile] if watchdog is None else watchdog, gic_relay=relay,
                    pcie_smmu=STUB_PCIE_SMMU[profile] if pcie_smmu is None else pcie_smmu, usb_gadget=gadget,
                    gpu_fw=gpu_fw, bt_fw=bt_fw, wifi_fw=wifi_fw, rtc_time=int(time.time()) if q8b_dt.PROFILES[profile].rtc_pa is None else None)


GPU_FW_FILES = ("a660_sqe.fw", "a660_gmu.bin")  # upstream's A690 entry (a6xx_catalog.c); linux-firmware qcom/


def read_gpu_fw(directory: Path) -> tuple[bytes, bytes]:
    """The user's copies of the A690 SQE and GMU firmware (Qualcomm licence: never in the repository)."""
    missing = [n for n in GPU_FW_FILES if not (directory / n).is_file()]
    if missing:
        raise SystemExit(f"--gpu-fw {directory}: missing {', '.join(missing)}")
    sqe, gmu = ((directory / n).read_bytes() for n in GPU_FW_FILES)
    return sqe, gmu


def read_wifi_fw(directory: Path) -> tuple[bytes, bytes]:
    """The user's copies of linux-firmware's mediatek/mt7925/ Wi-Fi files (MediaTek licence: never in the
    repository)."""
    paths = [directory / name for name in qb.WIFI_FW_FILES]
    for path in paths:
        if not path.is_file():
            raise SystemExit(f"--wifi-fw: {path}: no such file")
    return paths[0].read_bytes(), paths[1].read_bytes()


def read_bt_fw(path: Path) -> tuple[str, bytes]:
    """The user's copy of linux-firmware's mediatek/mt7925/BT_RAM_CODE_MT7925_1_<n>_hdr.bin (MediaTek licence:
    never in the repository)."""
    if not path.is_file():
        raise SystemExit(f"--bt-fw {path}: no such file")
    return path.name, path.read_bytes()


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--el2-elf", type=Path, required=True)
    ap.add_argument("--el2-bin", type=Path, required=True)
    ap.add_argument("--kernel", type=Path, required=True, help="vma2_arm64_e.img")
    ap.add_argument("--dt", type=Path, required=True, help="stock DeviceTree.vma2macosap.bin")
    ap.add_argument("--trustcache", type=Path, required=True, nargs="+",
                    help="vma2 .trustcache files (IM4P or raw), merged into one; for a userland boot every "
                         "TrustCache of the OS image")
    ap.add_argument("--extra-bins", type=Path, nargs="*", default=[],
                    help="ad-hoc-signed Mach-O tools on the image (apfs_grow, apfs_grow_xart) whose CDHashes join "
                         "the TrustCache")
    ap.add_argument("--root-dev", default="",
                    help="root device: 'system' (APFS System-role volume, as build_nvme_image.py's image needs) or "
                         "a BSD name such as disk0s3; default: none (XNU waits for a root device)")
    ap.add_argument("--extra-args", default="", help="more boot-args, e.g. -s for the first single-user boot")
    ap.add_argument("--profile", choices=sorted(q8b_dt.PROFILES), default="q8b")
    ap.add_argument("--console", choices=("relay", "pl011"), default="relay")
    ap.add_argument("--cmdline", default=CMDLINE)
    ap.add_argument("--cpus", type=int, choices=range(1, 9), default=1, metavar="1..8",
                    help="CPUs handed to XNU (default 1; more needs the stub's PSCI CPU_ON relay, Stage 2)")
    ap.add_argument("--mem-size", type=lambda s: int(s, 0), default=qb.DEFAULT_MEM_SIZE,
                    help="RAM for XNU in bytes (default %(default)#x); the loader needs one free range of this size")
    ap.add_argument("--watchdog", choices=("report", "disable", "none"),
                    help="APSS watchdog (gate G7): report (q8b default) prints its state, disable stops it")
    ap.add_argument("--gic-relay", choices=("off", "auto", "force"),
                    help="timer relay through the virtual GIC (gate G8): auto (q8b default) turns it on when "
                         "GICD_CTLR.DS = 0, force always (QEMU test), off never (qemu default)")
    ap.add_argument("--pcie-smmu", choices=("bypass", "leave", "none"),
                    help="PCIe SMMUv3 before XNU: bypass (q8b default) puts it in global bypass so NVMe DMA "
                         "reaches memory, leave only reports it, none does not touch it (qemu default)")
    ap.add_argument("--usb-gadget", choices=("none", "usb0", "usb1"), default="none",
                    help="USB-C controller the kext runs as a CDC-NCM gadget (default none; usb0 = 0xa600000)")
    ap.add_argument("--kext", action="store_true", help="build the q8b Malum kext (NVMe) into the kernel")
    ap.add_argument("--kc-ref", type=Path, help="kernel for the kext's KPI addresses (default: --kernel)")
    ap.add_argument("--gpu-fw", type=Path, metavar="DIR",
                    help="directory with a660_sqe.fw and a660_gmu.bin for /chosen/malum-gpu-fw (not committed)")
    ap.add_argument("--hdmi-audio", action="store_true",
                    help="set memory aside for sound through the audio DSP (needs a loader built from this tree or "
                         "later); the kext still needs its malum_q8b_audio boot-arg")
    ap.add_argument("--bt-fw", type=Path, metavar="FILE",
                    help="BT_RAM_CODE_MT7925_1_1_hdr.bin for /chosen/malum-bt-fw (not committed)")
    ap.add_argument("--wifi-fw", type=Path, metavar="DIR",
                    help="directory with the MT7925 Wi-Fi patch and RAM code for /chosen/malum-wifi-fw (not committed)")
    ap.add_argument("-o", "--output", type=Path, required=True)
    args = ap.parse_args()
    blob = make_bundle(el2_elf=args.el2_elf.read_bytes(), el2_bin=args.el2_bin.read_bytes(),
                       kernel=args.kernel.read_bytes(), stock_dt=args.dt.read_bytes(),
                       trustcache=trustcache_blob(args.trustcache, args.extra_bins), profile=args.profile,
                       console=args.console, root_dev=args.root_dev, extra_args=args.extra_args,
                       cmdline=args.cmdline, cpus=args.cpus, mem_size=args.mem_size, gic_relay=args.gic_relay,
                       usb_gadget=args.usb_gadget,
                       pcie_smmu=None if args.pcie_smmu is None else
                       "none" if args.pcie_smmu == "none" else f"{args.pcie_smmu}:{PCIE_SMMU:#x}",
                       kext=(lambda k: inject_q8b_kext(k, args.kc_ref or args.kernel)) if args.kext else None,
                       watchdog=None if args.watchdog is None else
                       "none" if args.watchdog == "none" else f"{args.watchdog}:{APSS_WDT:#x}",
                       gpu_fw=read_gpu_fw(args.gpu_fw) if args.gpu_fw else None, hdmi_audio=args.hdmi_audio,
                       bt_fw=read_bt_fw(args.bt_fw) if args.bt_fw else None,
                       wifi_fw=read_wifi_fw(args.wifi_fw) if args.wifi_fw else None)
    tmp = args.output.with_name(args.output.name + ".tmp")
    tmp.write_bytes(blob)
    tmp.replace(args.output)
    print(f"[Q8B] wrote {args.output} ({len(blob):,} bytes, profile {args.profile}, console {args.console})")


if __name__ == "__main__":
    main()
