#!/usr/bin/env python3
"""Stage 1a acceptance test: run the Q8B loader and EL2 stub under QEMU virt with edk2 at EL2.

Two boots from a host directory exposed as a FAT disk:
  probe  no bundle: the loader must report the gates, write \\malum\\probe.txt and \\malum\\fw.dtb.
  boot   bundle with qemu_payload.S as the kernel: loader -> ExitBootServices -> EL2 stub -> EL1
         payload, which reports boot_args through stub breadcrumbs and powers off via PSCI.

QEMU has no GENI UART, so the stub console is PL011 here; the GENI path needs the board (Stage 1b).
Needs qemu-system-aarch64 with edk2-aarch64-code.fd/edk2-arm-vars.fd (set MALUM_EDK2_DIR if they are
not in <qemu prefix>/share/qemu) and the LLVM tools build_q8b.py needs. Exit status 0 means every
check passed; each check is printed.
"""
from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

Q8B_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(Q8B_DIR))

import build_q8b  # noqa: E402
import q8b_bundle  # noqa: E402

PL011 = 0x09000000
PL031 = 0x09010000  # QEMU virt RTC; its 4 KiB page stands in for the APSS watchdog (offset 0x8 is RTCLR)
TIMEOUT_S = 120


def edk2_dir() -> Path:
    import os
    if os.environ.get("MALUM_EDK2_DIR"):
        return Path(os.environ["MALUM_EDK2_DIR"])
    qemu = shutil.which("qemu-system-aarch64")
    if not qemu:
        raise SystemExit("qemu-system-aarch64 not found")
    return Path(qemu).resolve().parent.parent / "share" / "qemu"


def fat_image(esp: Path, work: Path) -> Path | None:
    """The ESP as a real FAT image (mtools), or None without mtools. QEMU's vvfat (fat:rw:) loses files the
    guest writes once the loader is larger than 16 KiB (seen with QEMU 10.2: \\malum\\probe.txt vanished)."""
    if not (shutil.which("mformat") and shutil.which("mcopy")):
        print("[smoke] mtools not found: using QEMU's vvfat, which can lose files the loader writes")
        return None
    img = work / "esp.img"
    with img.open("wb") as f:
        f.truncate(64 << 20)
    subprocess.run(["mformat", "-i", str(img), "-F", "::"], check=True, capture_output=True)
    for entry in esp.iterdir():
        subprocess.run(["mcopy", "-i", str(img), "-s", "-Q", str(entry), "::/"], check=True, capture_output=True)
    return img


def qemu_command(esp: Path, work: Path, img: Path | None = None, acpi: bool = True, cpu: str = "cortex-a76",
                 mem: str = "4G", smp: int = 1, extra: tuple[str, ...] = (), machine: str = "", ramfb: bool = True,
                 el2: bool = True) -> list[str]:
    """The QEMU virt + edk2 command line; boots esp (or the FAT image img) and copies fresh edk2 vars to work."""
    fw = edk2_dir()
    drive = f"file={img},format=raw" if img else f"file=fat:rw:{esp},format=raw"
    vars_fd = work / "vars.fd"
    shutil.copyfile(fw / "edk2-arm-vars.fd", vars_fd)
    virt = "virt,virtualization=on" if el2 else "virt,virtualization=off"
    return ["qemu-system-aarch64", "-M", virt + ",gic-version=3" + ("" if acpi else ",acpi=off") + machine,
            "-cpu", cpu, "-smp", str(smp), "-m", mem, "-nographic", "-no-reboot",
            *(("-device", "ramfb") if ramfb else ()),
            "-drive", f"if=pflash,format=raw,readonly=on,file={fw / 'edk2-aarch64-code.fd'}",
            "-drive", f"if=pflash,format=raw,file={vars_fd}",
            "-drive", f"{drive},if=none,id=esp", "-device", "virtio-blk-pci,drive=esp", *extra]


