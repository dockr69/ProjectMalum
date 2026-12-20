# `malum-xlate` — Pure-EL1 Apple Silicon → ARMv8.2-A Binary Translator & Boot Shim

`malum-xlate` statically translates a stock Apple Silicon (`arm64e`, `vma2`) macOS 27.2.1 XNU kernelcache so it runs **bare-metal at EL1 on standard ARMv8.2-A Cortex-A76 silicon** (Raspberry Pi 5 / `BCM2712`) with **zero Stage-2 virtualization (`HCR_EL2.VM = 0`)** and **zero runtime hypervisor trap overhead**.

## Key Components

| File | Role |
|---|---|
| `malum_xlate.py` | Static ARM64e kernelcache translator: neutralizes Apple-proprietary PAC / APRR / SPRR / GXF / AIC instructions and maps Apple `vma2` assumptions onto standard ARMv8.2-A EL1 |
| `malum_el1_shim.c` | Bare-metal EL1/EL2 boot trampoline, Apple `boot_args` constructor, BCM2712 GIC-400 + PL011 UART + generic timer handoff, and TrustCache v2 staging |
| `inject_el1_shim.py` | Injects the EL1 shim and platform patches cleanly into the translated kernelcache |
| `malum_el2.S` / `malum_el2.c` | Minimal EL2 → EL1 drop stub (`HCR_EL2.VM = 0` — strictly disables Stage-2 translation!) |
| `malum_pack.py` | Packs the DeviceTree (`DT`), TrustCache v2 (`18,870` entries), and translated `vma2` Mach-O into a single Pi 5 netboot/SD `kernel_2712.img`; names the machine "Raspberry Pi 5" with chip "Broadcom BCM2712" in About This Mac (`hw.model` stays `VirtualMac2,1`) |
| `malum_audit.py` | Verifies zero untranslated Apple-proprietary encodings, valid branch fixups, and TrustCache sorting |
| `extract_ipsw.py` | Extracts the `vma2` kernelcache, DeviceTree and TrustCaches (optionally OS/Cryptex images) from a local IPSW into the default `build/` paths the other tools read |
| `appledt.py` / `nvram.py` | Apple flattened DeviceTree reader/writer and empty CHRP NVRAM bank builder used by `malum_pack.py` (`python3 malum-xlate/appledt.py DT.bin` dumps a DeviceTree) |
| `build_nvme_image.py` / `gpt.py` | Builds the NVMe disk image on a Mac (see below); `gpt.py` appends the iSC partition to its GPT |
| `tryboot.txt` | Bootloader config used instead of `config.txt` for one `tryboot` reboot; boots `malum/kernel_2712.img` |
| `config.pi5.txt` | Raspberry Pi 5 EEPROM/firmware configuration (`arm_64bit=1`, PCIe Gen 3, UART, VideoCore HDMI) |

## Preparing the kernelcache from a local IPSW

Requires Python 3.10+. Run from the repository root.

1. Extract the `vma2` inputs (macOS, or Linux with `liblzfse1` installed):

   ```bash
   python3 malum-xlate/extract_ipsw.py /path/to/UniversalMac_27.2.1_26B131_Restore.ipsw
   ```

   This writes `build/downloads/macos27-27.2.1-26B131/` (kernelcache Mach-O, `DeviceTree.vma2macosap.bin`),
   `build/macos27-rootfs/*.trustcache` and `build/work/vma2_raw.img`, and refuses a kernelcache whose
   `__TEXT_EXEC` does not match `malum_xlate.py`. Add `--ramdisk` to also write the restore ramdisk as
   `build/work/ramdisk_gpt.raw` (GPT + APFS), `--images` for the OS/Cryptex/ramdisk images (~20 GB)
   and `--decrypt` to decrypt the `.aea` ones (needs network and `liblzfse`; `brew install lzfse` on macOS).

2. Translate and inject the EL1 shim (needs `aarch64-linux-gnu-gcc`, `-objdump`, `-nm` and `-objcopy`;
   on Raspberry Pi OS: `sudo apt install gcc binutils`):

   ```bash
   python3 malum-xlate/malum_xlate.py        # build/work/vma2_raw.img -> vma2_arm64.img
   python3 malum-xlate/inject_el1_shim.py    # vma2_arm64.img -> vma2_arm64_e.img
   ```

