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
up and attach a network interface (no USB hardware is involved). --usb-host builds the kext's USB host for QEMU:
it drives a qemu-xhci with a keyboard and a mouse and must publish both as IOHIDDevices.
"""
from __future__ import annotations

import argparse
import dataclasses
import os
import re
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

Q8B_DIR = Path(__file__).resolve().parent
sys.path.insert(0, str(Q8B_DIR))

import build_q8b  # noqa: E402
import make_bundle  # noqa: E402
import q8b_kernel  # noqa: E402
import qemu_smoke  # noqa: E402


QEMU_SMMUV3 = 0x09050000  # QEMU hw/arm/virt.c base_memmap[VIRT_SMMU], with -M virt,iommu=smmuv3
QEMU_AFF1_VCPUS = 113  # q8b_dt.py profile qemu-aff1: vCPU 16n has MPIDR n << 8 for n = 0..7


def qemu_ram_gib(min_phys: int, mem_size: int = make_bundle.qb.DEFAULT_MEM_SIZE) -> int:
    """QEMU virt RAM starts at 1 GiB. Above min_phys it must hold the managed range (mem_size), the
    32 MiB placement alignment and edk2's own allocations at the top of RAM (1 GiB of slack)."""
    return max(4, (min_phys + mem_size + 0x44000000 + (1 << 30) - 1) >> 30)


def nvme_args(image: Path | None) -> tuple[str, ...]:
    if image is None:
        return ()
    return ("-drive", f"if=none,id=nvm,format=raw,file={image.resolve()}", "-device", "nvme,serial=malum,drive=nvm")


class SerialScript:
    """Answers the serial console: steps are "PATTERN=>LINE"; each sends LINE + CR once, in order, when
    PATTERN appears in the output after the previous step's match. Once every step has fired, `until`
    (if given) appearing in the output that follows sets done."""

    def __init__(self, steps: list[str], until: str | None) -> None:
        self.steps = []
        for step in steps:
            pattern, sep, line = step.partition("=>")
            if not sep or not pattern:
                raise ValueError(f"serial step {step!r} is not PATTERN=>LINE")
            self.steps.append((pattern, line))
        self.until = until
        self.buf = ""
        self.done = False

    def feed(self, text: str) -> list[str]:
        self.buf += text
        out = []
        while self.steps:
            pattern, line = self.steps[0]
            at = self.buf.find(pattern)
            if at < 0:
                break
            self.buf = self.buf[at + len(pattern):]
            self.steps.pop(0)
            out.append(line + "\r")
        if not self.steps and self.until is not None and self.until in self.buf:
            self.done = True
        return out


class HidKick:
    """For --usb-host: once both HID devices are published, presses a key and moves the mouse through the QEMU
    monitor (UNIX socket), so the interrupt-IN path delivers reports; done once both report."""

    def __init__(self, monitor: Path) -> None:
        self.monitor = monitor
        self.buf = ""
        self.kicked = False
        self.done = False

    def feed(self, text: str) -> None:
        self.buf += text
        if not self.kicked and self.buf.count("[MALUM-USB] Published native IOHIDDevice") >= 2:
            self.kicked = True
            time.sleep(1.0)  # the interrupt-IN transfers are armed right after publishing
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as mon:
                mon.connect(str(self.monitor))
                for cmd in ("sendkey a", "mouse_move 20 10", "sendkey b", "mouse_move -5 5"):
                    mon.sendall(cmd.encode() + b"\n")
                    time.sleep(0.3)
        if self.buf.count("first HID report") >= 2 and "published after root is chosen" in self.buf:
            self.done = True


def run_interactive(cmd: list[str], script: SerialScript, timeout: int, live_log: Path,
                    kick: HidKick | None = None) -> str:
    """Runs QEMU with the serial console on a pipe: the output goes to live_log as it arrives (long userland
    boots), script answers prompts, and the run ends at script.done or after timeout seconds."""
    proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    os.set_blocking(proc.stdout.fileno(), False)
    log = []
    deadline = time.monotonic() + timeout
    with live_log.open("w") as live:
        while not script.done and not (kick and kick.done) and time.monotonic() < deadline and proc.poll() is None:
            ready, _, _ = select.select([proc.stdout], [], [], 1.0)
            data = proc.stdout.read() if ready else b""
            if not data:
                continue
            text = data.decode("utf-8", "replace")
            log.append(text)
            live.write(text)
            live.flush()
            if kick:
                kick.feed(text)
            for line in script.feed(text):
                time.sleep(0.5)  # let the shell finish drawing its prompt
                proc.stdin.write(line.encode())
                proc.stdin.flush()
    if proc.poll() is None:
        proc.kill()
    rest = proc.communicate()[0] or b""
    return "".join(log) + rest.decode("utf-8", "replace")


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