def run_qemu(esp: Path, work: Path, expect_exit: bool, acpi: bool = True, cpu: str = "cortex-a76",
             mem: str = "4G", smp: int = 1, writable_esp: bool = False,
             extra: tuple[str, ...] = (), machine: str = "", ramfb: bool = True,
             el2: bool = True) -> tuple[str, int | None]:
    """writable_esp: boot from a FAT image and copy its \\malum directory back into esp afterwards.
    machine: extra -M virt options, e.g. ",iommu=smmuv3". ramfb: offer QEMU's ramfb, which edk2 drives as the GOP."""
    img = fat_image(esp, work) if writable_esp else None
    cmd = qemu_command(esp, work, img, acpi=acpi, cpu=cpu, mem=mem, smp=smp, extra=extra, machine=machine,
                       ramfb=ramfb, el2=el2)
    try:
        r = subprocess.run(cmd, stdin=subprocess.DEVNULL, capture_output=True, timeout=TIMEOUT_S)
        out, rc = r.stdout.decode("utf-8", "replace"), r.returncode
    except subprocess.TimeoutExpired as e:
        out, rc = e.stdout.decode("utf-8", "replace") if e.stdout else "", None
        if expect_exit:
            out += "\n[smoke] QEMU did not exit within the timeout\n"
    if img:
        subprocess.run(["mcopy", "-i", str(img), "-s", "-o", "-n", "-Q", "::/malum", str(esp)],
                       check=True, capture_output=True)
    return out, rc


class Checks:
    def __init__(self) -> None:
        self.failed = 0

    def check(self, ok: bool, what: str) -> None:
        print(f"[smoke] {'PASS' if ok else 'FAIL'} {what}")
        self.failed += not ok


def hexval(pattern: str, text: str) -> int | None:
    m = re.search(pattern, text)
    return int(m.group(1), 16) if m else None


def crumb(text: str, ident: int) -> tuple[int, int] | None:
    m = re.search(rf"\[BREADCRUMB\] id=0x0*{ident:x} a0=(0x[0-9a-f]+) a1=(0x[0-9a-f]+)", text)
    return (int(m.group(1), 16), int(m.group(2), 16)) if m else None


def probe_run(esp: Path, work: Path, c: Checks) -> None:
    # edk2 publishes the DTB configuration table only when it has no ACPI tables to offer.
    disk = work / "nvme.img"  # gate G10: one NVMe controller, as edk2 enumerates it (QEMU vendor 0x1b36)
    with disk.open("wb") as f:
        f.truncate(64 << 20)
    nvme = ("-drive", f"if=none,id=nvm,file={disk},format=raw", "-device", "nvme,serial=malum,drive=nvm")
    out, _ = run_qemu(esp, work, expect_exit=False, acpi=False, writable_esp=True, extra=nvme)
    (work / "probe-serial.log").write_text(out)
    c.check("[Q8B] G1 CurrentEL=2 PASS" in out, "probe: loader runs at EL2 under edk2")
    c.check("TGran16=1 PASS" in out or "TGran16=2 PASS" in out, "probe: TGran16 reported")
    c.check("[Q8B] G5 largest conventional region" in out, "probe: memory map summary")
    c.check((esp / "malum" / "probe.txt").is_file(), "probe: \\malum\\probe.txt written")
    dtb = esp / "malum" / "fw.dtb"
    c.check(dtb.is_file() and dtb.read_bytes()[:4] == b"\xd0\x0d\xfe\xed", "probe: \\malum\\fw.dtb is an FDT")
    # QEMU virt without secure=on has a GIC with one security state, so the gate must pass
    c.check("G8 GICD_CTLR=" in out and "at 0x0000000008000000 DS=1 PASS" in out,
            "probe: G8 finds the GICv3 distributor in the DTB and reads DS=1")
    c.check(re.search(r"\[Q8B\] G10 NVMe [0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7] 1b36:[0-9a-f]{4} BAR0=0x[0-9a-f]+ "
                      r"size=0x0*[1-9a-f][0-9a-f]* xlat=0x0+\r?\n", out) is not None,
            "probe: G10 lists the QEMU NVMe controller with its BAR0")
    c.check("[Q8B] G10 no TC956x Ethernet enumerated by UEFI" in out, "probe: G10 finds no TC956x on QEMU virt")
    c.check(re.search(r"\[Q8B\] G10 PCI [0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7] 1b36:0010 class 010802", out)
            is not None, "probe: the G10 census lists every function UEFI enumerated (QEMU NVMe 1b36:0010)")
    c.check(re.search(r"\[Q8B\] G10 PCI [0-9a-f]{4}:00:00\.0 1b36:0008 class 060000", out) is not None,
            "probe: the G10 census lists the host bridge too (1b36:0008)")
    # virt without iommu= has no SMMU; on the board G9 reads MMIO, so probe.txt must hold G8 before it
    c.check("[Q8B] G9 not checked: no SMMU in the firmware DTB" in out, "probe: G9 finds no SMMU on QEMU virt")
    saved = (esp / "malum" / "probe.txt").read_text("utf-8", "replace") if (esp / "malum" / "probe.txt").is_file() else ""
    c.check(-1 < saved.find("[Q8B] G8 ") < saved.find("[Q8B] G9 "), "probe: probe.txt has the G8 line before G9")
    c.check("[Q8B] G11 not checked: no Adreno in the firmware DTB" in out, "probe: G11 finds no Adreno on QEMU virt")
    c.check(-1 < saved.find("[Q8B] G9 ") < saved.find("[Q8B] G11 "), "probe: probe.txt has the G9 line before G11")
    c.check("[Q8B] G12 not checked: no DWC3 in the firmware DTB" in out, "probe: G12 finds no DWC3 on QEMU virt")
    c.check(-1 < saved.find("[Q8B] G11 ") < saved.find("[Q8B] G12 "), "probe: probe.txt has the G11 line before G12")


