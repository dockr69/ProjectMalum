# Q8B USB CDC-NCM: a USB network link from a Mac to the board (design)

Status: design, for approval. Evidence levels are kept apart as in the port spec
(`2026-12-16-radxa-dragon-q8b-port-design.md`): **[src]** read in a named source, **[KC]** seen in the
vma2 kernelcache, **[QEMU]**, **[board]**, **[open]** not known yet.

## Intent

The owner wants to plug a USB-C cable from a Mac into the Radxa Dragon Q8B while it runs the Malum macOS
port, and get a network link that "just works", the way a Mac or a Linux `g_ncm` gadget appears on another
Mac. It is the debug channel next to the UART: `ssh`, file copies and log streaming without Ethernet. A
UART adapter is ordered, so this is not the first-boot console. Priority after this: Ethernet, NVMe root,
GPU.

Success: the Mac shows a new USB network interface (`enX`, CDC-NCM) when the cable goes in, with no driver
installed on the Mac, and once the board's userland runs, the Mac reaches it by `ssh` over that link.

## Goals, non-goals, anti-goals

- Goals: USB 2.0 high speed (480 Mbit/s) first; standard CDC-NCM so macOS (and Linux, Windows) bind their
  in-box driver; the board side uses Apple's own NCM function; a later SuperSpeed step (the port does
  10 Gbit/s).
- Non-goals now: USB host mode on the same port, Type-C role negotiation (PD, alternate modes), any other
  gadget function (mass storage, serial), suspend/remote wake.
- Anti-goals: a Mac-side driver or tool; anything that writes the firmware, PMIC or Type-C controller
  configuration persistently; a change that breaks the Pi 5 path (shared kext code stays behaviour-identical
  there).

## Approaches (chosen by the owner: 2)

1. **Own gadget**: own DWC3 device driver, own NCM function (descriptors, NTB framing) and own BSD `ifnet`
   (as `eth_rp1_macb` does on the Pi). All our code, host-testable, no private Apple interface; more code,
   and the NCM function is ours to get right against three host OSes.
2. **Apple's device stack** *(chosen)*: own DWC3 controller as a subclass of Apple's
   `IOUSBDeviceController`; Apple's `IOUSBDeviceFamily` does descriptors, standard requests and
   configuration, and Apple's `AppleUSBDeviceNCM` provides the NCM function and the network interface.
   The Mac then talks to exactly the NCM implementation Apple ships on its own devices. Cost: the
   controller interface is private and is reconstructed from the one in-kernel example,
   `AppleVirtIOUSBDeviceController` **[KC]**.
3. Board as USB host plus a USB-Ethernet adapter (dropped: not a direct Mac-to-board cable).

## What exists

- **[KC]** vma2 contains `IOUSBDeviceFamily` (`IOUSBDeviceController`, `IOUSBDeviceInterface`,
  `IOUSBDeviceConfigurator`), `AppleUSBDeviceNCM` (`AppleUSBDeviceNCMControl`/`Data`, the `NCM11` and `Aux`
  variants, `AppleUSBDeviceNCMPrivateEthernetInterface`) and `AppleUSBDeviceMux`. The NCM personalities
  match `IOUSBDeviceInterface` by property `USBDeviceFunction` = `AppleUSBNCMControl` (and `…Data`,
  `…ControlAux`, `…DataAux`).
