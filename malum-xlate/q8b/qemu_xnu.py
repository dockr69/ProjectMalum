#!/usr/bin/env python3
"""Stage 1b host test: boot the real translated vma2 kernelcache through the Q8B UEFI loader and EL2
stub under QEMU virt (edk2 at EL2), with the q8b_dt.py "qemu" DeviceTree profile.

This exercises everything the board run needs except GENI and SC8280XP addresses: bundle placement
from the UEFI memory map, TrustCache below the kernel, DT and boot_args fixups (phys_base, CNTFRQ),
ExitBootServices, the EL2 -> EL1 entry and (default) the serial relay the Q8B depends on. Inputs come
from the documented pipeline (see make_bundle.py). Prints the serial log; exit status 0 means XNU's
version banner appeared (plus the checks the options below add).

--kext builds the q8b Malum kext into the kernel (make_bundle.py --kext); --nvme FILE attaches FILE as a
QEMU NVMe controller, which gate G10 hands to XNU and the kext's NVMe driver brings up. --smmuv3 puts the
PCIe bus behind QEMU's SMMUv3, which the stub switches to global bypass as on the board; --smmu-abort-test
builds a stub that sets GBPA.ABORT instead (negative control: NVMe admin commands must time out). With
--kext the kext also drives QEMU's ramfb, which edk2 offers as the GOP, as the macOS display; --no-gop
leaves ramfb out, and the kext must then register no display. --usb-loopback builds the kext with a scripted
USB host (usb_loopback.cpp) behind its IOUSBDeviceController: Apple's device stack and NCM function must come
up and attach a network interface (no USB hardware is involved).
"""
from __future__ import annotations

import argparse
import re
import shutil
import sys
import tempfile
from pathlib import Path

Q8B_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(Q8B_DIR))

import build_q8b  # noqa: E402
import make_bundle  # noqa: E402
import q8b_kernel  # noqa: E402
import qemu_smoke  # noqa: E402


QEMU_SMMUV3 = 0x09050000  # QEMU hw/arm/virt.c base_memmap[VIRT_SMMU], with -M virt,iommu=smmuv3
QEMU_AFF1_VCPUS = 113  # q8b_dt.py profile qemu-aff1: vCPU 16n has MPIDR n << 8 for n = 0..7


def qemu_ram_gib(min_phys: int) -> int:
    """QEMU virt RAM starts at 1 GiB. Above min_phys it must hold the 0xBC000000-byte managed range, the
    32 MiB placement alignment and edk2's own allocations at the top of RAM (1 GiB of slack)."""
    return max(4, (min_phys + 0x140000000 - 0x40000000 + (1 << 30) - 1) >> 30)


def nvme_args(image: Path | None) -> tuple[str, ...]:
    if image is None:
        return ()
    return ("-drive", f"if=none,id=nvm,format=raw,file={image.resolve()}", "-device", "nvme,serial=malum,drive=nvm")


def kext_checks(log: str, nvme: bool) -> list[tuple[bool, str]]:
    """(passed, description) for the q8b kext's log lines, in boot order."""
    checks = [("[MALUM-Q8B] SC8280XP driver suite starting" in log, "kext entered (malum_q8b=1)")]
    if not nvme:
        checks.append(("[Q8B-NVME] no NVMe in the DeviceTree" in log, "no NVMe reported without a controller"))
        return checks
    checks += [
        (re.search(r"G10 NVMe \S+ \S+ BAR0=\S+ size=\S+ xlat=\S+ -> handed to XNU", log) is not None,
         "gate G10 handed the NVMe BAR0 to XNU"),
        ("[Q8B-NVME] controller was enabled by firmware; reset" in log, "controller left enabled by UEFI was reset"),
        (re.search(r"\[Q8B-NVME\] Online! \S+ 'QEMU NVMe Ctrl'", log) is not None, "Identify read the model"),
        ('[Q8B-NVME] LBA1 signature "EFI PART"' in log, "LBA 1 holds the GPT header"),
        ("[Q8B-NVME] block device MalumQ8BNVMe registered" in log, "block device registered"),
    ]
    return checks