def boot_run(esp: Path, work: Path, payload: bytes, el2: tuple[Path, Path], c: Checks) -> None:
    mem_size = q8b_bundle.DEFAULT_MEM_SIZE
    bundle = q8b_bundle.build(el2_elf=el2[0].read_bytes(), el2_bin=el2[1].read_bytes(), kernel=payload,
                              entry_offset=0, console=f"pl011:{PL011:#x}", mem_size=mem_size,
                              cmdline="-v serial=3", watchdog=f"disable:{PL031:#x}")
    (esp / "malum" / "bundle.bin").write_bytes(bundle)
    out, rc = run_qemu(esp, work, expect_exit=True, writable_esp=True)
    (work / "boot-serial.log").write_text(out)

    phys = hexval(r"G5 PASS managed range (0x[0-9a-f]+)", out)
    ba_pa = hexval(r" boot_args (0x[0-9a-f]+)", out)
    gop = re.search(r"GOP: (\d+)x(\d+) .* base=(0x[0-9a-f]+)", out)
    c.check(phys is not None, "boot: loader placed the managed range")
    if phys is not None:
        align = q8b_bundle.PHYS_ALIGN
        c.check((phys - q8b_bundle.DEFAULT_VIRT_BASE) % align == 0, "boot: phys_base == virt_base mod 32 MiB")
    c.check(re.search(r"EL2 stub after ExitBootServices: CurrentEL=0x0*2\b", out) is not None,
            "boot: EL2 stub entered at EL2 after ExitBootServices")
    c.check(re.search(r"G7 watchdog EN=0x[0-9a-f]+ STS=0x[0-9a-f]+ BARK=0x[0-9a-f]+ BITE=0x[0-9a-f]+ "
                      r"-> disabled, EN=0x0+\n", out.replace("\r", "")) is not None,
            "boot: watchdog reported and disabled (PL031 as stand-in MMIO)")
    c.check("[Q8B] G10 no NVMe controller enumerated by UEFI" in out, "boot: G10 without NVMe hands none to XNU")
    c.check("[Q8B] G10 no TC956x Ethernet enumerated by UEFI" in out, "boot: G10 without TC956x hands none to XNU")
    c.check("[Q8B-EL2] G11 not checked: no gpucc in the firmware DTB" in out,
            "boot: stub G11 skips the GDSC reads without a gpucc node (QEMU)")
    c.check("G6 screen console on" in out or "GOP: none" in out, "boot: screen console follows the GOP")
    c.check("[Q8B-PAYLOAD] EL1 entry, CurrentEL=1" in out, "boot: payload entered at EL1")
    c.check(crumb(out, 0x51) == (phys, mem_size), "boot: boot_args physBase and memSize")
    top = crumb(out, 0x52)
    c.check(top is not None and ba_pa is not None and top[1] == ba_pa and phys is not None
            and top[0] > ba_pa and (top[0] - phys) % 0x400000 == 0,
            "boot: x0 is the boot_args PA and topOfKernelData is a 4 MiB-aligned offset past it")
    video = crumb(out, 0x53)
    if gop:
        c.check(video == (int(gop.group(3), 16), 1), "boot: Video base/display from GOP")
        c.check(crumb(out, 0x54) == (int(gop.group(1)), int(gop.group(2))), "boot: Video width/height")
    else:
        c.check(video == (0, 0), "boot: no GOP, Video display off")
    c.check("[EL2] PSCI SYSTEM_OFF" in out and rc == 0, "boot: PSCI SYSTEM_OFF relayed, QEMU exited cleanly")
    c.check("[Q8B] G1a starting qebspil" in out and "[Q8B] G1a qebspil resident" in out,
            "boot: G1a starts \\malum\\qebspilaa64.efi as a driver (QEMU stand-in)")
    c.check("[QEBSPIL-STANDIN] read \\firmware\\standin.txt: fw-ok" in out,
            "boot: G1a the driver reads \\firmware from the boot volume via its LoadedImage->DeviceHandle")
    c.check("[Q8B] G5 0 /reserved-memory regions excluded" in out, "boot: G5 QEMU's DTB reserves no memory")