- **[KC]** `AppleVirtIOUSBDeviceController` (VMApple's virtual device controller) overrides the hardware
  side of `IOUSBDeviceController`: `activateEndpoint`, `deactivateEndpoint`, `startNonIsocEndpoint`,
  `ioGated`, `handleStallEndpoint`, `handleAbortEndpoint`, `resetEndpointDataToggle`, `isEndpointStalled`,
  `goOnBus`/`goOffBus`, `softDisconnect`, `forceReEnumeration`, `getConnectionSpeed`, `startEp0In`,
  `handleSetupRequest`, the set-address phases, `provideEndpointIDsForConfiguration`,
  `prepareConfiguration`, `createIOBuffer`, `doRemoteWakeGated`, `handleUSBReset`, `setProperties`,
  `start`/`stop`. Its configuration comes from properties (`DeviceDescription`,
  `ConfigurationDescriptors`, `SetDeviceDescription` strings are present).
- **[src]** SC8280XP (Linux `sc8280xp.dtsi`): the two USB-C controllers are `usb_0` (DWC3 core
  `0xa600000`, Qualcomm glue/qscratch `0xa6f8800`, apps_smmu SID `0x820`, SPI 803) and `usb_1` (`0xa800000`,
  `0xa8f8800`, SID `0x860`); `usb_2` (`0xa400000`, multiport) is host-only. DWC3 globals at core + `0xc100`,
  device registers at `0xc700` (`DCFG`, `DCTL` with `RUN_STOP` bit 31, `DSTS`), `GCTL.PRTCAPDIR` = 2 for
  device mode, event buffers `GEVNTADRLO/SIZ/COUNT` at `0xc400` (Linux `dwc3/core.h`).
- **[src]** Without a Type-C controller driver, Linux `dwc3-qcom` makes the controller see a session by
  VBUS override in qscratch: `QSCRATCH_HS_PHY_CTRL` (+`0x10`) bits 20 (`UTMI_OTG_VBUS_VALID`) and 28
  (`SW_SESSVLD_SEL`), `QSCRATCH_SS_PHY_CTRL` (+`0x30`) bit 24 (`LANE0_PWR_PRESENT`).
- Malum already has: the kext's vtable-clone subclassing of Apple classes (`iomfb_pi5`, `nvme_core`),
  `mod_load_begin/end` for class registration, the xHCI/DWC3 host code from the Pi (`xhci_rp1`), probe gate
  G9 reporting the apps_smmu route of SIDs `0x800/0x820/0x860`.

## Design

Three layers in the q8b kext, each its own file under 1000 lines:

1. **`dwc3_dev` (hardware, plain C++)**: DWC3 device-mode core for one controller. Switches the core to
   device mode (`PRTCAPDIR` = 2), sets VBUS override in qscratch, high speed in `DCFG`, one event buffer,
   EP0 control (setup / data / status stages with TRBs), and bulk/interrupt endpoints via `DEPCMD`
   (`DEPSTARTCFG`, `DEPCFG`, `DEPXFERCFG`, `DEPSTRTXFER`, `DEPENDXFER`, set/clear stall). Events are polled
   from a kernel thread (like NVMe; no interrupt routing in the first version). The TRB and event encoders
   and the EP0 state machine are pure functions with host tests. Register meanings come from the Synopsys
   databook as documented in Linux `dwc3` (GPL: facts and sequences only, no code copied).
2. **`usbdev_q8b` (Apple glue)**: a vtable-cloned subclass of `IOUSBDeviceController` that maps the hooks
   above onto `dwc3_dev` (endpoint activate → `DEPCFG`, `ioGated` → TRB queue + `DEPSTRTXFER`, completions
   → the family's completion path, setup packets → the family's control-request path). It publishes the
   device description (vendor/product IDs, one configuration with the `AppleUSBNCMControl` +
   `AppleUSBNCMData` functions) so `IOUSBDeviceFamily` creates the interface nubs that
   `AppleUSBDeviceNCM` matches. Structure layouts (`_IOUSBDeviceIORequestTag`, `tCreatePipeParameters`,
   the pipe-property enum) and the description keys are reconstructed from `AppleVirtIOUSBDeviceController`
   and `IOUSBDeviceFamily` code; each recovered offset gets a host test against the bytes it was read from,
   like the existing KPI slot tests.
3. **Bring-up and loader**: the loader passes the chosen controller (core base, qscratch base, SID) in the
   DeviceTree like `/chosen/malum-nvme`; a probe gate reports `GCTL`, `DSTS`, the qscratch PHY control words
   and the SID's apps_smmu route. If G9 shows that SID translating or faulting, the EL2 stub gives it a
   bypass S2CR (the "USB plan" the port spec already names); in bypass, DMA addresses are physical.
   As built (bundle ABI 8): `make_bundle.py --usb-gadget usb0|usb1|none` (default none) puts the SID in the
   bundle header and `/chosen/malum-usb` (`reg` = core, 0xcd00, qscratch, 0x400; `sid`; `dma`) in the DT. The
   loader takes apps_smmu's base from the firmware DTB and hands it, the SID and the address of the `dma` cell
   (fixup 12, loaded as 0) to the stub; it reads no SMMU register, because before ExitBootServices it may run at
   EL1 under the firmware's hypervisor, which owns the SMMU. The stub resolves the route at EL2
   (`mq8b_usb_route`, the same matching rule as gate G9): a group that translates or faults gets a bypass S2CR,
   an unmatched stream under `sCR0.USFCFG` = fault, a multiple match or a reserved type leaves the gadget off.
   Only once the stream bypasses does the stub set `dma` to 1 (and clean its cache line); the kext checks it
   before it starts the controller. Probe gate G12 prints usb0/usb1 `GSNPSID`, `GCTL`, `DSTS` and the qscratch
   PHY words, last in the probe with the log saved before each controller.

Addressing: the MAC address of both ends is derived from a stable board value (the NVMe serial or the
SoC serial) so the Mac sees the same interface across boots.

## Stages and evidence

| Stage | Done when | Evidence possible |
|---|---|---|
| U0 board facts | Radxa Linux with `g_ncm` names the device-capable USB-C port, and the probe gate shows its SID route and PHY state | board |
| U1 enumeration | the Mac's System Information lists the board's USB device with Apple's descriptors (EP0 only) | host tests for TRB/event/EP0; QEMU loopback (below); board |
| U2 NCM link | the Mac shows `enX` (CDC-NCM) with link up; the board logs `AppleUSBDeviceNCM` attached | board |
| U3 IP | with the NVMe root running, `ssh` from the Mac over link-local addresses | board |
| U4 SuperSpeed | 10 Gbit/s, after the PHY orientation question is answered | board |

**QEMU loopback test (no USB hardware):** a test build of `dwc3_dev` replaced by a scripted host that
feeds the setup packets a real host sends (`GET_DESCRIPTOR`, `SET_ADDRESS`, `SET_CONFIGURATION`) through the
same glue. In QEMU this proves the Apple side: the family accepts our controller, builds the configuration,
and `AppleUSBDeviceNCM` attaches and creates its interface. It cannot prove the DWC3 programming.

## Risks and open questions

- **[open]** Which physical USB-C port is `usb_0`/`usb_1` on the Q8B, and whether the firmware leaves its
  HS PHY powered and clocked after `ExitBootServices` (UEFI uses the ports as host). If the PHY is off, the
  HS PHY init sequence (Linux `phy-qcom-usb-hs`/`femto`) becomes part of U1.
- **[open]** Whether VBUS override alone gives a session without the Type-C/PMIC side (pmic-glink runs on
  the ADSP, which does not run here). Linux uses exactly this override when no role switch is present.
- **[open]** The interconnect (bandwidth) vote Linux places for the controller; UEFI's vote may or may not
  survive.
- **[open]** The private `IOUSBDeviceController` contract: hook semantics, threading (work loop / command
  gate), and how completions are reported. Mitigation: the VirtIO controller is a complete example in the
  same kernel; the QEMU loopback test exercises it before the board.
- **[open]** Which NCM function names give a normal `enX` on the board (the `Private` interface class may
  be the iOS CoreDevice variant); settled in U2 by trying the plain `AppleUSBNCMControl`/`Data` pair first.
- Without userland (before the NVMe root) nothing assigns an IP address, so U2 shows link and traffic
  counters but no `ping`; a kext-set static address is a possible later aid, not part of this design.
- **[open]** The Type-C side. Schematic v1.30 puts each data port's VBUS, CC and VCONN on its own Qualcomm
  SMB2351 (USB0_VBUS/USB1_VBUS, CC1/CC2), controlled over SPMI, normally by pmic-glink firmware on the ADSP;
  the board's power comes in through a separate USB-C input (J11, CH224D PD sink) or 12 V. After UEFI the
  ports likely stay host and source VBUS, and at EL2 the firmware no longer starts the ADSP. Candidates: start
  the ADSP with qebspil so its Type-C policy runs, or drive the SMB2351 over SPMI (no public register map).
  The first board test connects the Mac through a USB-C power meter until it is known which side sources VBUS.
- **[open]** Cable pull. With VBUS forced valid in qscratch, a high-speed device sees no detach: the
  controller reports suspend or a link-state change, not Disconnect. Until the board shows which events
  arrive, a pull leaves queued transfers and the family's link up until the next host's bus reset recovers
  them. Settled in U1 by logging DSTS link state and the events across a pull.
- SuperSpeed needs the QMP combo PHY in the right cable orientation, normally told by pmic-glink; without
  it, trying both orientations is the plan for U4.

## Recovered contract

**[KC]** read from the vma2 kernelcache; offsets and values in `malum-kext/usbdev_abi.hpp`, each checked against
the instruction it came from by `tests/test_q8b_usb.py` (`MALUM_KC_REF`).

- **Hooks.** `IOUSBDeviceController` has 18 pure virtuals (vtable slots 279–339): `softDisconnect`,
  `goOnBus(bool)`, `connectedWithAccessoryCable`, `handleStallEndpoint`, `handleAbortEndpoint`, the two
  set-address phases, `getConnectionSpeed`, `provideEndpointIDsForConfiguration`, `prepareConfiguration`,
  `activateEndpoint`, `deactivateEndpoint`, `createIOBuffer`, `isEndpointStalled`, `resetEndpointDataToggle`,
  `forceReEnumeration`, `doRemoteWakeGated`, `ioGated`. VirtIO overrides exactly these plus `start`, `stop`,
  `setProperties`, `handleUSBReset` and `handleControlRequestStateChange`. The controller reports bus events
  through the base's `handleUSBReset`, `handleUSBConnectionDone` (builds the configurations for the reported
  speed), `handleUSBCableConnect`/`Disconnect`, `handleUSBSuspend`/`Resume`.
