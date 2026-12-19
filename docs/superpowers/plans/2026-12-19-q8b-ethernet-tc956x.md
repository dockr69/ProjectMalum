# Q8B Ethernet (TC956x/QPS615) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Both RJ45 ports of the Radxa Dragon Q8B as native macOS Ethernet interfaces: two `IOEthernetController`
instances over the TC956x XGMACs, host-tested against a register model and proven against Apple's
IONetworkingFamily in QEMU.

**Architecture:** The UEFI loader hands the BARs of the `1179:0220` functions UEFI enumerated to the kext (G10,
ABI 10). A pure C++ hardware core (`tc956x_common`, `tc956x_mac`, `qep8121_phy`) behind an `Env` does all register
work; `eth_q8b.cpp` is the thin `MalumQ8BEthernet : IOEthernetController` glue behind an `EthHw` backend
interface, so a scripted crossover backend can stand in under QEMU.

**Tech Stack:** C (loader, `q8b_layout.c`), C++17 freestanding (kext), Python 3 (bundle, KPI generator, tests),
QEMU virt + edk2.

**Spec:** `docs/superpowers/specs/2026-12-19-q8b-ethernet-tc956x-design.md`

## Global Constraints

- Files < 1000 lines; `iomfb_pi5.cpp` (1157) must not grow; `efi_loader.c` is at 930.
- Pi 5 and generic QEMU EL2 stubs stay byte-identical (`sh ~/Downloads/radxa-dragon-q8b/dev-baseline/stubcheck.sh`).
- Pi 5 kext sources and behaviour unchanged; new files go only into `SOURCES_Q8B`.
- Never read config space of a function UEFI did not enumerate (SError on powered-down switch ports).
- No writes to the switch's EEPROM, firmware or straps.
- No hard-coded kernel addresses: every KPI and vtable slot comes from `gen_vma2_kpi.py`.
- Evidence tags in docs: `[host]`, `[oss]`, `[forum]`, `[open]`, `[qemu]`, `[board]`; no board claims.
- Commits: `git -c user.name=dockr69 -c user.email=fabian.tews1@gmail.com commit`, no Claude/Anthropic mention, no trailers.
- Before each commit: `LLVM_BIN=/opt/homebrew/opt/llvm/bin python3 -m unittest discover -s tests`,
  `uvx ruff@0.9.6 check malum-xlate/q8b tests`, `git diff --check`, stub check. `qemu_smoke.py` after loader changes.

## Review Focus

1. Port 1 instance starts before port 0 finished the common bring-up: it must wait (bounded) for function 0, never touch the shared regmap itself — test in Task 6.
2. UEFI enumerated only function 0 (or only function 1): one interface comes up, the other is logged absent; no instance for a zero BAR — tests in Tasks 2 and 6.
3. PHY reports an ID other than `004d:d101` (e.g. an RTL8261 revision): that port stays down with the ID logged, the other port is unaffected — test in Task 5.
4. Link speed changes 2500 → 1000 → down → 2500: EMAC_CTL and PMA re-init run each time, the family sees each state — tests in Tasks 4/5 (core) and 6 (family).
5. TX ring full under load: `outputStart` stops pulling (returns `kIOReturnNoResources`-style stall) and resumes after completions; no frame is lost silently, nothing is overwritten — tests in Tasks 4 and 6.

---

### Task 1: KPIs and vtable slots for IOEthernetController

**Files:**
- Modify: `malum-kext/gen_vma2_kpi.py` (vtable list ~line 210, hook table next to `USB_DEVICE_HOOKS` ~line 331, emission ~line 797)
- Modify: `malum-kext/vma2_kpi.hpp` (declarations next to the USB ones)
- Test: `tests/test_kpi_gen.py`

**Interfaces:**
- Produces: `kpi_vtable_AppleVirtIONetwork`, `kpi_vtable_IOEthernetController` (`__ZTV18AppleVirtIONetwork`,
  `__ZTV20IOEthernetController`); slot constants `kpi::kSlotEthCtl<Name>` for the 26 overrides the spec lists
  (`Start`, `Stop`, `GetFeatures`, `NewVendorString`, `NewModelString`, `SetMaxPacketSize`, `GetMaxPacketSize`,
  `GetChecksumSupport`, `Enable`, `Disable`, `ConfigureInterface`, `OutputStart`, `GetHardwareAddress`,
  `SetHardwareAddress`, `SetMulticastMode`, `SetMulticastList`, `SetPromiscuousMode`, plus the debugger six and
  the destructors/`getMetaClass` handled like the USB class); function KPIs `kpi_IONetworkController_attachInterface`,
  `kpi_IONetworkController_setLinkStatus`, `kpi_IONetworkInterface_inputPacket`,
  `kpi_IONetworkInterface_flushInputQueue`, `kpi_IONetworkController_getOutputQueue` (or the pull-model dequeue the
  family uses from `outputStart`), `kpi_IONetworkMedium_medium`, `kpi_IONetworkController_publishMediumDictionary`,
  `kpi_mbuf_copydata`, `kpi_mbuf_allocpacket`, `kpi_mbuf_freem`.