# QEMU cannot present the TC956x (1179:0220); build_loader(test_eth_id=) takes a modern virtio-rng-pci
# function instead, which has a 32-bit memory BAR1 and a 64-bit memory BAR4. Two functions of one slot stand in
# for eMAC0 and eMAC1.
ETH_STANDIN_ID = 0x10441AF4
ETH_STANDIN = ("-device", "virtio-rng-pci,disable-legacy=on,addr=0x5.0x0,multifunction=on",
               "-device", "virtio-rng-pci,disable-legacy=on,addr=0x5.0x1")

# The TC956x's BARs are 64-bit, and UEFI's GetBarAttributes counts such a BAR once although it takes two
# registers. An NVMe controller with its MSI-X table in BAR4 behind a 64-bit BAR0 has that layout.
ETH_STANDIN64_ID = 0x00101B36
ETH_STANDIN64 = ("-device", "nvme,serial=bars,msix-exclusive-bar=on,addr=0x5.0x0")


def trial_run(esp: Path, work: Path, c: Checks) -> None:
    """\\malum\\trial.bin (here the only good bundle) is started and is gone from the volume before it runs."""
    good, trial = esp / "malum" / "bundle.bin", esp / "malum" / "trial.bin"
    trial.write_bytes(good.read_bytes())
    good.write_bytes(b"not a bundle")
    dsp = esp / "malum" / "trial-dsp.efi"
    shutil.copyfile(work / "build" / "qebspil_standin.efi", dsp)
    out, _ = run_qemu(esp, work, expect_exit=True, writable_esp=True)
    c.check("G1a qebspil resident" in out, "trial: \\malum\\trial-dsp.efi is started with it")
    c.check("trial bundle: started this once" in out, "trial: the trial bundle is taken first")
    c.check("ExitBootServices" in out or "payload" in out.lower(), "trial: it boots")
    left = subprocess.run(["mdir", "-b", "-i", str(work / "esp.img"), "::/malum"], capture_output=True, text=True).stdout
    c.check("bundle.bin" in left and "trial.bin" not in left, "trial: deleted, the next start takes bundle.bin")
    good.write_bytes(trial.read_bytes())
    trial.unlink()
    out, _ = run_qemu(esp, work, expect_exit=True, writable_esp=True)
    c.check("G1a skipped" in out and "qebspil resident" not in out, "trial: not with bundle.bin")
    dsp.unlink()