def display_checks(log: str, gop: bool) -> list[tuple[bool, str]]:
    """(passed, description) for the kext's GOP display (Stage 3a), and the OSMetaClass registration that
    must come before it and every other stage (the lock-order race in nvme_core::register_block_classes)."""
    classes = log.find("[MALUM-Q8B] OSMetaClasses registered (ok=1)")
    first = [(-1 < classes < log.find("[MALUM-Q8B] Stage 3a"), "OSMetaClasses registered before the first stage")]
    if not gop:
        return first + [("[Q8B-DISP] no usable GOP framebuffer" in log, "no display without a GOP framebuffer"),
                ("[Q8B-DISP] IOBootFramebuffer attached" not in log, "no IOBootFramebuffer without a GOP")]
    return first + [
        (re.search(r"\[Q8B-DISP\] GOP \d+x\d+ stride \d+ @ 0x[0-9a-f]+", log) is not None, "GOP framebuffer read from the DT"),
        ("(live memory)" in log, "framebuffer test write read back"),
        ("[Q8B-DISP] IOBootFramebuffer attached" in log, "IOBootFramebuffer attached"),
        (re.search(r"\[MALUM-IOMFB\] \S+ created \(\d+x\d+ stride \d+\), starting", log) is not None,
         "IOMobileFramebuffer service started"),
    ]


def usb_checks(log: str) -> list[tuple[bool, str]]:
    """(passed, description) for the USB gadget under the loopback host (--usb-loopback): Apple's device stack
    on the kext's IOUSBDeviceController, configured by scripted setup packets, with Apple's NCM function."""
    return [
        ("[Q8B-USB] controller registered" in log, "IOUSBDeviceController subclass registered"),
        ("[Q8B-USB] configured (configuration 1)" in log, "SET_CONFIGURATION 1 went through the family"),
        ("[Q8B-USB] function AppleUSBDeviceNCMControl attached" in log, "Apple's NCM function attached"),
        (re.search(r"\[Q8B-USB\] network interface (en\d+|\(BSD name pending\)) attached", log) is not None, "NCM network interface attached"),
        ("panic(cpu" not in log, "no kernel panic"),
    ]


