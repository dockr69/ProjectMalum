<h1 align="center">Malum on the Radxa Dragon Q8B</h1>

<p align="center"><strong>A port of <a href="https://github.com/Cam396/ProjectMalum">Project Malum</a> to Qualcomm's
SC8280XP: stock macOS 27, running directly on the board.</strong></p>

> [!WARNING]
> Work in progress. Nothing here has run on a real Dragon Q8B yet. "QEMU" and "simulated" below mean exactly that.

![macOS desktop with menu bar and Dock, drawn by the CPU in QEMU](../docs/assets/q8b-desktop-qemu.png)

*macOS 27.2.1 in QEMU with this branch's kernel extension and Metal plug-in. There is no Adreno GPU in QEMU, so the CPU
draws. The black bars come from QEMU's 800x600 screen, and the plain background is intended.*

## The goal

A Q8B next to the TV that works as an **AirPlay receiver**: mirror an iPhone or a MacBook, with sound over HDMI, using
Apple's own receiver in macOS. No virtual machine and no Linux underneath.

## Where it stands

| Part | State | Checked so far |
|---|---|---|
| UEFI loader, kernel start, 8 cores | Written | Boots macOS in QEMU |
| NVMe | Written | System disk in QEMU |
| Ethernet (TC956x) | Written | Network stack and DHCP in QEMU on a test link, not the chip's own code |
| USB host, USB network gadget | Written | QEMU and a scripted host |
| Temperature guard | Written | Unit tests |
| Display | Uses the picture the firmware sets up | QEMU |
| Desktop drawn by the CPU | Works in QEMU | Menu bar, Finder, Dock; WindowServer stays up |
| AirPlay receiver | Apple's own | Listens in QEMU; nothing mirrored yet |
| Adreno 690 kernel driver | Written | Simulated GPU only |
| Metal on the Adreno 690 | Built in, slow | Test scenes match Apple's GPU when run on Mesa's CPU driver; Turnip accepts them on the simulated GPU |
| HDMI sound | Partly written | No sound yet |
| Wi-Fi (MT7925 card) | No driver yet | |

Missing in Metal: 4x multisampling, layered rendering, tile functions and SIMD-group functions.

## How it works

- **Boot.** A UEFI loader on a USB stick places Apple's kernel, translated for these cores, and a small EL2 stub. The
  stub stays for what the board needs from EL2; macOS itself runs in EL1.
- **Drivers.** One kernel extension brings NVMe, Ethernet, USB, display, temperature and GPU.
- **Graphics.** A Metal plug-in translates Apple's shader format (AIR) and hands it to
  [Mesa's](https://www.mesa3d.org) Turnip, a Vulkan driver, which talks to our kernel driver.

## Branches

| Branch | What it is |
|---|---|
| [`q8b-metal-plugin`](https://github.com/dockr69/ProjectMalum/tree/q8b-metal-plugin) | Newest work: Metal on the Adreno through Vulkan |
| [`q8b-next`](https://github.com/dockr69/ProjectMalum/tree/q8b-next) | Next state to go to the board |
| [`q8b-port`](https://github.com/dockr69/ProjectMalum/tree/q8b-port) | The state for the first tests on the board |

## Try it

You need an Apple silicon Mac, your own copy of the macOS 27.2.1 (`26B131`) IPSW and, for the board, a heatsink with a
fan and a 3.3 V USB serial adapter. **Nothing from Apple is in this repository, and no vendor firmware either.**

- [Build it and run it in QEMU, and the first steps on the board](../malum-xlate/README.md#radxa-dragon-q8b-sc8280xp-experimental)
- [Design of the port](../docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md)
- [Hardware inventory](../docs/research/2026-12-19-q8b-hardware-inventory.md)
- [Metal back end: what is done and what is left](../docs/research/2026-12-22-q8b-metal-v3d-coupling.md)
- [HDMI sound](../docs/research/2026-12-22-q8b-hdmi-audio-stack.md)
- [Roadmap](../docs/superpowers/plans/2026-12-21-q8b-roadmap.md)

The first step on the board only reads: the loader writes a report to the stick and returns to the firmware.

## Looking for the Raspberry Pi 5?

That is the original project, and it runs on real hardware. Read [its README](../README.md) or go to
[Cam396/ProjectMalum](https://github.com/Cam396/ProjectMalum).

## Credits

This port stands on [Project Malum](https://github.com/Cam396/ProjectMalum) by Cam396 and its contributors, on
[Pectin](https://github.com/Cosmo/pectin), on Mesa's Turnip and on code from UniXNU. Linux and Radxa's board support
showed how the hardware is driven.

Not affiliated with Apple, Qualcomm or Radxa.

## License

See [LICENSE](../LICENSE) and [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md).
