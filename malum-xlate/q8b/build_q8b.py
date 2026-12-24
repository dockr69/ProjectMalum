#!/usr/bin/env python3
"""Build the Q8B UEFI loader (BOOTAA64.EFI) and the TARGET_Q8B EL2 stub.

Needs LLVM clang, ld.lld, lld-link and llvm-objcopy. They are looked up in --llvm-bin, then $LLVM_BIN,
then PATH (Homebrew installs clang keg-only: pass its bin directory, e.g. `brew --prefix llvm`/bin).

The stub is linked at two bases and the flat binaries must match byte for byte: the loader places it
at an address only known at run time, so any absolute address in it would be a latent bug.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
from pathlib import Path

Q8B_DIR = Path(__file__).resolve().parent
XLATE_DIR = Q8B_DIR.parent
STUB_BASES = (0x40080000, 0x8A5C3000)
WARN = ["-Wall", "-Wextra", "-Werror"]


def find_tool(name: str, llvm_bin: Path | None) -> str:
    for d in (llvm_bin, Path(os.environ["LLVM_BIN"]) if os.environ.get("LLVM_BIN") else None):
        if d and (d / name).is_file():
            return str(d / name)
    found = shutil.which(name)
    if not found:
        raise SystemExit(f"{name} not found; pass --llvm-bin or set LLVM_BIN")
    return found


def run(cmd: list[str]) -> None:
    subprocess.run(cmd, check=True)


def build_stub(out: Path, clang: str, objcopy: str, defines: tuple[str, ...] = ()) -> tuple[Path, Path]:
    """defines: extra -D flags: MQ8B_TEST_* (QEMU only, never for the board), MQ8B_IDLE_DIAG (--idle-diag)."""
    bins = []
    for base in STUB_BASES:
        elf = out / f"malum_el2_q8b_{base:x}.elf"
        run([clang, "--target=aarch64-none-elf", "-ffreestanding", "-nostdlib", "-Os", *WARN,
             # the stub runs with its MMU off, where an unaligned access faults
             "-march=armv8.2-a", "-mgeneral-regs-only", "-mstrict-align", "-DTARGET_Q8B", *(f"-D{d}" for d in defines),
             f"-I{XLATE_DIR}",
             "-fuse-ld=lld", "-Wl,--build-id=none", "-Wl,--fatal-warnings",
             f"-Wl,--defsym=MALUM_EL2_BASE={base:#x}", f"-Wl,-T,{XLATE_DIR / 'malum_el2.ld'}",
             str(XLATE_DIR / "malum_el2.S"), str(XLATE_DIR / "malum_el2.c"), str(Q8B_DIR / "q8b_fbcon.c"),
             str(Q8B_DIR / "q8b_vgic.c"),
             "-o", str(elf)])
        binary = elf.with_suffix(".bin")
        run([objcopy, "-O", "binary", str(elf), str(binary)])
        bins.append((elf, binary))
    if bins[0][1].read_bytes() != bins[1][1].read_bytes():
        raise SystemExit("EL2 stub differs between link bases: it contains an absolute address")
    elf, binary = out / "malum_el2_q8b.elf", out / "malum_el2_q8b.bin"
    shutil.copyfile(bins[0][0], elf)
    shutil.copyfile(bins[0][1], binary)
    print(f"[Q8B] EL2 stub {binary} ({binary.stat().st_size} bytes, position-independent)")
    return elf, binary


def build_efi(out: Path, clang: str, lld_link: str, sources: list[str], name: str,
              subsystem: str = "efi_application", defines: tuple[str, ...] = ()) -> Path:
    """A freestanding PE/COFF UEFI image from sources in this directory."""
    flags = ["--target=aarch64-unknown-windows", "-ffreestanding", "-fno-stack-protector", "-fno-builtin",
             "-std=c11", "-Os", *WARN, *(f"-D{d}" for d in defines)]
    objs = []
    for src in sources:
        obj = out / (Path(src).stem + ".obj")
        run([clang, *flags, "-c", str(Q8B_DIR / src), "-o", str(obj)])
        objs.append(str(obj))
    efi = out / name
    run([lld_link, "/nologo", f"/subsystem:{subsystem}", "/entry:efi_main", "/nodefaultlib",
         "/machine:arm64", f"/out:{efi}", *objs])
    return efi


def build_loader(out: Path, clang: str, lld_link: str, min_phys: int = 0, test_eth_id: int = 0,
                 test_eth_bar0: int = 1, test_late_ds: bool = False) -> Path:
    """min_phys, test_*: QEMU-only test hooks (MQ8B_TEST_*); never set for the board."""
    defines = ((f"MQ8B_TEST_MIN_PHYS={min_phys:#x}ULL",) if min_phys else ()) + \
        ((f"MQ8B_TEST_ETH_ID={test_eth_id:#x}U", f"MQ8B_TEST_ETH_BAR0={test_eth_bar0}U") if test_eth_id else ()) + \
        (("MQ8B_TEST_LATE_DS",) if test_late_ds else ())
    efi = build_efi(out, clang, lld_link, ["efi_loader.c", "efi_out.c", "efi_gop.c", "efi_pci.c", "efi_rproc.c",
                                           "efi_reserve.c",
                                           "q8b_layout.c", "efi_jump.S"], "BOOTAA64.EFI", defines=defines)
    print(f"[Q8B] UEFI loader {efi} ({efi.stat().st_size} bytes)")
    return efi


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--llvm-bin", type=Path, help="directory with clang, lld-link and llvm-objcopy")
    ap.add_argument("--out", type=Path, default=Path("build/q8b"), help="output directory (default build/q8b)")
    ap.add_argument("--idle-diag", action="store_true",
                    help="diagnostic EL2 stub: reports the timer and GIC state when XNU idles and no timer arrives")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    clang = find_tool("clang", args.llvm_bin)
    build_stub(args.out, clang, find_tool("llvm-objcopy", args.llvm_bin),
               ("MQ8B_IDLE_DIAG",) if args.idle_diag else ())
    build_loader(args.out, clang, find_tool("lld-link", args.llvm_bin))


if __name__ == "__main__":
    main()