def smmu_checks(log: str, abort_test: bool) -> list[tuple[bool, str]]:
    """(passed, description) for the stub's PCIe SMMUv3 line and, in the abort control, the NVMe timeout."""
    want = "-> abort (test build)" if abort_test else "-> bypass"
    checks = [(re.search(r"\[Q8B-EL2\] G9 pcie_smmu CR0=\S+ GBPA=\S+ " + re.escape(want), log) is not None,
               f"stub set the PCIe SMMUv3 to {'abort (test build)' if abort_test else 'global bypass'}")]
    if abort_test:
        checks += [
            (re.search(r"\[Q8B-NVME\] admin command 0x[0-9a-f]+ timed out after \d+ ms \(DMA blocked\?\)", log)
             is not None, "NVMe admin command timed out behind the aborting SMMU"),
            ("[Q8B-NVME] Online!" not in log, "NVMe stayed offline"),
        ]
    return checks


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kernel", type=Path, required=True, help="vma2_arm64_e.img (translated, shim injected)")
    ap.add_argument("--dt", type=Path, required=True, help="stock DeviceTree.vma2macosap.bin")
    ap.add_argument("--trustcache", type=Path, required=True, help="a vma2 .trustcache file (IM4P or raw)")
    ap.add_argument("--console", choices=("relay", "pl011"), default="relay",
                    help="relay (default): XNU serial_putc -> HVC -> EL2 stub, the path the Q8B uses; "
                         "pl011: XNU drives QEMU's PL011 directly")
    ap.add_argument("--cpu", default="cortex-a76",
                    help="QEMU CPU model; max,pauth-impdef=on has FEAT_PAuth like the Q8B's Cortex-A78C/X1C")
    ap.add_argument("--keep-pauth", action="store_true",
                    help="skip q8b_kernel.patch_pauth_off (shows the failure on a PAuth CPU)")
    ap.add_argument("--min-phys", type=lambda s: int(s, 0), default=0,
                    help="place the managed range at or above this address (e.g. 0x100000000, as on the Q8B "
                         "where the free DRAM lies above 4 GiB); QEMU gets enough RAM to reach it")
    ap.add_argument("--cpus", type=int, choices=range(1, 9), default=1, metavar="1..8",
                    help="QEMU -smp and the bundle's CPU count; above 1 exercises the stub's PSCI CPU_ON relay")
    ap.add_argument("--aff1", action="store_true",
                    help="the board's MPIDR layout (CPU n = Aff1 n): QEMU gets 113 vCPUs, vCPU 16n being CPU n, and "
                         "the bundle uses profile qemu-aff1")
    ap.add_argument("--gic-relay", action="store_true",
                    help="force the stub's GIC relay on (gate G8 fallback for a GIC with DS = 0; QEMU's has DS = 1)")
    ap.add_argument("--ds0", action="store_true",
                    help="emulate the board's likely GIC (DS = 0) for the relay: XNU's Group 0 setting is patched out, "
                         "the firmware DTB is withheld so the loader cannot read DS; implies --gic-relay")
    ap.add_argument("--kext", action="store_true", help="build the q8b Malum kext into the kernel")
    ap.add_argument("--kc-ref", type=Path, help="kernel for the kext's KPI addresses (default: --kernel)")
    ap.add_argument("--nvme", type=Path, help="raw disk image to attach as a QEMU NVMe controller")
    ap.add_argument("--usb-loopback", action="store_true",
                    help="kext test build whose USB gadget runs on a scripted host (implies --kext)")
    ap.add_argument("--no-gop", action="store_true", help="no ramfb, so UEFI has no GOP framebuffer")
    ap.add_argument("--smmuv3", action="store_true", help="PCIe behind QEMU's SMMUv3; the stub bypasses it")
    ap.add_argument("--smmu-abort-test", action="store_true",
                    help="with --smmuv3: test-only stub that aborts PCIe DMA (expects the NVMe timeout)")
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument("--llvm-bin", type=Path)
    ap.add_argument("--keep", type=Path, help="copy the work directory (serial log, ESP without bundle) here")
    args = ap.parse_args()
    args.gic_relay = args.gic_relay or args.ds0
    args.kext = args.kext or args.usb_loopback
    if args.smmu_abort_test and not (args.smmuv3 and args.kext and args.nvme):
        ap.error("--smmu-abort-test needs --smmuv3 --kext --nvme")
    kernel = bytearray(args.kernel.read_bytes())
    if args.ds0:
        q8b_kernel.patch_emulate_ds0(kernel)

    with tempfile.TemporaryDirectory(prefix="malum-q8b-xnu-") as tmp:
        work = Path(tmp)
        out = work / "build"
        out.mkdir()
        clang = build_q8b.find_tool("clang", args.llvm_bin)
        el2_elf, el2_bin = build_q8b.build_stub(out, clang, build_q8b.find_tool("llvm-objcopy", args.llvm_bin),
                                                ("MQ8B_TEST_PCIE_SMMU_ABORT",) if args.smmu_abort_test else ())
        efi = build_q8b.build_loader(out, clang, build_q8b.find_tool("lld-link", args.llvm_bin), args.min_phys)
        bundle = make_bundle.make_bundle(el2_elf=el2_elf.read_bytes(), el2_bin=el2_bin.read_bytes(),
                                         kernel=bytes(kernel), stock_dt=args.dt.read_bytes(),
                                         trustcache=make_bundle.trustcache_blob(args.trustcache),
                                         profile="qemu-aff1" if args.aff1 else "qemu", console=args.console,
                                         pauth_off=not args.keep_pauth,
                                         cpus=args.cpus, gic_relay="force" if args.gic_relay else None,
                                         pcie_smmu=f"bypass:{QEMU_SMMUV3:#x}" if args.smmuv3 else None,
                                         kext=(lambda k: make_bundle.inject_q8b_kext(k, args.kc_ref or args.kernel,
                                                                                     args.usb_loopback))
                                         if args.kext else None)
        esp = work / "esp"
        (esp / "EFI" / "BOOT").mkdir(parents=True)
        (esp / "malum").mkdir()
        shutil.copyfile(efi, esp / "EFI" / "BOOT" / "BOOTAA64.EFI")
        (esp / "malum" / "bundle.bin").write_bytes(bundle)
        qemu_smoke.TIMEOUT_S = args.timeout
        # edk2 passes its DTB, which gate G8 reads, only without ACPI: --gic-relay sees DS = 1, --ds0 nothing
        log, _ = qemu_smoke.run_qemu(esp, work, expect_exit=False, cpu=args.cpu,
                                     acpi=not args.gic_relay or args.ds0,
                                     mem=f"{qemu_ram_gib(args.min_phys)}G", smp=QEMU_AFF1_VCPUS if args.aff1 else args.cpus,
                                     extra=nvme_args(args.nvme), machine=",iommu=smmuv3" if args.smmuv3 else "",
                                     ramfb=not args.no_gop)
        (work / "xnu-serial.log").write_text(log)
        if args.keep:
            shutil.copytree(work, args.keep, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns("bundle.bin", "*.fd"))
    print(log)
    ok = "Darwin Kernel Version" in log
    print(f"[xnu] {'PASS' if ok else 'FAIL'}: XNU version banner {'seen' if ok else 'not seen'} "
          f"({args.console} console, cpu {args.cpu}, PAuth {'kept' if args.keep_pauth else 'off'}"
          f"{', MPIDR Aff1 layout' if args.aff1 else ''}{', GIC relay forced' if args.gic_relay else ''}{', DS = 0 emulated' if args.ds0 else ''})")
    if args.cpus > 1:
        online = log.count("[EL2 SMP] Secondary CPU online")
        smp_ok = online == args.cpus - 1
        print(f"[xnu] {'PASS' if smp_ok else 'FAIL'}: {online} of {args.cpus - 1} secondary CPUs entered EL1")
        ok = ok and smp_ok
    if args.kext or args.smmuv3:
        checks = kext_checks(log, args.nvme is not None) if args.kext else []
        if args.smmu_abort_test:
            checks = checks[:1]  # the kext runs; the NVMe bring-up must fail instead
        checks += smmu_checks(log, args.smmu_abort_test) if args.smmuv3 else []
        checks += display_checks(log, not args.no_gop) if args.kext else []
        checks += usb_checks(log) if args.usb_loopback else []
        for passed, what in checks:
            print(f"[xnu] {'PASS' if passed else 'FAIL'}: {what}")
            ok = ok and passed
        panics = log.count("panic(cpu")
        print(f"[xnu] {'PASS' if panics == 0 else 'FAIL'}: {panics} kernel panics")
        ok = ok and panics == 0
    if args.gic_relay:
        relayed = len(re.findall(r"G8 GIC relay cpu=\S+ on", log))
        relay_ok = relayed == args.cpus
        print(f"[xnu] {'PASS' if relay_ok else 'FAIL'}: GIC relay on for {relayed} of {args.cpus} CPUs")
        # the root-device wait comes after many timed sleeps: it needs the relayed timer FIQ
        waited = "Waiting on <dict" in log
        print(f"[xnu] {'PASS' if waited else 'FAIL'}: root-device wait {'reached' if waited else 'not reached'}")
        ok = ok and relay_ok and waited
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
