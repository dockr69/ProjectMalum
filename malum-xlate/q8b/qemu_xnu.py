#!/usr/bin/env python3
"""Stage 1b host test: boot the real translated vma2 kernelcache through the Q8B UEFI loader and EL2
stub under QEMU virt (edk2 at EL2), with the q8b_dt.py "qemu" DeviceTree profile.

This exercises everything the board run needs except GENI and SC8280XP addresses: bundle placement
from the UEFI memory map, TrustCache below the kernel, DT and boot_args fixups (phys_base, CNTFRQ),
ExitBootServices, the EL2 -> EL1 entry and (default) the serial relay the Q8B depends on. Inputs come
from the documented pipeline (see make_bundle.py). Prints the serial log; exit status 0 means XNU's
version banner appeared.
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


QEMU_AFF1_VCPUS = 113  # q8b_dt.py profile qemu-aff1: vCPU 16n has MPIDR n << 8 for n = 0..7


def qemu_ram_gib(min_phys: int) -> int:
    """QEMU virt RAM starts at 1 GiB. Above min_phys it must hold the 0xBC000000-byte managed range, the
    32 MiB placement alignment and edk2's own allocations at the top of RAM (1 GiB of slack)."""
    return max(4, (min_phys + 0x140000000 - 0x40000000 + (1 << 30) - 1) >> 30)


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
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument("--llvm-bin", type=Path)
    ap.add_argument("--keep", type=Path, help="copy the work directory (serial log, ESP without bundle) here")
    args = ap.parse_args()
    args.gic_relay = args.gic_relay or args.ds0
    kernel = bytearray(args.kernel.read_bytes())
    if args.ds0:
        q8b_kernel.patch_emulate_ds0(kernel)

    with tempfile.TemporaryDirectory(prefix="malum-q8b-xnu-") as tmp:
        work = Path(tmp)
        out = work / "build"
        out.mkdir()
        clang = build_q8b.find_tool("clang", args.llvm_bin)
        el2_elf, el2_bin = build_q8b.build_stub(out, clang, build_q8b.find_tool("llvm-objcopy", args.llvm_bin))
        efi = build_q8b.build_loader(out, clang, build_q8b.find_tool("lld-link", args.llvm_bin), args.min_phys)
        bundle = make_bundle.make_bundle(el2_elf=el2_elf.read_bytes(), el2_bin=el2_bin.read_bytes(),
                                         kernel=bytes(kernel), stock_dt=args.dt.read_bytes(),
                                         trustcache=make_bundle.trustcache_blob(args.trustcache),
                                         profile="qemu-aff1" if args.aff1 else "qemu", console=args.console,
                                         pauth_off=not args.keep_pauth,
                                         cpus=args.cpus, gic_relay="force" if args.gic_relay else None)
        esp = work / "esp"
        (esp / "EFI" / "BOOT").mkdir(parents=True)
        (esp / "malum").mkdir()
        shutil.copyfile(efi, esp / "EFI" / "BOOT" / "BOOTAA64.EFI")
        (esp / "malum" / "bundle.bin").write_bytes(bundle)
        qemu_smoke.TIMEOUT_S = args.timeout
        # edk2 passes its DTB, which gate G8 reads, only without ACPI: --gic-relay sees DS = 1, --ds0 nothing
        log, _ = qemu_smoke.run_qemu(esp, work, expect_exit=False, cpu=args.cpu,
                                     acpi=not args.gic_relay or args.ds0,
                                     mem=f"{qemu_ram_gib(args.min_phys)}G", smp=QEMU_AFF1_VCPUS if args.aff1 else args.cpus)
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