def usb_host_args(work: Path) -> tuple[str, ...]:
    """qemu-xhci with a keyboard, a hub with the mouse behind it (the board's USB-A ports sit behind a hub) and a
    16 MiB USB stick (a blank raw image in the work directory)."""
    stick = work / "usb-stick.img"
    with stick.open("wb") as f:
        f.truncate(16 << 20)
    return ("-device", "qemu-xhci,id=xhci", "-device", "usb-kbd,bus=xhci.0,port=1",
            "-device", "usb-hub,bus=xhci.0,port=2", "-device", "usb-mouse,bus=xhci.0,port=2.1",
            "-drive", f"if=none,id=stick,format=raw,file={stick}", "-device", "usb-storage,bus=xhci.0,drive=stick")


def usb_host_checks(log: str) -> list[tuple[bool, str]]:
    """(passed, description) for the USB host test build (--usb-host): the kext's xHCI driver on QEMU's
    qemu-xhci enumerates the keyboard and the mouse and publishes both as IOHIDDevices for Apple's HID stack, and
    reads the USB stick (INQUIRY, capacity, GPT) and holds it back until IOFindBSDRoot has chosen root: the Q8B's root is
    the NVMe, and this run has none, so root is never chosen and the stick is never published (boot_device_q8b.cpp).
    The hold-back line comes only after the capacity was read."""
    return [
        ("[Q8B-USBH] test build: qemu-xhci at" in log, "qemu-xhci found on the ECAM"),
        (re.search(r"\[MALUM-USB\] xHCI0 ONLINE!", log) is not None, "xHCI controller running"),
        (len(re.findall(r"VID:PID=0627:0001 class=0", log)) >= 2, "keyboard and mouse enumerated"),
        (log.count("[MALUM-USB] Published native IOHIDDevice") >= 2, "both published as IOHIDDevices"),
        (re.search(r"\[MALUM-USB\] Hub xHCI0 slot=\d+: \d+ downstream port\(s\), 1 device\(s\) enumerated", log)
         is not None, "the mouse enumerated behind the hub"),
        (log.count("first HID report") >= 2, "key press and mouse move arrived as HID reports"),
        ("[Q8B-BOOT] QEMU HARDDISK: published after root is chosen (root is the NVMe)" in log,
         "the stick was read (INQUIRY, capacity) and waits for the root choice"),
        ("Attached Mass Storage" not in log, "the stick is not published before root"),
        ("panic(cpu" not in log, "no kernel panic"),
    ]


def eth_checks(log: str) -> list[tuple[bool, str]]:
    """(passed, description) for MalumQ8BEthernet on the crossover test backend (--eth-crossover): both
    controllers attached and one frame each way through the port logic into the family's input path."""
    return [
        ("[Q8B-ETH] crossover test backend (QEMU)" in log, "crossover test backend selected"),
        ("[Q8B-ETH] eMAC0 controller MalumQ8BEthernet attached" in log, "eMAC0 IOEthernetController attached"),
        ("[Q8B-ETH] eMAC1 controller MalumQ8BEthernet attached" in log, "eMAC1 IOEthernetController attached"),
        ("[Q8B-ETH] controllers up: mask 0x3 of 0x3" in log, "both ports brought up and attached"),
        ("[Q8B-ETH] crossover self-test: frame 0->1 received" in log, "frame eMAC0 -> eMAC1 reached the family"),
        ("[Q8B-ETH] crossover self-test: frame 1->0 received" in log, "frame eMAC1 -> eMAC0 reached the family"),
        ("panic(cpu" not in log, "no kernel panic"),
    ]