- [ ] **Step 1: Write failing tests** `test_eth_controller_slots_resolve` (every `ETH_CONTROLLER_HOOKS` entry is found
  by name in `AppleVirtIONetwork`'s vtable of the real kernel, skipped without it, like the USB slot test; the
  `GetHardwareAddress` slot is the base class's only `___cxa_pure_virtual`; both vtables have 400 slots) and
  `test_eth_kpis_emitted` (generated header contains each name above).
- [ ] **Step 2:** Run `LLVM_BIN=/opt/homebrew/opt/llvm/bin python3 -m unittest tests.test_kpi_gen -v` → FAIL.
- [ ] **Step 3:** Add `ETH_CONTROLLER_HOOKS: list[tuple[str, str]]` (name, mangled part after the class, e.g.
  `("OutputStart", "11outputStartEP18IONetworkInterfacej")`) and `eth_controller_slots(raw, syms, addr2sym)`
  mirroring `usb_device_slots`; resolve the function KPIs by exact mangled name from `llvm-nm`.
- [ ] **Step 4:** Rerun → PASS; regenerate the kext KPI header as the build does and rebuild both kext targets.
- [ ] **Step 5:** Commit `kpi: IOEthernetController slots and IONetworking KPIs from the vma2 kernelcache`.

### Task 2: Loader G10 Ethernet inventory and handoff to the kext (ABI 10)

**Files:**
- Modify: `malum-xlate/q8b/q8b_abi.h` (ABI 10; fixups `MQ8B_FIX_ETH0_BAR0 = 13`, `_BAR0_SIZE = 14`, `_BAR4 = 15`,
  `_BAR4_SIZE = 16`, `MQ8B_FIX_ETH1_* = 17..20`. As built: one kind per function and value instead of an
  addend that selects the function, so `addend` keeps its single meaning and `mq8b_apply_fixups` no special case)
- Modify: `malum-xlate/q8b/q8b_layout.{h,c}` (`struct mq8b_eth { uint64_t bar0, bar0_size, bar4, bar4_size; uint32_t seg, bus, dev, fn; }`,
  `void mq8b_rt_set_eth(struct mq8b_runtime *rt, const struct mq8b_eth *fn0, const struct mq8b_eth *fn1)`)
- Create: `malum-xlate/q8b/efi_pci.c` (move `nvme_inventory`/`out_pci_function` here from `efi_loader.c` and add
  `eth_inventory`; keeps `efi_loader.c` under 1000)
- Modify: `malum-xlate/q8b/q8b_bundle.py`, `q8b_dt.py` (`/chosen/malum-eth`: `reg` = 4 × u64 per function, 8 cells,
  zero when absent), `build_q8b.py` (new source, `MQ8B_TEST_ETH_ID` define pass-through), `qemu_smoke.py`
- Test: `tests/test_q8b_loader.py`, `tests/q8b_layout_harness.c`, `tests/test_q8b_stage1b.py`

**Interfaces:**
- Produces: DT `/chosen/malum-eth` `reg` = `bar0, bar0_size, bar4, bar4_size` for fn 0 then fn 1 (little-endian u64);
  loader line `[Q8B] G10 Ethernet SSSS:BB:DD.F 1179:0220 BAR0=… BAR4=…` per function, or
  `[Q8B] G10 no TC956x Ethernet enumerated by UEFI`.

- [ ] **Step 1: Failing tests:** ABI 10 and fixup numbers in the harness/Python mirror; `mq8b_rt_set_eth` fills
  the four fixup kinds of each function and zeros a missing function (`fn1 = NULL` → zeros: Review Focus 2);
  `q8b_dt` puts eight u64 fixup cells in `/chosen/malum-eth/reg`; smoke expects the "no TC956x" line in the plain
  run and one `G10 Ethernet … 1af4:1044` line per function in a run built with `MQ8B_TEST_ETH_ID=0x10441af4`
  and two `virtio-rng-pci,disable-legacy=on` functions in slot 5 (as built: `pci-testdev` has no BAR4; the
  virtio function has a 32-bit BAR1, taken as the stand-in's BAR0, and a 64-bit BAR4).
- [ ] **Step 2:** Run the loader/stage1b tests → FAIL.
- [ ] **Step 3:** Implement: match `1179:0220` (or the test ID), function number from `GetLocation`, BAR0/BAR4 from
  `GetBarAttributes` cross-checked with config space as `mq8b_bar0_cpu` does for NVMe; enable memory + bus master;
  only `EFI_PCI_IO` handles are touched.
- [ ] **Step 4:** Unit tests PASS; `qemu_smoke.py` ALL PASSED; stub check byte-identical.
- [ ] **Step 5:** Commit `q8b: G10 hands UEFI-enumerated TC956x functions to the kext (ABI 10)`.

### Task 3: `tc956x_common` — function 0 bring-up

**Files:**
- Create: `malum-kext/tc956x_hw.hpp` (register offsets from the research note, `Env`), `malum-kext/tc956x_common.cpp`
- Create: `tests/tc956x_driver.cpp` (register model + scenarios), `tests/test_q8b_eth.py` (compiles with clang++ and runs scenarios, as `tests/test_q8b_usb.py` does for `dwc3_dev_driver.cpp`)

**Interfaces:**
- Produces (`namespace ravyn::tc956x`):
  `struct Env { Mmio bar0, bar4; DmaArea dma; void (*sync)(void *va, uint32_t len) noexcept; void (*delay_us)(uint32_t) noexcept; };`
  `constexpr uint64_t kAxiPcieOffset = 0x10'0000'0000ULL;`
  `bool common_init(const Env &fn0) noexcept;` (NCID read; as built, following Linux tc956x_pci v2 (research
  note addendum): MCU 0/1, INTC 4, UART0 16 held in reset, their clocks and SRAM 13, PLL 24, SGMII 25, REFCLKO 26
  off, MSIGEN 18 off around the TAMAP and on after it; TAMAP slave 0 at BAR0+0x800: SRC 0x10_0000_0000 → TRSL 0,
  ATR size 35; PHY resets via GPIO 0/1: assert 11 ms, deassert 70 ms; MSIGEN masked)
  `Tamap common_prior_tamap() noexcept;` (entry 0 as found, for the log)
  `uint32_t common_revision() noexcept;` `bool common_ready() noexcept;`

- [ ] **Step 1: Failing scenarios** in the driver: `common_order` (writes appear in Linux order: clocks before
  reset release, TAMAP before any MAC access, PHY reset timing ≥ 11 ms / ≥ 70 ms via `delay_us` totals),
  `tamap_contents` (SRC_LO/HI, TRSL_LO/HI, TRSL_PARAM size 35), `firmware_tamap_reported` (pre-set entry is
  logged before being rewritten), `msigen_masked`.
- [ ] **Step 2:** `python3 -m unittest tests.test_q8b_eth -v` → FAIL (does not build).
- [ ] **Step 3:** Implement `common_init` with bounded polls only.
- [ ] **Step 4:** PASS.
- [ ] **Step 5:** Commit `kext: TC956x function 0 bring-up (clocks, resets, TAMAP, PHY reset) with register model`.

### Task 4: `tc956x_mac` — XGMAC, XPCS/PMA, DMA rings, MDIO

**Files:**
- Create: `malum-kext/tc956x_mac.{hpp,cpp}`; extend `tests/tc956x_driver.cpp`, `tests/test_q8b_eth.py`

**Interfaces:**
- Consumes: `Env`, `kAxiPcieOffset`, `common_ready()` (Task 3)
- Produces: `class Mac { public: bool init(const Env &e, uint32_t port, const uint8_t mac[6]) noexcept;
  bool set_speed(uint32_t mbps) noexcept; /* 2500/1000/100/10: EMAC_CTL bits 3:0 = 4/5/6/7, then PMA re-init */
  int tx(const uint8_t *frame, uint32_t len) noexcept; /* 0, or -1 when the ring is full */
  uint32_t reclaim_tx() noexcept; template-free rx: uint32_t rx_poll(void (*deliver)(void *arg, const uint8_t *f, uint32_t len), void *arg, uint32_t budget) noexcept;
  void set_filter(bool promisc, bool allmulti, uint32_t mc_count) noexcept; /* as built: no hash filter, any multicast passes all multicast */
  int mdio_read(uint32_t phy, uint32_t dev, uint32_t reg) noexcept; bool mdio_write(uint32_t phy, uint32_t dev, uint32_t reg, uint16_t v) noexcept; };`
  MAC base BAR4+0x40000 (port 0) / +0x48000 (port 1); XPCS viewport at +0x3a00; PMA at +0x4000.

- [ ] **Step 1: Failing scenarios:** `descriptor_addresses_offset` (every ring base and buffer address the model
  sees is bus address + `kAxiPcieOffset`), `ring_wrap_and_erratum` (RX ring length programmed per the XGMAC 3.01
  erratum workaround the research note names), `tx_full_returns_minus_one_then_recovers` (Review Focus 5),
  `rx_poll_budget`, `speed_change_reinits_pma` (2500 → 1000 → 2500, PMA sequence each time; Review Focus 4),
  `mdio_c22_c45`, `per_port_reset_bits` (MAC 7, PMA 30, XPCS 31 in RSTCTRL0 for port 0, RSTCTRL1 for port 1).
- [ ] **Step 2:** FAIL. **Step 3:** Implement (queue 0 only; 4 queues' registers programmed per spec).
- [ ] **Step 4:** PASS; file sizes < 1000. **Step 5:** Commit `kext: TC956x XGMAC/XPCS/PMA core and DMA rings`.

### Task 5: `qep8121_phy` — identify, autonegotiate, report link

**Files:**
- Create: `malum-kext/qep8121_phy.{hpp,cpp}`; extend the driver test with a QEP8121 MDIO model

**Interfaces:**
- Consumes: `Mac::mdio_read/mdio_write` (Task 4)
- Produces: `struct Link { bool up; uint32_t mbps; bool full_duplex; };`
  `bool phy_probe(Mac &m, uint32_t addr /* 0x1c */, uint32_t *id_out) noexcept;` (true only for `0x004dd101`)
  `bool phy_start_aneg(Mac &m, uint32_t addr) noexcept;` (advertise 2500/1000/100/10 FD)
  `Link phy_link(Mac &m, uint32_t addr) noexcept;`

- [ ] **Step 1: Failing scenarios:** `phy_id_accepted`, `phy_id_rtl8261_refused` (ID logged, `phy_probe` false;
  Review Focus 3), `aneg_2500_advertised`, `link_sequence` (down → 2500 → 1000 → down reported in order).
- [ ] **Step 2:** FAIL. **Step 3:** Implement. **Step 4:** PASS.
- [ ] **Step 5:** Commit `kext: QEP8121 PHY probe, autonegotiation and link readout`.

### Task 6: `MalumQ8BEthernet` — IOEthernetController glue, two instances

**Files:**
- Create: `malum-kext/eth_hw.hpp` (`EthHw` backend), `malum-kext/eth_q8b.{hpp,cpp}`, `malum-kext/eth_tc956x.cpp`
  (EthHw over Tasks 3–5, reads `/chosen/malum-eth`)
- Modify: `malum-kext/build_malum_kext.py` (`SOURCES_Q8B`), `malum-kext/malum_q8b_entry.cpp` (start after NVMe),
  `malum-kext/vma2_kpi.hpp` usage only
- Test: `tests/eth_q8b_driver.cpp` + `tests/test_q8b_eth.py` (glue logic against a fake `EthHw` and stubbed family calls, compiled for the host)

**Interfaces:**
- Consumes: Task 1 slots/KPIs; Tasks 3–5 via `eth_tc956x.cpp`
- Produces: `struct EthHw { void *ctx; uint32_t ports; bool (*present)(void*, uint32_t port);
  bool (*init)(void*, uint32_t port, uint8_t mac_out[6]); Link (*link)(void*, uint32_t port);
  int (*tx)(void*, uint32_t port, const uint8_t*, uint32_t); uint32_t (*reclaim)(void*, uint32_t port);
  uint32_t (*rx)(void*, uint32_t port, void (*deliver)(void*, const uint8_t*, uint32_t), void*, uint32_t budget);
  void (*filter)(void*, uint32_t port, bool promisc, bool allmulti, const uint8_t (*mc)[6], uint32_t n); };`
  `namespace ravyn::eth_q8b { bool register_classes() noexcept; bool start(const EthHw &hw) noexcept; }`
  log tag `[Q8B-ETH]`; class name `MalumQ8BEthernet`; vendor "Toshiba", model "TC956x eMAC0"/"TC956x eMAC1".

- [ ] **Step 1: Failing host scenarios:** `port1_waits_for_common` (Review Focus 1: port 1 `init` is not called
  before port 0's returned true; bounded wait, then logged failure), `only_present_ports_get_instances`
  (Review Focus 2), `link_changes_reach_family` (each `Link` change → one `setLinkStatus` with the matching medium;
  Review Focus 4), `output_stalls_when_tx_full` (Review Focus 5: pull stops on `tx == -1`, resumes after
  `reclaim`), `mac_fallback_from_serial` (all-zero/multicast MAC from hardware → locally administered address
  derived from the NVMe serial, distinct per port).
- [ ] **Step 2:** FAIL. **Step 3:** Implement the 26-slot vtable (copy of `AppleVirtIONetwork`'s with our functions in
  the `kSlotEthCtl*` slots, as `usbdev_q8b.cpp` builds its class), 1 ms `IOTimerEventSource` poll on the controller's
  work loop, PHY link every 500 ms, media dictionary 10/100/1000/2500 FD, checksum support reported only after
  Task 4 offload is wired (start with none).
- [ ] **Step 4:** Host scenarios PASS; `qemu_xnu.py --kext` still passes without Ethernet (`[Q8B-ETH] no TC956x in the DeviceTree`).
- [ ] **Step 5:** Commit `kext: MalumQ8BEthernet, two IOEthernetController instances over the TC956x core`.

### Task 7: QEMU crossover proof of the Apple side

**Files:**
- Create: `malum-kext/eth_crossover.{hpp,cpp}` (EthHw: 2 ports, TX of one is RX of the other, fixed MACs `02:4d:61:6c:00:0{0,1}`)
- Modify: `malum-kext/build_malum_kext.py` (`--eth-crossover`, `-DMALUM_ETH_CROSSOVER=1`), `malum-xlate/q8b/make_bundle.py`
  (`inject_q8b_kext(..., eth_crossover=False)`), `malum-xlate/q8b/qemu_xnu.py` (`--eth-crossover`, `eth_checks(log)`)
- Test: `tests/test_q8b_stage1b.py` (`eth_checks` against lines from a real run, per-line failure like `kext_checks`)

**Interfaces:**
- Produces log lines checked by `eth_checks`: `[Q8B-ETH] eMAC0 started`, `[Q8B-ETH] eMAC1 started`,
  `[Q8B-ETH] IOEthernetInterface attached (port 0)`, `(port 1)`, `[Q8B-ETH] crossover self-test: frame 0->1 received`.

- [ ] **Step 1:** Failing `eth_checks` tests. **Step 2:** FAIL.
- [ ] **Step 3:** Implement backend, flag plumbing and the one-frame self-test after both interfaces attach.
- [ ] **Step 4:** Unit tests PASS; real run `qemu_xnu.py --kext --eth-crossover …` PASS (record `[qemu]` evidence);
  with the NVMe userland image, record the BSD names configd assigns.
- [ ] **Step 5:** Commit `q8b: QEMU crossover proof for MalumQ8BEthernet`.

**As built (Tasks 4-7, 2026-12-19):** commits 2761907, 5c6a115, a2e2037, a1f0043. Port logic is split out
(`eth_port.cpp`, host-tested against fakes; `EthHw` gained `read_mac` and `tx_room`, `init` takes the MAC; `Family`
table for the IOKit side). Port 1 is brought up only after port 0 (no bounded wait: bring-up is sequential); a
lone function 1 stays down, logged. Polling runs on one IOCreateThread loop (1 ms), not an IOTimerEventSource;
link reports go through the controller's work loop. Instance size 0x118 [host: MetaClass ctor]. Log lines:
`eMAC%u controller MalumQ8BEthernet attached`, `controllers up: mask`, `crossover self-test: frame A->B received`.
[qemu] `qemu_xnu.py --kext` without TC956x: all checks PASS, `[Q8B-ETH] no TC956x in the DeviceTree`.
[qemu] `qemu_xnu.py --eth-crossover`: both controllers attached, one frame each way reached the family, 0 panics.
Open: outputStart path from the network stack (needs a userland run), BSD names from configd.

### Task 8: Board files and docs

**Files:**
- Modify: `HANDOFF.md` (§2a, §7), `malum-xlate/README.md` (board checklist: G10 Ethernet line, PHY ID, link),
  `docs/superpowers/specs/2026-12-19-q8b-ethernet-tc956x-design.md` (status line), board files in
  `~/Downloads/radxa-dragon-q8b` rebuilt for ABI 10 (stick loader + bundles + `LIESMICH.txt`)

- [ ] **Step 1:** Rebuild board files with the commands in the memory note; check loader/bundle ABI 10 match.
- [ ] **Step 2:** Full verification list from Global Constraints, `qemu_smoke.py` ALL PASSED.
- [ ] **Step 3:** Commit `docs: Q8B Ethernet status, board checklist`. Ask before any push.