3. Build and inject the Pi 5 driver suite (needs `clang`, `ld.lld` and `llvm-objcopy`;
   on Raspberry Pi OS: `sudo apt install clang lld llvm`):

   ```bash
   python3 malum-kext/build_malum_kext.py    # rewrites vma2_arm64_e.img in place
   ```

4. Pack `build/work/kernel_2712_macos27.img`:

   ```bash
   python3 malum-xlate/malum_pack.py --trustcaches "$(ls build/macos27-rootfs/*.trustcache | paste -sd, -)"
   ```

## Booting from Raspberry Pi OS with tryboot

Raspberry Pi OS stays the default. After `sudo reboot '0 tryboot'` the bootloader reads `tryboot.txt` instead of
`config.txt` once; a power cycle returns to Pi OS.

1. Connect a serial adapter at 115200 8N1 to XNU's console. By default that is RP1 UART0 on the
   40-pin header: GPIO14/TXD (pin 8) to adapter RX, GPIO15/RXD (pin 10) to adapter TX, GND (pin 6); with a
   Raspberry Pi Debug Probe's UART port: yellow to pin 8, orange to pin 10, black to pin 6. If a HAT covers
   the header, pack with `--console debug` and plug the Debug Probe's 3-pin JST cable into the J14 debug
   UART instead (it needs `BOOT_UART=1` in the bootloader config; check with `rpi-eeprom-config`).

2. Install the image and `tryboot.txt`:

   ```bash
   sudo mkdir -p /boot/firmware/malum
   sudo cp build/work/kernel_2712_macos27.img /boot/firmware/malum/kernel_2712.img
   sudo cp malum-xlate/tryboot.txt /boot/firmware/tryboot.txt
   ```

3. Boot it once: `sudo reboot '0 tryboot'`. Power-cycle to return to Raspberry Pi OS.

Without a root filesystem, a successful boot ends with XNU waiting for its root device.

To boot the restore ramdisk instead (single-user shell on the serial console), pack with
`--with-ramdisk --trustcache build/macos27-rootfs/<ramdisk>.dmg.trustcache` (the path `extract_ipsw.py --ramdisk`
prints), copy `build/work/ramdisk_gpt.raw` to `/boot/firmware/malum/`, and add this line to `/boot/firmware/tryboot.txt`
so the firmware loads it where the packed loader expects it:

```
initramfs ramdisk_gpt.raw 0x08000000
```

If the ramdisk doesn't mount, add `--el2-ramdisk-check`: the EL2 stub then checks the APFS superblock's
Fletcher-64 at the firmware's load address and after its copy, and prints where they first differ.

## Full macOS on the NVMe SSD

On your Mac (needs Xcode's command line tools, `brew install lzfse` and Python's `cryptography` for `--decrypt`):

```bash
python3 malum-xlate/extract_ipsw.py /path/to/UniversalMac_27.2.1_26B131_Restore.ipsw --images --decrypt
sudo python3 malum-xlate/build_nvme_image.py --root-ssh-key ~/.ssh/id_ed25519.pub --ip 10.0.2.250/24 --hostname malum --timezone America/Chicago
gzip -1 -c build/work/malum-nvme.img | ssh PI 'gunzip -c | sudo dd of=/dev/nvme0n1 bs=4M conv=fsync status=progress'
scp build/work/apfs_grow build/work/apfs_grow_xart PI:ProjectMalum/build/work/
```

`build_nvme_image.py` writes `build/work/malum-nvme.img` (48 GB sparse): the OS image's APFS container with
Data, Preboot and VM volumes added, and the SystemOS and AppOS cryptexes in `Preboot/Cryptexes/{OS,App}`. It also:

- adds a 2 GiB iSC container (iSCPreboot, xART, Hardware); without one, `apfs_boot_util` aborts mount-phase-1
  and launchd panics. The two containers come up as `disk2` and `disk3` in either order from boot to boot,
  so the commands below select root by role with `--root-dev system` instead of by disk number.