def dhcp_checks(log: str) -> list[tuple[bool, str]]:
    """(passed, description) for a userland boot on the crossover backend (--eth-crossover --nvme): on each port
    macOS's DHCP client got the test server's ACK and then sent from the leased address (eth_crossover.cpp)."""
    checks = []
    for port in (0, 1):
        ip = f"10.77.{port}.10"
        checks += [(f"[Q8B-ETH] dhcp: eMAC{port} REQUEST -> ACK {ip}" in log, f"eMAC{port}: DHCP lease {ip} acked"),
                   (f"[Q8B-ETH] dhcp: eMAC{port} network stack sends from {ip}" in log,
                    f"eMAC{port}: macOS sends from {ip} (lease in use)")]
    return checks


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


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kernel", type=Path, required=True, help="vma2_arm64_e.img (translated, shim injected)")
    ap.add_argument("--dt", type=Path, required=True, help="stock DeviceTree.vma2macosap.bin")
    ap.add_argument("--trustcache", type=Path, required=True, nargs="+",
                    help="vma2 .trustcache files (IM4P or raw), merged into one; for --nvme root, all Rootfs ones")
    ap.add_argument("--extra-bins", type=Path, nargs="*", default=[],
                    help="ad-hoc-signed tools on the image (apfs_grow, apfs_grow_xart) whose CDHashes are trusted")
    ap.add_argument("--root-dev", default="", help="system (APFS System-role volume) or a BSD name (make_bundle.py)")
    ap.add_argument("--extra-args", default="", help="more boot-args, e.g. --extra-args=-s for the single-user pass")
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
    ap.add_argument("--mem-size", type=lambda s: int(s, 0), default=make_bundle.qb.DEFAULT_MEM_SIZE,
                    help="RAM for XNU in bytes; QEMU gets enough to hold it")
    ap.add_argument("--no-rtc", action="store_true",
                    help="hide QEMU's PL031, like the board: XNU gets the loader's stand-in with the firmware's time")
    ap.add_argument("--aff1", action="store_true",
                    help="the board's MPIDR layout (CPU n = Aff1 n): QEMU gets 113 vCPUs, vCPU 16n being CPU n, and "
                         "the bundle uses profile qemu-aff1")
    ap.add_argument("--gic-relay", action="store_true",
                    help="force the stub's GIC relay on (gate G8 fallback for a GIC with DS = 0; QEMU's has DS = 1)")
    ap.add_argument("--stuck-ppi", action="store_true",
                    help="keep INTID 28 asserted, like the PPI the board's firmware leaves pending: the relay must mask it")
    ap.add_argument("--idle-diag", action="store_true", help="the diagnostic EL2 stub (build_q8b.py --idle-diag)")
    ap.add_argument("--ds0", action="store_true",
                    help="emulate the board's likely GIC (DS = 0) for the relay: XNU's Group 0 setting is patched out, "
                         "the firmware DTB is withheld so the loader cannot read DS; implies --gic-relay")
    ap.add_argument("--kext", action="store_true", help="build the q8b Malum kext into the kernel")
    ap.add_argument("--kc-ref", type=Path, help="kernel for the kext's KPI addresses (default: --kernel)")
    ap.add_argument("--nvme", type=Path, help="raw disk image to attach as a QEMU NVMe controller")
    ap.add_argument("--usb-loopback", action="store_true",
                    help="kext test build whose USB gadget runs on a scripted host (implies --kext)")
    ap.add_argument("--eth-crossover", action="store_true",
                    help="kext test build whose Ethernet runs on two crossed test ports (implies --kext)")
    ap.add_argument("--usb-host", action="store_true",
                    help="kext test build whose USB host runs on a qemu-xhci with a keyboard and a mouse (implies --kext)")
    ap.add_argument("--no-gop", action="store_true", help="no ramfb, so UEFI has no GOP framebuffer")
    ap.add_argument("--smmuv3", action="store_true", help="PCIe behind QEMU's SMMUv3; the stub bypasses it")
    ap.add_argument("--smmu-abort-test", action="store_true",
                    help="with --smmuv3: test-only stub that aborts PCIe DMA (expects the NVMe timeout)")
    ap.add_argument("--send", action="append", default=[], metavar="PATTERN=>LINE",
                    help="answer the serial console: send LINE once PATTERN appears (in order; repeatable)")
    ap.add_argument("--until", help="end the run once this appears after the last --send step")
    ap.add_argument("--live-log", type=Path, help="write the serial log here as it arrives (long userland boots)")
    ap.add_argument("--monitor", type=Path, help="QEMU monitor on this UNIX socket (debugging: info registers)")
    ap.add_argument("--quiesce-test", action="store_true",
                    help="boot-arg malum_quiesce=2: the halt/restart quiesce runs once after bring-up (NVMe CC.SHN)")
    ap.add_argument("--timeout", type=int, default=90)
    ap.add_argument("--llvm-bin", type=Path)
    ap.add_argument("--keep", type=Path, help="copy the work directory (serial log, ESP without bundle) here")
    args = ap.parse_args(argv)
    args.gic_relay = args.gic_relay or args.ds0
    args.kext = args.kext or args.usb_loopback or args.eth_crossover or args.usb_host
    if args.smmu_abort_test and not (args.smmuv3 and args.kext and args.nvme):
        ap.error("--smmu-abort-test needs --smmuv3 --kext --nvme")
    if args.quiesce_test:
        if not (args.kext and args.nvme):
            ap.error("--quiesce-test needs --kext --nvme")
        args.extra_args = f"{args.extra_args} malum_quiesce=2".strip()
    return args


def quiesce_checks(log: str) -> list[tuple[bool, str]]:
    """--quiesce-test: the halt/restart action is published and, run once by malum_quiesce=2, sends QEMU's NVMe
    the shutdown notification (CC.SHN) and sees CSTS.SHST report it complete; block I/O is refused afterwards."""
    return [
        ("[Q8B-QUIESCE] halt/restart action registered" in log, "halt/restart action published"),
        (re.search(r"\[Q8B-NVME\] shutdown notification complete in \d+ ms", log) is not None,
         "NVMe confirmed the shutdown notification (CSTS.SHST = 10b)"),
        ("(nvme=shut down)" in log, "quiesce finished with the NVMe shut down"),
    ]


