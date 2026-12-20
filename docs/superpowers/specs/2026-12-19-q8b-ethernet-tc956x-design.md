# Q8B Ethernet: both 2.5GbE ports through TC956x/QPS615 as IOEthernetControllers (design)

Status: approved 2026-12-19; built through the QEMU crossover proof (plan Tasks 1-7, see the plan's
as-built note); board evidence open. Evidence levels as in the port spec: **[src]** read in a named source,
**[KC]** seen in the vma2 kernelcache (26B131), **[QEMU]**, **[board]**, **[open]** not known yet.
Facts about the chip: `docs/research/2026-12-18-q8b-tc956x-ethernet.md`; topology and SError traps:
`docs/research/2026-12-19-q8b-pcie-rc-stock-iosource-findings.md` §6; contract summary:
`docs/research/2026-12-19-q8b-stock-macos-driver-contracts.md` §3.

## Intent

Priority 3 after USB-NCM and the NVMe root: the board's two RJ45 ports work under the Malum macOS port the
way Ethernet works on a Mac. macOS has no driver for the Synopsys XGMAC inside the Toshiba TC956x (QPS615)
**[src]**, so Malum brings its own. The owner chose (2026-12-19) Apple's `IOEthernetController` family over
a bare `ifnet` driver, and both ports from the start. Guiding rule from the owner: everything should work
as natively as possible, so wherever macOS has its own mechanism (IONetworkingFamily, configd naming,
Network settings, the family's media and link reporting, checksum offload, later real interrupts) the
driver plugs into it instead of working around it.

Success: with userland up, `ifconfig` lists two Ethernet interfaces (BSD names from configd), each gets a
DHCP lease on a 2.5G or 1G link, and `ssh` reaches the board through either port. Throughput is measured,
not promised (polling, see below).

## Goals, non-goals, anti-goals

- Goals: both eMACs as `IOEthernetController` subclasses under Apple's IONetworkingFamily (so
  IONetworkInterface, configd naming, Network settings and `networksetup` behave as on a Mac); link at
  2500/1000/100/10 Mbit/s full duplex through the QEP8121 PHYs; IPv4/IPv6 traffic with RX/TX checksum
  offload once plain traffic works; host tests against a register model; a QEMU proof of the Apple side.
- Non-goals now: MSI (no iMSI-RX path yet; the driver polls), TSO/LRO, VLAN offload, AVB/TimeSync, Wake on
  LAN, EEE, jumbo frames, the switch's other downstream ports (FPC, I-PEX), our own PCIe enumeration.
- Anti-goals: writes to the switch's EEPROM, firmware or straps; config cycles to any function UEFI did not
  enumerate (SError on powered-down switch ports **[src]**); changes that alter the Pi 5 kext or the Pi 5 /
  generic QEMU stubs.

## Approaches (chosen by the owner: B)

- A. Bare `ifnet` KPI like the Pi 5 GEM driver (`eth_rp1_macb.cpp`, 920 Mbit/s): proven, little
  reverse engineering, but no IONetworkInterface in the registry and naming outside configd's normal path.
- **B. `IOEthernetController` subclass (chosen).** The family owns the BSD interface, queues, stats, media
  and naming. Cost: the controller's vtable is private; it is reconstructed from the in-kernel subclass
  `AppleVirtIONetwork` **[KC]**, as the USB gadget reconstructs `IOUSBDeviceController` from
  `AppleVirtIOUSBDeviceController`.
- C. Port Linux `stmmac`/`dwmac-tc956x`: dropped (GPL, and the TC956x series is an unmerged RFC).

## What exists