def eth64_run(esp: Path, work: Path, c: Checks) -> None:
    """Gate G10 Ethernet finds BAR4 behind a 64-bit BAR0."""
    out, _ = run_qemu(esp, work, expect_exit=True, writable_esp=True, extra=ETH_STANDIN64)
    (work / "eth64-serial.log").write_text(out)
    c.check(re.search(r"\[Q8B\] G10 Ethernet [0-9a-f]{4}:[0-9a-f]{2}:05\.0 1b36:0010 "
                      r"BAR0=0x[0-9a-f]+ size=0x0*2000 xlat=0x0+ BAR4=0x[0-9a-f]+ size=0x0*[1-9a-f][0-9a-f]* "
                      r"xlat=0x0+ -> handed to XNU", out) is not None,
            "eth64: G10 finds BAR4 behind a 64-bit BAR0")


def eth_run(esp: Path, work: Path, c: Checks) -> None:
    """Gate G10 Ethernet with a loader built for the stand-in (esp holds a bundle): both functions listed with
    BAR1 and BAR4 cross-checked against config space, and each enabled for XNU."""
    out, rc = run_qemu(esp, work, expect_exit=True, writable_esp=True, extra=ETH_STANDIN)
    (work / "eth-serial.log").write_text(out)
    for fn in (0, 1):
        c.check(re.search(rf"\[Q8B\] G10 Ethernet [0-9a-f]{{4}}:[0-9a-f]{{2}}:05\.{fn} 1af4:1044 "
                          r"BAR1=0x[0-9a-f]+ size=0x0*1000 xlat=0x0+ BAR4=0x[0-9a-f]+ size=0x0*[1-9a-f][0-9a-f]* "
                          r"xlat=0x0+ -> handed to XNU \(memory \+ bus master on\)\r?\n", out) is not None,
                f"eth: G10 lists stand-in function {fn} with BAR1 and BAR4 and enables it")
    c.check("[Q8B] G10 no TC956x Ethernet" not in out, "eth: G10 does not report the stand-in as missing")
    c.check("[EL2] PSCI SYSTEM_OFF" in out and rc == 0, "eth: the payload still boots and powers off")


def el1_run(esp: Path, work: Path, c: Checks) -> None:
    """UEFI at EL1, as Radxa's firmware runs it under Gunyah: the loader must still boot (EL2 is handed over at
    ExitBootServices there), and with no EL2 after it (QEMU hands none over) power the machine off cleanly."""
    out, rc = run_qemu(esp, work, expect_exit=True, writable_esp=True, el2=False)
    (work / "el1-serial.log").write_text(out)
    c.check("[Q8B] G1 CurrentEL=1 (EL1 under the firmware's hypervisor" in out, "el1: G1 accepts EL1 before EBS")
    c.check("gate G1 or G2 failed" not in out, "el1: the loader does not stop at G1")
    c.check("exiting boot services" in out, "el1: the loader reaches ExitBootServices")
    c.check("[Q8B] G1a skipped: no \\malum\\qebspilaa64.efi" in out, "el1: G1a without qebspil is skipped")
    c.check("[EL2]" not in out and "[Q8B-EL2]" not in out, "el1: the EL2 stub is not entered without EL2")
    c.check(rc == 0, "el1: the loader powers the machine off (ResetSystem), QEMU exited cleanly")