def bundle_kwargs(args: argparse.Namespace) -> dict:
    """make_bundle.make_bundle()'s options from the command line, except the stub, kernel and DeviceTree."""
    return dict(trustcache=make_bundle.trustcache_blob(args.trustcache, args.extra_bins),
                profile="qemu-aff1" if args.aff1 else "qemu", console=args.console,
                pauth_off=not args.keep_pauth,
                cpus=args.cpus, mem_size=args.mem_size, gic_relay="force" if args.gic_relay else None,
                pcie_smmu=f"bypass:{QEMU_SMMUV3:#x}" if args.smmuv3 else None,
                kext=(lambda k: make_bundle.inject_q8b_kext(k, args.kc_ref or args.kernel, args.usb_loopback,
                                                            args.eth_crossover, args.usb_host))
                if args.kext else None,
                root_dev=args.root_dev, extra_args=args.extra_args)


def main() -> int:
    args = parse_args()
    if args.no_rtc:
        profiles = make_bundle.q8b_dt.PROFILES
        profiles.update({name: dataclasses.replace(p, rtc_pa=None) for name, p in profiles.items()})
    kernel = bytearray(args.kernel.read_bytes())
    if args.ds0:
        q8b_kernel.patch_emulate_ds0(kernel)

    with tempfile.TemporaryDirectory(prefix="malum-q8b-xnu-") as tmp:
        work = Path(tmp)
        out = work / "build"
        out.mkdir()
        clang = build_q8b.find_tool("clang", args.llvm_bin)
        el2_elf, el2_bin = build_q8b.build_stub(out, clang, build_q8b.find_tool("llvm-objcopy", args.llvm_bin),
                                                (("MQ8B_TEST_PCIE_SMMU_ABORT",) if args.smmu_abort_test else ()) +
                                                (("MQ8B_IDLE_DIAG",) if args.idle_diag else ()) +
                                                (("MQ8B_TEST_STUCK_PPI",) if args.stuck_ppi else ()))
        efi = build_q8b.build_loader(out, clang, build_q8b.find_tool("lld-link", args.llvm_bin), args.min_phys)
        bundle = make_bundle.make_bundle(el2_elf=el2_elf.read_bytes(), el2_bin=el2_bin.read_bytes(),
                                         kernel=bytes(kernel), stock_dt=args.dt.read_bytes(),
                                         **bundle_kwargs(args))
        esp = work / "esp"
        (esp / "EFI" / "BOOT").mkdir(parents=True)
        (esp / "malum").mkdir()
        shutil.copyfile(efi, esp / "EFI" / "BOOT" / "BOOTAA64.EFI")
        (esp / "malum" / "bundle.bin").write_bytes(bundle)
        qemu_smoke.TIMEOUT_S = args.timeout
        # edk2 passes its DTB, which gate G8 reads, only without ACPI: --gic-relay sees DS = 1, --ds0 nothing
        qemu = dict(cpu=args.cpu, acpi=not args.gic_relay or args.ds0, mem=f"{qemu_ram_gib(args.min_phys, args.mem_size)}G",
                    smp=QEMU_AFF1_VCPUS if args.aff1 else args.cpus,
                    extra=nvme_args(args.nvme) + (usb_host_args(work) if args.usb_host else ())
                    + (("-monitor", f"unix:{args.monitor},server,nowait") if args.monitor else ()),
                    machine=(",iommu=smmuv3" if args.smmuv3 else "") + (",highmem-ecam=on" if args.usb_host else ""),
                    ramfb=not args.no_gop)
        kick = HidKick(work / "mon.sock") if args.usb_host else None
        if kick:
            qemu["extra"] += ("-monitor", f"unix:{kick.monitor},server,nowait")
        if args.send or args.until or args.live_log or kick:
            log = run_interactive(qemu_smoke.qemu_command(esp, work, **qemu), SerialScript(args.send, args.until),
                                  args.timeout, args.live_log or work / "live.log", kick)
        else:
            log, _ = qemu_smoke.run_qemu(esp, work, expect_exit=False, **qemu)
        (work / "xnu-serial.log").write_text(log)
        if args.keep:
            shutil.copytree(work, args.keep, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns("bundle.bin", "*.fd", "*.sock"))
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
        checks += eth_checks(log) if args.eth_crossover else []
        checks += dhcp_checks(log) if args.eth_crossover and args.nvme and args.root_dev else []
        checks += usb_host_checks(log) if args.usb_host else []
        checks += quiesce_checks(log) if args.quiesce_test else []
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