- **[KC]** `IONetworkingFamily` is in the vma2 kernelcache with symbols: `IONetworkController`,
  `IOEthernetController`, `IOEthernetInterface`, and `AppleVirtIONetwork`. Both vtables have 400 slots;
  `AppleVirtIONetwork` overrides 26: destructors, `getMetaClass`, `start`/`stop`, `getFeatures`,
  `newVendorString`/`newModelString`, `setMaxPacketSize`/`getMaxPacketSize`, `getChecksumSupport`,
  `enable`/`disable(IONetworkInterface*)`, `configureInterface`, the four `IOKernelDebugger` hooks plus
  `receivePacket`/`sendPacket`, `outputStart` (the pull output model), `getHardwareAddress` (the only pure
  virtual), `setHardwareAddress`, `setMulticastMode`/`setMulticastList`, `setPromiscuousMode`. That set is
  the contract this driver implements; `gen_vma2_kpi.py` finds each slot by name, as it does for the USB
  hooks.
- **[src]** Topology behind pcie3a: root port 00:00.0, QPS615 upstream 01:00.0, downstream 02:01.0 (I-PEX,
  disabled), 02:02.0 (FPC, disabled), 02:03.0, MAC functions 05:00.0 and 05:00.1 (`1179:0220`). Function 0
  also owns the shared resources (clocks, resets, TAMAP, GPIO).
- In the repo: G10 lists UEFI-enumerated NVMe controllers and hands BAR0 through DT fixups (ABI 5+); the
  stub puts the PCIe SMMUv3 in global bypass, so bus address = CPU address; `nvme_core` shows the
  host-testable split (pure core + thin XNU glue); `dwc3_dev` shows register-model tests behind an `Env`
  interface; `usb_loopback.cpp` shows a scripted QEMU stand-in behind an Apple controller class.

## Design

### 1. Loader: hand over what UEFI enumerated (gate G10, ABI 10)

- G10 also lists every function with vendor/device `1179:0220` that UEFI's `EFI_PCI_IO` enumerated, with
  segment/bus/device/function and BAR0/BAR4 (CPU address via the same BAR0-against-config check as NVMe).
  Nothing else is read; a missing switch is reported as `G10 no TC956x Ethernet enumerated by UEFI`.
- New fixups write, per function index 0/1, BAR0 base/size and BAR4 base/size into a DT node the kext reads
  (`/chosen/malum-eth`, zero when absent). Memory space and bus mastering are enabled as for NVMe.
- QEMU cannot present `1179:0220`. A test-only build define (like `MQ8B_TEST_PCIE_SMMU_ABORT`) lets the
  loader take QEMU's `pci-testdev` (`1b36:0005`) as a stand-in, so the inventory and fixup path is
  exercised in `qemu_smoke`/`qemu_xnu`; the release loader matches only `1179:0220`.

### 2. Hardware core (pure C++, no XNU, host-tested)

Split by concern, each file under 1000 lines, all register access through an `Env` (read32/write32,
delay, DMA allocation returning CPU VA + bus address), as `dwc3_dev` does:

- `tc956x_common`: function 0 bring-up in Linux's order **[src]**: NCID check; clocks and resets in the
  regmap at BAR4+0x1000 (MCU, INTC, UART0 stay in reset; SRAM, MSIGEN, PLL, SGMII, REFCLKO on); TAMAP slave
  entry 0 at BAR0+0x800 so AXI 0x10_0000_0000 maps to PCIe 0 (every DMA address the MAC sees is bus
  address + 0x10_0000_0000, 36-bit); PHY resets on TC956x GPIO 0/1 (assert 11 ms, deassert 70 ms); MSIGEN
  left masked (polling). If firmware already set an entry, the core reports what it found before writing.
- `tc956x_mac`: per eMAC (BAR4+0x40000 / +0x48000): reset and clock bits (MAC 7, PMA 30, XPCS 31;
  per-function RSTCTRL), EMAC_CTL speed/interface select, XPCS through the viewport at +0x3a00, PMA init at
  +0x4000 (reference clock switch), re-run on speed change; XGMAC 3.01 DMA and MTL init with 4 RX/4 TX queue
  registers programmed but only queue 0 used at first; RX/TX descriptor rings with the ring-length erratum
  respected; MAC address and filter (unicast, multicast hash, promiscuous); MDIO through the MAC (CSR clock
  range 0).