def late_ds_run(esp: Path, work: Path, payload: bytes, el2: tuple[Path, Path], c: Checks) -> None:
    """Gate G8 read only after ExitBootServices, as under Radxa's BIOS, with DS taken as 0 (loader test hook)."""
    bundle = q8b_bundle.build(el2_elf=el2[0].read_bytes(), el2_bin=el2[1].read_bytes(), kernel=payload,
                              entry_offset=0, console=f"pl011:{PL011:#x}", mem_size=q8b_bundle.DEFAULT_MEM_SIZE,
                              cmdline="-v serial=3", gic_relay="auto:0x80a0000:0xf60000")
    (esp / "malum" / "bundle.bin").write_bytes(bundle)
    out, rc = run_qemu(esp, work, expect_exit=True, writable_esp=True, acpi=False)
    (work / "late-ds-serial.log").write_text(out)
    c.check("[Q8B] G8 GIC relay off (bundle: auto, DS unknown so far)" in out, "late DS: unknown before ExitBootServices")
    c.check(re.search(r"\[Q8B-EL2\] G8 GIC relay cpu=0x0+ on, .*\(Group 1 only\)", out) is not None,
            "late DS: the relay is on after ExitBootServices")
    c.check("[EL2] PSCI SYSTEM_OFF" in out and rc == 0, "late DS: the payload still boots and powers off")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--llvm-bin", type=Path)
    ap.add_argument("--keep", type=Path, help="copy the work directory (serial logs, ESP) here")
    args = ap.parse_args()
    c = Checks()
    with tempfile.TemporaryDirectory(prefix="malum-q8b-smoke-") as tmp:
        work = Path(tmp)
        out = work / "build"
        out.mkdir()
        clang = build_q8b.find_tool("clang", args.llvm_bin)
        el2 = build_q8b.build_stub(out, clang, build_q8b.find_tool("llvm-objcopy", args.llvm_bin))
        efi = build_q8b.build_loader(out, clang, build_q8b.find_tool("lld-link", args.llvm_bin))
        c.check(b".linux\0\0" in efi.read_bytes()[:0x400], "loader: has the .linux section Radxa's BIOS hands EL2 over to")
        payload_elf = out / "qemu_payload.elf"
        subprocess.run([clang, "--target=aarch64-none-elf", "-nostdlib", "-fuse-ld=lld", "-Wl,-Ttext=0", "-Wl,--image-base=0",
                        "-Wl,--build-id=none", str(Q8B_DIR / "qemu_payload.S"), "-o", str(payload_elf)],
                       check=True)
        subprocess.run([build_q8b.find_tool("llvm-objcopy", args.llvm_bin), "-O", "binary", str(payload_elf),
                        str(out / "qemu_payload.bin")], check=True)

        esp = work / "esp"
        (esp / "EFI" / "BOOT").mkdir(parents=True)
        (esp / "malum").mkdir()
        shutil.copyfile(efi, esp / "EFI" / "BOOT" / "BOOTAA64.EFI")
        probe_run(esp, work, c)
        standin = build_q8b.build_efi(out, clang, build_q8b.find_tool("lld-link", args.llvm_bin),
                                      ["qebspil_standin.c"], "qebspil_standin.efi", "efi_boot_service_driver")
        shutil.copyfile(standin, esp / "malum" / "qebspilaa64.efi")
        (esp / "firmware").mkdir()
        (esp / "firmware" / "standin.txt").write_bytes("fw-ok".encode("utf-16-le"))
        boot_run(esp, work, (out / "qemu_payload.bin").read_bytes(), el2, c)
        (esp / "malum" / "qebspilaa64.efi").unlink()
        trial_run(esp, work, c)
        el1_run(esp, work, c)
        (out / "eth").mkdir()
        eth_efi = build_q8b.build_loader(out / "eth", clang, build_q8b.find_tool("lld-link", args.llvm_bin),
                                         test_eth_id=ETH_STANDIN_ID)
        shutil.copyfile(eth_efi, esp / "EFI" / "BOOT" / "BOOTAA64.EFI")
        eth_run(esp, work, c)
        eth_efi = build_q8b.build_loader(out / "eth", clang, build_q8b.find_tool("lld-link", args.llvm_bin),
                                         test_eth_id=ETH_STANDIN64_ID, test_eth_bar0=0)
        shutil.copyfile(eth_efi, esp / "EFI" / "BOOT" / "BOOTAA64.EFI")
        eth64_run(esp, work, c)
        late_efi = build_q8b.build_loader(out / "eth", clang, build_q8b.find_tool("lld-link", args.llvm_bin),
                                          test_late_ds=True)
        shutil.copyfile(late_efi, esp / "EFI" / "BOOT" / "BOOTAA64.EFI")
        late_ds_run(esp, work, (out / "qemu_payload.bin").read_bytes(), el2, c)
        if args.keep:
            shutil.copytree(work, args.keep, dirs_exist_ok=True)
    print(f"[smoke] {'ALL PASSED' if not c.failed else f'{c.failed} CHECK(S) FAILED'}")
    return 1 if c.failed else 0


if __name__ == "__main__":
    sys.exit(main())