- **Transfers.** `io()` fills a request tag (endpoint address, memory descriptor, length, timeout, completion)
  and calls `ioGated` on the work loop. The controller sets bytes moved and status, then calls
  `completeEndpointIO(tag)`, which runs the completion with them.
- **Control endpoint.** The controller owns the setup stage: a setup packet goes to the family's
  `IOUSBDeviceControlRequest` (`inputSetupPacket`, `processSetupPacket`). IN data and the IN status stage come
  back as `io()` on endpoint `0x80` (zero length for status); OUT data goes in with `inputDataPacket(buf, len)`
  when the request's state is 5 or 6; after an IN data stage (state 8) the host's OUT status goes in as
  `inputDataPacket(0, 0)`; back in state 1 the next setup is armed. A stall comes as `stallEndpoint(ep, true)`.
- **Endpoints.** `activateEndpoint(address, type, maxPacketSize, interval, pipeProperty)`; VirtIO indexes its
  endpoints as `2 × number + IN`, as DWC3 does. Speed values: 2 high speed, ≥ 3 SuperSpeed; full speed = 1 is
  inferred, not read.
- **Description.** `readyForHost()` reads the controller's `DeviceDescription` property, creates the control
  request tracker (this+488), calls `createUSBDevice(dict)`, then `registerService`. `goOnBus` is called only
  from `handleUSBCableConnect`, so the backend reports the cable after `readyForHost`. Keys: `vendorID`, `productID`, `deviceID`, `deviceClass`/`SubClass`/`Protocol`,
  `manufacturerString`, `productString`, `serialNumber`, `ConfigurationDescriptors` (array of `Description`,
  `Attributes`, `MaxPower`, `Interfaces` = function names, optional `InterfaceAssociation`),
  `DefaultConfiguration`. The family's own fallback description is one configuration with
  `AppleUSBNCMControlAux` + `AppleUSBNCMDataAux`, which supports the NCM pair as a configuration of its own.
- **MAC addresses.** `AppleUSBDeviceNCMControl::start` reads `device-mac-address` and `host-mac-address` (6-byte
  data) from itself and its parents, so the controller sets both.

## Constraints

- Until U0 names the port, the controller is a bundle option (`make_bundle.py --usb-gadget usb0|usb1|none`,
  default `none`), carried to the kext through the DeviceTree; nothing touches USB unless it is set.
- Any EL2 stub change stays under `TARGET_Q8B` (Pi 5 and generic QEMU stubs byte-identical), files stay
  under 1000 lines, and `iomfb_pi5.cpp` does not grow.
- Linux sources (GPL) are references for register meanings and sequences only; Mesa-style MIT code may be
  reused with its notice.

## Left to the builder

File split within the three layers, the polling interval, the vendor/product ID values (a test ID, not an
Apple one), the exact probe-gate number, and the order of the host tests, as long as every recovered Apple
offset and every register value above carries a test or a cited source.