- `qep8121_phy`: identify the PHY by MDIO ID at address 0x1c (expect the QCA8081-compatible ID
  `004d:d101`, refuse anything else and log the ID: the vendor's `eth_fw.bin` names an RTL8261, so the
  revision is checked, not assumed); autonegotiation incl. 2.5G (Clause 45 MMD), link/speed/duplex
  readout, and the mapping from PHY speed to EMAC_CTL + PMA re-init.

### 3. Apple side: `MalumQ8BEthernet` (IOEthernetController)

- One class, two instances, one per eMAC; the instance with function 0 brings up the common block first
  (the second waits for it). Each instance has its own work loop, a 1 ms `IOTimerEventSource` poll (RX
  ring, TX completions, PHY link every 500 ms), and the family's pull-model output queue (`outputStart`).
- Implements exactly the 26-slot set above; everything else stays the base class's. Vendor "Toshiba",
  model "TC956x eMAC0/1". Link state and media go through `setLinkStatus` with the media dictionary for
  10/100/1000/2500 full duplex.
- MAC address: if the MAC's address registers hold a valid unicast address after UEFI, use it **[open]**
  whether UEFI programs one; else a stable locally administered address derived from the NVMe serial (as the
  USB gadget derives its MACs), distinct per port.
- KPIs (`IONetworkController::attachInterface`, `IONetworkInterface::inputPacket`/`flushInputQueue`,
  `IOEthernetController::start`, `setLinkStatus`, mbuf helpers) come from `gen_vma2_kpi.py`, so no
  hard-coded addresses.

### 4. QEMU proof of the Apple side

`--eth-crossover` builds the kext with a scripted backend instead of the hardware core (as
`--usb-loopback` does): the two instances are joined by a virtual crossover cable (TX of one is RX of the
other). `qemu_xnu.py` checks that both controllers start, two `IOEthernetInterface`s attach, and a test
frame sent by one instance arrives at the other; with the NVMe userland image, configd then names them.
This proves the vtable reconstruction and the family contract, nothing about the TC956x.

### 5. Tests

- Register model (`tests/tc956x_driver.cpp` + Python runner, model of fn0 regmap, TAMAP, EMAC_CTL, XPCS
  viewport, PMA, XGMAC DMA/MTL/MAC, MDIO with a QEP8121 model): bring-up order, TAMAP contents and DMA
  offset in descriptors, ring wrap and the erratum, TX completion/RX refill, speed change re-running PMA,
  unknown PHY ID refused, link down/up.
- Loader: G10 inventory with the `pci-testdev` stand-in, fixups, ABI 10 layout tests.
- QEMU: the crossover run above. Board: G10 line, PHY ID, link, DHCP, `ssh`, `iperf3` per port.

## Risks and board gates (not solved by this design)

- **[open] UEFI may not enumerate the switch** (pcie3a powered down without a boot device on it). Then G10
  reports no TC956x and Ethernet needs Malum's own DWC RC + switch enumeration: a separate project, not in
  this design. The first probe answers this.
- **[open]** MAC address source, BAR sizes, whether firmware leaves TAMAP or clocks set, the QEP8121 ID on
  this board revision, the 1G link quirk Armbian carries ("select MAC speed before the first ...").
- Polling caps throughput and costs CPU; MSI through iMSI-RX is the follow-up once the vector encoding is
  known.

## Calls I made (for review)

- Polling at 1 ms with one queue per direction first; more queues only if measurements ask for it.
- MAC address fallback from the NVMe serial, like the USB gadget.
- The QEMU stand-in is `pci-testdev` behind a test-only loader define, never in the release loader.
- File split `tc956x_common` / `tc956x_mac` / `qep8121_phy` / `eth_q8b` / `eth_crossover`.
