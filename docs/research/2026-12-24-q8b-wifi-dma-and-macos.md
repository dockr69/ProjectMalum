# Q8B Wi-Fi (MT7925): DMA path and the way into macOS

State: code and host tests only. Nothing here about the MT7925's behaviour has been seen on the board.

## 1. How DMA from pcie4 reaches memory

Seen on this board:

- pcie4 carries the card: `0006:00:00.0 17cb:010e` (root port), `0006:01:00.0 14c3:7925`, link Gen2 x1.
- The PCIe SMMUv3 is left in global bypass by the EL2 stub (`G9 pcie_smmu CR0=0 GBPA=0x10201f -> bypass`,
  `q8b_el2_gates.inc`). pcie4's `iommu-map` in the firmware DTB points at the same SMMU, so it is covered.
- NVMe (pcie2a) hands XNU physical addresses to the SSD unchanged (`identity_dma`, no cache maintenance).
  The TC956x (pcie3a) translates in the device with its own window (TAMAP), which the MT7925 does not have.
- XNU's memory starts at `0x140f04000`: it owns nothing below 4 GiB.
- The firmware turns bus mastering off in its bridges at ExitBootServices (both root ports, 2026-12-23).

From Linux: the MT7925 is given a 32-bit DMA mask (`mt7925/pci.c`).

So the card cannot reach any buffer XNU allocates. The loader reserves 256 KiB below 4 GiB (fixup 25) from
its own region list, without the DTB's `/reserved-memory`, XNU's range and the audio buffer
(`efi_reserve.c`). The kext maps it uncached (`ml_io_map`, as the audio buffer) after writing back any lines
UEFI left dirty, and touches it in aligned 32-bit words only.

Assumptions, to be shown by probe level 5 (the first command and its event cross both directions):

- The root complex passes upstream addresses unchanged, as on pcie2a.
- A buffer below 4 GiB does not collide with pcie4's forwarding windows (bus `0x40000000` and up; DRAM starts
  at `0x80000000`).
- A coherent root complex and an uncached mapping with no cacheable alias need no cache maintenance.

Bus mastering needs the command bit in the root port and in the card. The probe sets both only after the
subsystem reset, and clears the card's again (with INTx disabled) after stopping WFDMA, on success and on
failure; the log reads it back.

Reboot: after the probe the card masters nothing. A reset that happens while a probe step runs is not
quiesced; the pool is loader data outside XNU's range, and UEFI enumerates the card anew. Once a driver keeps
DMA running, it needs an entry in `shutdown_q8b.cpp` (stop WFDMA, WFSYS reset, bus mastering off) before the
PSCI call, as Ethernet has.

Interrupts: none are used; everything is polled. A driver for traffic needs one. The root port path for that
is the DesignWare MSI block (target below 4 GiB, summary SPIs) or INTx; neither is set up for pcie4 today.

## 2. How the driver connects to macOS

The MT7925 is a SoftMAC chip for this purpose: scanning runs in its firmware, but association, keys and data
framing are the host's job (Linux: mac80211 plus wpa_supplicant/hostapd).

### A. Ethernet-like interface (IONetworkingFamily)

The kext publishes an `IOEthernetController`, as `eth_q8b` and the USB gadget do; 802.3 frames go to the card,
which translates them to 802.11 (header translation, assumed to work as in Linux). Network and password come
from a boot argument or a file.

- Known: the repo builds such controllers on XNU's Networking family; DHCP and everything above come with it.
- Assumed: WPA2/WPA3 handshakes can run in the kext (WPA2 exists for the CYW43455 4-way handshake in this
  repo) or in a small user-space helper over an `IOUserClient`; SAE needs elliptic curve arithmetic, which is
  easier in user space.
- No Wi-Fi menu: the interface looks like a cable.
- A password in a boot argument is readable by every local user; a root-only file read by a helper is better.

### B. IO80211 (the Wi-Fi menu)

- Known: the repo does this for the Pi 5's CYW43455 (`IO80211Controller`/`IO80211InfraProtocol`/Skywalk,
  WCL scan and join). That chip is FullMAC: its firmware does association and most of the MAC.
- The menu offers no hook for a user-space supplicant: SAE and the 4-way handshake would have to be in the
  kext, and the driver would have to present a SoftMAC chip as a FullMAC one.
- Unknown: access point mode through this family.
- The interfaces are closed and change between releases.

### Recommendation

A, in this order: firmware up and capabilities (probe level 8), scan, open network, WPA2 with a helper,
data path and interrupts, then SAE and the access point. It reuses what is proven here and keeps the risky
parts in user space. B is worth a second look only once A moves traffic, and is a project of its own.

Effort for A, from research R6: 9 to 16 person-weeks for client mode with user space, 14 to 26 with
regulatory work and the access point. These are estimates, not measurements.