- seeds Data from the System volume's Data template and volume-groups System and Data with `apfs_grow`
  (built from `apfs_grow.c`), because diskutil can't group the restore image's System volume. XNU then
  firmlinks `/private/var`, `/Users` etc. into Data.
- replaces `/usr/libexec/cc_fips_test` with `/usr/bin/true`: its integrity self-test fails because Malum
  rewrites PAC instructions in user code pages, and launchd panics on that.
- disables WindowServer and DumpPanic, which crash-loop until the GPU bundle is installed.
- with `--root-ssh-key`, enables sshd with that key for root and `UsePAM no` (sshd drops the connection in
  PAM's account stage here).
- adds a LaunchDaemon (`local.malum.netsetup`) that runs `networksetup -detectnewhardware` at boot, which
  creates the Ethernet service so en0 gets a DHCP lease, and with `--hostname` sets the computer, Bonjour
  and host names (otherwise macOS calls itself `Apple-Virtual-Machine-1`), and with `--timezone` the time
  zone (otherwise Pacific).
- with `--ip`, adds a LaunchDaemon (`local.malum.en0`) that also sets that static address on en0, so SSH
  has a fixed address alongside the DHCP one.
- builds and installs `apfs_grow` and `apfs_grow_xart` (the second claims `com.apple.private.apfs.xart`) to
  `/usr/libexec`. `newfs_apfs` can't create the xART volume with its role (role 256 needs that entitlement),
  so the volume is created role-less and the role is set once on the Pi (below).

The xART role needs the Pi's kernel, so the first boot is a single-user pass. On the Pi, pack with `-s` and
both tools' CDHashes:

```bash
python3 malum-xlate/malum_pack.py --trustcaches "$(ls build/macos27-rootfs/*.trustcache | paste -sd, -)" \
  --extra-bins build/work/apfs_grow,build/work/apfs_grow_xart --root-dev system \
  --extra-args "ravyn_pi5=1 pi5_pcie_gen=3 -s"
sudo cp build/work/kernel_2712_macos27.img /boot/firmware/malum/kernel_2712.img
sudo reboot '0 tryboot'
```

At the single-user shell prompt (`-sh-3.2#`), check `mount` for which of `disk2`/`disk3` is the iSC container, set the xART role (and group System+Data if the build said it couldn't),
then reboot. `mount-phase-1`'s abort is non-fatal in single-user, so this pass reaches the prompt:

```bash
/usr/libexec/apfs_grow_xart setrole disk2s1 1 256
# only if build_nvme_image.py reported System and Data are NOT volume-grouped:
/usr/libexec/apfs_grow vgadd disk3s1 0 1
reboot
```

Then repack without `-s` and boot; `ssh root@10.0.2.250` comes up on its own:

```bash
python3 malum-xlate/malum_pack.py --trustcaches "$(ls build/macos27-rootfs/*.trustcache | paste -sd, -)" \
  --extra-bins build/work/apfs_grow,build/work/apfs_grow_xart --root-dev system \
  --extra-args "ravyn_pi5=1 pi5_pcie_gen=3"
sudo cp build/work/kernel_2712_macos27.img /boot/firmware/malum/kernel_2712.img
sudo reboot '0 tryboot'
```


## Radxa Dragon Q8B (SC8280XP), experimental

Stages 1a and 1b (host side) and the start of Stage 2 (several CPUs) of [the Q8B port](../docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md):
a UEFI loader, a `TARGET_Q8B` build of the EL2 stub, a Q8B DeviceTree and a serial relay for XNU. Tested under
QEMU `virt` with edk2 at EL2, including the real 26B131 kernelcache up to the root-device wait. Nothing has run
on a Q8B yet, and the GENI console path is unverified.

| File | Role |
|---|---|
| `q8b/efi_loader.c`, `q8b/efi_jump.S` | `BOOTAA64.EFI`: checks gates G1–G5 and G8–G11, places the managed range from the UEFI memory map, applies fixups, exits boot services and enters the stub with the MMU off |
| `q8b/q8b_abi.h`, `q8b/q8b_layout.c` | Bundle and handoff layouts, plus validation, placement, fixups, the FDT register lookup (GICv3 distributor for gate G8, SMMUs for G9, gpucc for G11), the SMMU state decoders for G9 and the GDSC decoder for G11 (host-tested by `tests/test_q8b_loader.py`) |
| `q8b/q8b_vgic.c` | EL2 stub's GIC relay for gate G8: with `GICD_CTLR.DS = 0` it takes the physical interrupts at EL2 and injects them through the GICv3 list registers, the virtual timer as a vFIQ; `--gic-relay auto` (q8b default) turns it on only then. QEMU-tested with `qemu_xnu.py --gic-relay` and `--ds0` |
| `q8b/q8b_fbcon.c`, `q8b/q8b_font8x8.h` | EL2 stub console mirrored to the GOP framebuffer, the fallback when GENI stays silent (gate G6). 8x8 public-domain font (font8x8 by Daniel Hepper), host-tested by `tests/test_q8b_fbcon.py` |
| `q8b/q8b_bundle.py` | Packs `\malum\bundle.bin` (EL2 stub, kernel, boot_args and run-time fixups) |
| `q8b/build_q8b.py` | Builds the loader and the stub, and rejects a stub that is not position-independent |
| `q8b/qemu_smoke.py`, `q8b/qemu_payload.S` | End-to-end check: loader → stub → EL1 stand-in kernel → PSCI power-off. With mtools it boots from a FAT image; QEMU's `fat:rw:` (vvfat) loses files the loader writes once the loader is over 16 KiB |
| `q8b/q8b_dt.py` | Apple DeviceTree for profile `q8b` (SC8280XP GICv3), `qemu` or `qemu-aff1` (QEMU with the board's MPIDR layout); cpuN `reg` is the physical MPIDR; phys_base and CNTFRQ values become loader fixups |
| `q8b/q8b_kernel.py` | Serial relay: XNU `serial_putc` and the console thunk → HVC → stub console (GENI on the board). PAuth off: clears `SCTLR_EL1.En*` in XNU's constants, because the Q8B cores implement PAuth. Reset MPIDR mask: `0xff` → `0xffff`, because Q8B CPUs are numbered in Aff1 |
| `q8b/make_bundle.py` | Packs the real bundle: stub + `vma2_arm64_e.img` + TrustCache + DeviceTree. `--cpus` (default 1), `--watchdog report\|disable\|none` (gate G7), `--pcie-smmu bypass\|leave\|none` (the stub puts the PCIe SMMUv3 in global bypass; q8b default `bypass`) and `--kext` (builds the q8b Malum kext, `malum-kext/build_malum_kext.py --target q8b`, into the kernel and adds `malum_q8b=1`) |
| `q8b/qemu_xnu.py` | Boots the real kernelcache through loader and stub under QEMU; passes when XNU's banner appears (and, with `--cpus`, every secondary CPU reaches EL1). `--kext` and `--nvme FILE` (a QEMU NVMe controller) also check the kext's NVMe bring-up; `--smmuv3` puts PCIe behind QEMU's SMMUv3, which the stub bypasses (`--smmu-abort-test`: negative control) |

Build, with LLVM `clang`, `lld-link` and `llvm-objcopy` (Homebrew: `--llvm-bin "$(brew --prefix llvm)/bin"`):

```bash
python3 malum-xlate/q8b/build_q8b.py --out build/q8b
python3 malum-xlate/q8b/qemu_smoke.py          # needs qemu-system-aarch64 with edk2; mtools recommended
```

Real kernel under QEMU (inputs from steps 1–2 of the kernelcache preparation above; `tests/test_q8b_stage1b.py`
covers the host code):

```bash
python3 malum-xlate/q8b/qemu_xnu.py --kernel build/work/vma2_arm64_e.img \
    --dt build/downloads/macos27-27.2.1-26B131/DeviceTree.vma2macosap.bin \
    --trustcache build/macos27-rootfs/141-12233-179.dmg.trustcache
# same, on a PAuth CPU like the Q8B's (add --keep-pauth to see the G3 trap the patch prevents):
#   ... --cpu neoverse-v1,sve=off
# Stage 2 SMP (stub relays PSCI CPU_ON) and placement above 4 GiB, as on the board:
#   ... --cpus 8      ... --cpus 8 --aff1 (the board's MPIDR layout)      ... --min-phys 0x880000000
# GIC relay (gate G8 fallback): --gic-relay forces it on; --ds0 also emulates the board's likely DS = 0 GIC
#   ... --gic-relay   ... --ds0   ... --ds0 --cpus 8 --aff1
# Stage 2 NVMe: the q8b kext drives the controller gate G10 hands over (any raw disk image with a GPT;
# the kext tools clang++, ld.lld, llvm-objcopy and llvm-nm must be on PATH)
#   ... --kext   ... --ds0 --cpus 8 --aff1 --kext --nvme disk.img
# PCIe SMMUv3 global bypass (stub), and the control that must make NVMe time out:
#   ... --kext --nvme disk.img --smmuv3      ... --kext --nvme disk.img --smmuv3 --smmu-abort-test
# Stage 3a display: with --kext the kext drives QEMU's ramfb (edk2's GOP); --no-gop checks the headless path
#   ... --kext      ... --kext --no-gop
python3 malum-xlate/q8b/make_bundle.py --el2-elf build/q8b/malum_el2_q8b.elf --el2-bin build/q8b/malum_el2_q8b.bin \
    --kernel build/work/vma2_arm64_e.img --dt build/downloads/macos27-27.2.1-26B131/DeviceTree.vma2macosap.bin \
    --trustcache build/macos27-rootfs/141-12233-179.dmg.trustcache -o build/q8b/bundle.bin   # profile q8b
```

**When the board arrives.** None of this has run on a Q8B yet. Each step says what to look for, and the
first one changes nothing on the board.

1. **Hardware.** Fit the heatsink and fan before the first long run. For the serial console, connect a 3.3 V
   USB-UART to the 40-pin header: pin 8 is TX, pin 10 is RX, pin 6 is GND, at 115200 8N1 (Radxa calls it
   UART0; it is GENI `uart17` at `0x884000`). Without a UART, the screen shows the same output (gate G6).
2. **Firmware.** In the BIOS, under `Radxa Platform Configuration → Hypervisor Settings`, set
   `Hypervisor Override = Enabled`. Set it back to `Auto` to boot Radxa OS or Windows again.
3. **Probe.** Copy `build/q8b/BOOTAA64.EFI` to `EFI/BOOT/BOOTAA64.EFI` on a FAT32 USB stick with no
   `malum/bundle.bin` and boot from it. The loader prints gates G1–G5 and G8–G11 and the memory map, writes
   `malum/probe.txt` and the firmware DTB as `malum/fw.dtb` to the stick, and returns to the firmware.
   Every gate should read `PASS`. If G1 reports EL1, the hypervisor setting did not take. G5 should
   place the managed range above 4 GiB, because the board's carve-outs leave less than 1 GiB free below it.
   G8 reads the GIC's security state. `DS=1 PASS` means XNU's timer FIQ works as under QEMU. `DS=0` means
   it cannot, and the bundle's default `--gic-relay auto` turns on the stub's relay for the boot. G9 reads
   the SMMUs: one `apps_smmu` line per USB controller (SID `0x800`, `0x820`, `0x860`: `bypass`, `translate
   cb=N` or `fault`) and one `pcie_smmu` line (`bypass`, `abort` or `per-stream`). It decides whether USB and
   NVMe DMA can reach memory. If the probe stops right after G8, the firmware protects an SMMU: `probe.txt`
   still holds G1–G8. G10 lists every NVMe controller UEFI enumerated (`SSSS:BB:DD.F VVVV:DDDD BAR0=…`);
   `no NVMe controller` means UEFI did not train the M.2 link or no SSD is fitted. G10 also lists the TC956x
   Ethernet functions (`G10 Ethernet SSSS:BB:DD.F 1179:0220 BAR0=… BAR4=… -> handed to XNU`, one per port);
   `no TC956x Ethernet enumerated by UEFI` means the QPS615 behind pcie3a was not powered or enumerated, and
   both ports stay off. G11 reads the GPU's power
   domains (`G11 gpucc … CX GDSC=… on|off GX GDSC=… on|off`), where the Adreno bring-up would start; if the
   probe stops right after G9, the gpucc is protected and `probe.txt` still holds everything before it. Keep `probe.txt` and `fw.dtb`: they are the evidence for the board.
4. **First XNU boot, one CPU.** Copy the `make_bundle.py` output to `malum/bundle.bin` and boot again. On
   the UART and on screen, look for these in order:
   - the loader's gates;
   - `[Q8B-EL2] G6 screen console on`;
   - `G7 watchdog EN=…` (the bundle default `--watchdog report` only reads the watchdog);
   - with DS = 0 only: `G8 GIC relay cpu=0 on, list registers=…` (`OFF: …` names why it could not start);
   - `phys_base=`;
   - `G9 pcie_smmu CR0=… GBPA=… -> bypass` (the bundle default `--pcie-smmu bypass`; a `FAIL` there means
     the SMMUv3 did not accept the writes, and NVMe DMA will time out);
   - XNU's `Darwin Kernel Version` banner;
   - `Waiting on <dict …Apple_HFS…>`, the expected end of Stage 1 because there is no disk driver yet.

   With `make_bundle.py --kext` and an SSD that G10 listed, `[Q8B-NVME] Online! …` and
   `[Q8B-NVME] LBA1 signature "EFI PART"` come before the root-device wait. `--kext` also brings up the
   GOP display: `[Q8B-DISP] GOP …`, `framebuffer word 0 … (live memory)` and `IOBootFramebuffer attached`.
   After a Stage 2 root filesystem exists, the desktop should appear at the GOP resolution, CPU-rendered;
   only a person at the monitor can confirm that (the UART cannot see the DP output). `admin command … timed out
   (DMA blocked?)` means the SSD's DMA does not reach memory: check both `pcie_smmu` lines (probe and stub).

   Ethernet (with `--kext` and both functions in G10), in order: `[Q8B-ETH] function N BAR0 … BAR4 …`,
   `TC956x revision 0x…` (`reads all ones` = function 0 not powered), per port `eMACn up: XGMAC, XPCS
   2500BASE-X, QEP8121 autonegotiating` (`PHY at 0x1c has ID 0x…, not the QEP8121` = another PHY: report the
   ID), `eMACn address …`, `eMACn controller MalumQ8BEthernet attached`, and with a cable `eMACn link up
   2500 Mb/s` (or 1000/100). `XGMAC/PMA/DMA reset did not complete` names the step that timed out.

   If the board resets within a minute of `ExitBootServices`, rebuild with `--watchdog disable` (gate G7).
   If XNU stops after the banner with no further timed messages, the timer is not arriving: check G8.
   If the screen goes black at `ExitBootServices`, rely on the UART: the display did not keep scanning out.
5. **Several CPUs (Stage 2).** Only after step 4 works, rebuild with `make_bundle.py --cpus 8`. The stub then
   relays XNU's PSCI `CPU_ON` to the firmware and prints `[EL2 SMP] Secondary CPU online` once per core.
6. **Recovery.** Nothing above writes to the board's own storage; only the USB stick is written. If the firmware itself is broken,
   use Radxa's EDL procedure (`edl-ng` with the flat build) to restore it.

Loader and bundle must come from the same build: both check the bundle ABI version, now 5.

## Architectural Guarantees

- **Pure EL1 execution:** `HCR_EL2.VM = 0` — macOS owns the MMU, page tables, exceptions, and physical RAM directly at native Cortex-A76 clock speed.
- **No Apple binaries distributed:** All scripts operate on a legally obtained macOS 27.2.1 IPSW / `vma2` kernelcache supplied by the user.
- **Clean-room KPI resolution:** Works hand-in-hand with [`malum-kext`](../malum-kext/) so every kernel hook is resolved dynamically from the target kernelcache symbol/Mach-O layout.
