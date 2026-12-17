# Q8B SMMU Gate and NVMe Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Give the first board probe the SMMU evidence that decides whether device DMA can work (gate G9), and bring the Malum NVMe driver to the Q8B, proven under QEMU before the board arrives.

**Architecture:** The UEFI loader does all discovery while firmware services still exist. In probe mode it reads the two SMMUs (G9). In both modes it lists the NVMe controllers UEFI enumerated, through `EFI_PCI_IO_PROTOCOL` (G10). In boot mode it also enables MEM and bus mastering on the first one and writes its BAR0 into the XNU DeviceTree through two new fixups. A new Q8B kext target reuses the NVMe queue and block code, split out of `nvme_bcm2712.cpp`, and drives the controller at that BAR0 with polled completions. On the Q8B it touches no PCIe root-complex register, and nowhere does it touch PCI config space.

**Tech Stack:** C11 freestanding (loader, `q8b_layout.c`), C++20 freestanding (`malum-kext`), Python 3 `unittest` with the existing host harnesses, QEMU `virt` + edk2 (`qemu_smoke.py`, `qemu_xnu.py`).

**Spec:** `docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md` (Stage 2: "SMMU state … then NVMe on the UEFI-trained PCIe link (reuse the `nvme_bcm2712` queue code, drop the brcmstb RC code)").

## Global Constraints

- `AGENTS.md` applies: no fake success, bounded waits, validated input, files under 1000 lines, update existing docs (no parallel READMEs), no unverified hardware claims, and keep host, emulator and board evidence apart.
- Commits carry the user's git identity and never mention Claude or Anthropic (no trailers). Push only on request; the push target is the `fork` remote (`dockr69/ProjectMalum`).
- The Pi 5 and generic-QEMU EL2 stubs stay byte-identical. The Pi kext build must still compile with an unchanged `SOURCES` list and entry symbol `ravyn_pi5_before_find_bsd_root`.
- PCIe: never read config space of functions UEFI did not enumerate. Config reads of a powered-off TC9563 port raise an SError (DTS v4 notes). Discovery goes only through `EFI_PCI_IO_PROTOCOL` handles.
- Board facts (firmware DTB): `apps_smmu` is `qcom,sc8280xp-smmu-500` at `0x15000000` (size `0x100000`). The USB stream IDs are `0x800` (`usb@a400000`, multiport), `0x820` (`usb@a600000`) and `0x860` (`usb@a800000`), all with mask 0. The PCIe SMMU is `arm,smmu-v3` at `0x14f80000` with status `"reserved"`. The PCIe nodes have no `iommu-map` but are `dma-coherent`, and their MSIs go to the ITS at `0x17a40000`.
- At EL2 there is no Qualcomm hypervisor, so the OS has to take over the PCIe SMMUv3. slbounce's `dtbo/sc8280xp-el2.dtso` (BSD-3-Clause) enables `iommu@14f80000` and maps the stream IDs as `RID + base`:
  - `pcie@1c00000` from `0x60000`;
  - `pcie@1c08000` from `0x50000`;
  - `pcie@1c10000` from `0x40000`;
  - `pcie@1c18000` from `0x30000`;
  - `pcie@1c20000` from `0x20000`.

  The jglathe EL2 wiki adds that Linux "needs to take control of it, though, to get PCIe devices working". Task 5 handles this.
- SMMU-500 registers (Arm SMMUv2 architecture):
  - `sCR0` at `0x0`: `CLIENTPD` bit 0, `EXIDENABLE` bit 3, `USFCFG` bit 10 (1 = unmatched streams fault).
  - `sIDR0` at `0x20`: `NUMSMRG` bits 7:0.
  - `SMR(n)` at `0x800 + 4n`: `VALID` bit 31, `MASK` bits 30:16, `ID` bits 14:0. With `EXIDENABLE` the layout is `MASK` 31:16 and `ID` 15:0, and validity moves to `S2CR(n).EXIDVALID` bit 10.
  - `S2CR(n)` at `0xC00 + 4n`: `TYPE` bits 17:16 (0 translate, 1 bypass, 2 fault), `CBNDX` bits 7:0.
- SMMUv3 registers: `SMMU_CR0` at `0x20` (`SMMUEN` bit 0), `SMMU_GBPA` at `0x44` (`ABORT` bit 20).
- The NVMe driver polls completions, with no MSI in this plan. Every wait is bounded: by `CAP.TO` (500 ms units) for enable and disable, and by a fixed 5 s per command.
- Bundle ABI goes from 4 to 5 (two new fixup kinds). Loader and bundle refuse a mismatch, as today.

## Review Focus

1. **An SMMU or a PCIe function whose MMIO the firmware protects** (Qualcomm XPU) can raise a synchronous external abort in the loader. G9 runs only in probe mode, after `probe.txt` is saved, so a crash still leaves the earlier gates on the stick. Task 1 checks the order in `qemu_smoke.py` (`probe.txt` contains the G8 line before any G9 line).
2. **No NVMe, or several:** the loader prints every controller and uses the first. Without one, the fixups write 0 and the kext logs `no NVMe in the DeviceTree` and does nothing. Task 2 adds `test_nvme_fixups_zero_without_controller`, and Task 4 runs QEMU once without `--nvme`.
3. **UEFI leaves the controller enabled** (edk2's NvmExpressDxe keeps `CC.EN = 1` with its own queues). The core must clear `CC.EN`, wait for `CSTS.RDY = 0` within `CAP.TO`, and only then program `AQA/ASQ/ACQ`. Under QEMU this path always runs; Task 4 asserts the log line `controller was enabled by firmware; reset`.
4. **A 64-bit BAR0 above 4 GiB:** edk2 may place it high, so every BAR field is `uint64_t` end to end (EFI descriptor, fixup width 8, DT `reg`, kext mapping). Task 2's harness test uses a BAR at `0x8000000000`.
5. **SMMU-500 with extended stream IDs (`EXIDENABLE`):** the decoder reads validity from `S2CR.EXIDVALID`, not from `SMR.VALID`. Task 1 adds `test_smmu500_extended_ids`.
6. **The PCIe SMMUv3 aborts or translates all DMA at EL2:** NVMe Identify then times out, which looks like a dead SSD. Task 5 puts it in global bypass and reports what it found. Its QEMU negative control keeps `GBPA.ABORT` set and expects the bounded Identify timeout with the log line `[Q8B-NVME] Identify timed out (DMA blocked?)`.

---

### Task 1: Gate G9, the SMMU state in the probe

**Files:**
- Modify: `malum-xlate/q8b/q8b_layout.c`, `q8b_layout.h` (pure decoders; generalise the FDT lookup)
- Modify: `malum-xlate/q8b/efi_loader.c` (`report_smmu`, called from `probe()` only)
- Modify: `malum-xlate/q8b/qemu_smoke.py` (probe expects `G9 not checked: no SMMU in the firmware DTB` on QEMU `virt`)
- Test: `tests/q8b_layout_harness.c` (commands `smmu500 …` and `smmuv3 CR0 GBPA`), `tests/test_q8b_loader.py` (`TestSmmu`)

**Interfaces:**
- Produces:
  - `enum { MQ8B_SMMU_TRANSLATE = 0, MQ8B_SMMU_BYPASS = 1, MQ8B_SMMU_FAULT = 2 };`
  - `const char *mq8b_smmu500_route(uint32_t scr0, const uint32_t *smr, const uint32_t *s2cr, uint32_t count, uint16_t sid, uint32_t *kind, int32_t *index)`. `index` is -1 for an unmatched stream, whose kind then follows `USFCFG`. `CLIENTPD = 1` means bypass for every stream. It returns `"stream matches more than one SMR"` on a conflict, else NULL.
  - `uint32_t mq8b_smmuv3_global(uint32_t cr0, uint32_t gbpa)`: `SMMUEN = 1` gives `TRANSLATE` (per-stream STEs), otherwise `FAULT` if `GBPA.ABORT`, else `BYPASS`.
  - `const char *mq8b_fdt_find_reg(const uint8_t *fdt, uint64_t size, const char *compatible, uint64_t *base)`, the generalised walker. `mq8b_fdt_gicv3_dist` becomes a one-line wrapper with its current error strings.

- [ ] **Step 1: Write failing tests** in `TestSmmu`:
  - `test_smmu500_bypass_match`: SID `0x820` matches `SMR[3]`, whose `S2CR` `TYPE` is 1, giving `(BYPASS, 3)`.
  - `test_smmu500_translate_cb`: `TYPE` 0 with `CBNDX` 5 gives `(TRANSLATE, n)`.
  - `test_smmu500_unmatched_follows_usfcfg`: `USFCFG` 1 gives FAULT, 0 gives BYPASS.
  - `test_smmu500_clientpd_bypasses_all`.
  - `test_smmu500_double_match_rejected`.
  - `test_smmu500_extended_ids`.
  - `test_smmuv3_global`: the three outcomes.
  - `test_find_reg_by_compatible`: the board layout from `fdt_blob()` finds `0x15000000` for `qcom,sc8280xp-smmu-500`.
  - The existing `TestGicFromFdt` stays green.
- [ ] **Step 2: Run** `LLVM_BIN=/opt/homebrew/opt/llvm/bin python3 -m unittest tests.test_q8b_loader -k Smmu -k find_reg`. Expected: FAIL, unknown harness command.
- [ ] **Step 3: Implement** the decoders and the walker generalisation in `q8b_layout.c`, and add the harness commands.
- [ ] **Step 4: Implement `static void report_smmu(const struct cpu_ids *ids)`** in `efi_loader.c`:
  - Run only at EL2 with a firmware DTB.
  - For `apps_smmu`, read `sCR0`, `sIDR0` and all `NUMSMRG` SMR/S2CR pairs (at most 128). Print one line per USB stream: `[Q8B] G9 apps_smmu sCR0=… SID 0x800 bypass|translate cb=N|fault (SMR n|unmatched)`.
  - For `arm,smmu-v3`, print `[Q8B] G9 pcie_smmu CR0=… GBPA=… bypass|abort|per-stream`.
  - Call it in `probe()` after the existing G8 block, then save `probe.txt` again.
- [ ] **Step 5: Verify:** unit tests pass, and `python3 malum-xlate/q8b/qemu_smoke.py` gives `ALL PASSED` with the new `G9 not checked` check.
- [ ] **Step 6: Commit** `q8b: gate G9 reports the SMMU state for USB and PCIe in the probe`. Add a spec gate-table row for G9 and a README checklist line in step 3.

### Task 2: Gate G10, the NVMe inventory, and the DT handoff

**Files:**
- Modify: `malum-xlate/q8b/efi.h` (`EFI_PCI_IO_PROTOCOL`: `Pci.Read`, `GetLocation`, `GetBarAttributes`, `Attributes`; its GUID)
- Modify: `malum-xlate/q8b/efi_loader.c` (`nvme_inventory`)
- Modify: `malum-xlate/q8b/q8b_abi.h` (ABI 5, `MQ8B_FIX_NVME_BAR0 = 10`, `MQ8B_FIX_NVME_BAR0_SIZE = 11`), `q8b_layout.c` (`apply_fixups` accepts them)
- Modify: `malum-xlate/q8b/q8b_bundle.py`, `q8b_dt.py` (node `/chosen/malum-nvme` with `reg` = `<base64 size64>`, both fixups, width 8)
- Test: `tests/test_q8b_loader.py`, `tests/test_q8b_stage1b.py`, `qemu_smoke.py`

**Interfaces:**
- Consumes: the fixup table and `MQ8B_FIX_*` from Task 1's tree (ABI 4).
- Produces:
  - `struct mq8b_nvme { uint64_t bar0, bar0_size; uint32_t seg, bus, dev, fn; uint16_t vendor, device; };`
  - In `q8b_layout.h`: `void mq8b_rt_set_nvme(struct mq8b_runtime *rt, const struct mq8b_nvme *first)`. With `first == NULL` both fixup values are 0.
  - The DT contract for Task 4: `/chosen/malum-nvme`, property `reg`, 16 bytes, big-endian `base, size`.

- [ ] **Step 1: Write failing tests:**
  - `test_nvme_fixups_applied`: a BAR at `0x8000000000` with size `0x4000` lands in the DT `reg`.
  - `test_nvme_fixups_zero_without_controller`.
  - `test_abi_version_5`.
  - `test_dt_has_malum_nvme_node`, in `TestDt`.
- [ ] **Step 2: Run** the tests. Expected: FAIL.
- [ ] **Step 3: Implement** the fixups, the DT node and the ABI bump.
- [ ] **Step 4: Implement `static size_t nvme_inventory(struct mq8b_nvme *out, size_t cap, int enable_first)`** in `efi_loader.c`:
  - Use `LocateHandleBuffer(ByProtocol, PciIo)`.
  - A controller is class `01/08/02` (config bytes `0x09..0x0b` read through `Pci.Read`).
  - Get BAR0 from the `GetBarAttributes` QWORD descriptor.
  - Print `[Q8B] G10 NVMe SSSS:BB:DD.F VVVV:DDDD BAR0=… size=…`, or `G10 no NVMe controller enumerated by UEFI`.
  - In boot mode, call `Attributes(Enable, IO|MEMORY|BUS_MASTER)` on the first controller before `ExitBootServices`.
  - Call it from `probe()` and `boot()`.
- [ ] **Step 5: Extend `qemu_smoke.py`:** the probe run adds `-drive if=none,id=nvm,file=<64 MiB zero file>,format=raw -device nvme,serial=malum,drive=nvm` and expects `G10 NVMe` with vendor `1b36`.
- [ ] **Step 6: Verify:** unit tests pass, smoke gives `ALL PASSED`, and the stubs stay byte-identical (Pi, QEMU).
- [ ] **Step 7: Commit** `q8b: gate G10 lists NVMe controllers and hands the first BAR0 to XNU (ABI 5)`.

### Task 3: Split the NVMe core out of the BCM2712 driver

**Files:**
- Create: `malum-kext/nvme_core.hpp`, `malum-kext/nvme_core.cpp` (queues, Identify, PRP, I/O, reset recovery, `IOBlockStorageDevice` glue)
- Modify: `malum-kext/nvme_bcm2712.cpp` (keeps the RC bring-up and the BCM2712 DMA translation; calls the core), `build_malum_kext.py` (`SOURCES` gains `nvme_core.cpp`)

**Interfaces:**
- Produces:
  - `namespace ravyn::nvme_core { struct Hw { uintptr_t bar_va; dma_addr_t (*to_dma)(phys_addr_t); bool cache_maintenance; const char *tag; }; }`
  - `bool start(Device *d, const Hw &hw)`
  - `bool register_block_device(Device *d, const char *class_name, IOService *provider)`
  - For the Pi, `to_dma = platform::phys_to_bcm2712_dma` and `cache_maintenance = true`.
  - `tag` is the log prefix: `"[PI5-NVME]"` today, `"[Q8B-NVME]"` in Task 4.

- [ ] **Step 1: Move code** without changing behaviour: every NVMe register, queue and block routine moves to `nvme_core.cpp` verbatim, except for the `Hw` indirection at the DMA-address and cache-maintenance call sites.
- [ ] **Step 2: Add the enable-state reset** in `start()`. If `CC.EN` is set, log `"%s controller was enabled by firmware; reset"`, clear it, and poll `CSTS.RDY = 0` bounded by `CAP.TO × 500 ms`. A timeout fails `start()` with a logged reason.
- [ ] **Step 3: Verify:** `python3 malum-kext/build_malum_kext.py --compile-only --synthetic-kpi` succeeds for the Pi. `git diff --stat` shows the move, and both files stay under 1000 lines. `python3 -m unittest discover -s tests` passes.
- [ ] **Step 4: Commit** `kext: split the NVMe queue and block code from the BCM2712 binding`.

### Task 4: Q8B kext target and NVMe binding, proven under QEMU

**Files:**
- Create: `malum-kext/malum_q8b_entry.cpp` (`malum_q8b_before_find_bsd_root`, gated by boot-arg `malum_q8b=1`), `malum-kext/nvme_q8b.cpp`, `nvme_q8b.hpp`
- Modify: `malum-kext/build_malum_kext.py` (`--target pi5|q8b`, default `pi5`; `SOURCES_Q8B = ["nvme_core.cpp", "nvme_q8b.cpp", "malum_q8b_entry.cpp"]`; the entry symbol per target), `gen_vma2_kpi.py` (only if `IORegistryEntry::fromPath` or `getProperty` is missing)
- Modify: `malum-xlate/q8b/make_bundle.py` (`--kext` runs the q8b kext build on the kernel before the Q8B patches and appends `malum_q8b=1`), `qemu_xnu.py` (`--nvme FILE`)
- Test: `tests/test_q8b_stage1b.py` (`test_cmdline_has_malum_q8b_with_kext`), QEMU runs below

**Interfaces:**
- Consumes: Task 2's `/chosen/malum-nvme` `reg` and Task 3's `nvme_core::start` and `register_block_device`.
- Produces: `bool ravyn::nvme_q8b::register_nvme()`. It returns false, with the log line `[Q8B-NVME] no NVMe in the DeviceTree`, when `reg` is missing or zero. It maps BAR0 uncached with the same MMIO helper the Pi drivers use. It calls `start` with `to_dma` = identity and `cache_maintenance = false` (the PCIe nodes are `dma-coherent`), then registers class `MalumQ8BNVMe`.

- [ ] **Step 1: Write a failing test**, `test_cmdline_has_malum_q8b_with_kext`, then implement the `make_bundle` and `build_malum_kext` changes until it passes.
- [ ] **Step 2: Implement** the entry and the binding. After registering, read LBA 1 and log `[Q8B-NVME] LBA1 signature "EFI PART"` or the bytes found.
- [ ] **Step 3: Run QEMU without NVMe:**
  ```
  qemu_xnu.py … --cpus 1 --kext
  ```
  Expected: `[Q8B-NVME] no NVMe in the DeviceTree`, then the root-device wait as today.
- [ ] **Step 4: Run QEMU with NVMe.** The test image is a 64 MiB GPT made with `malum-xlate/gpt.py`.
  ```
  qemu_xnu.py … --cpus 8 --aff1 --ds0 --kext --nvme <img>
  ```
  Expected, in order:
  - `G10 NVMe`;
  - `controller was enabled by firmware; reset`;
  - Identify `model "QEMU NVMe Ctrl"`;
  - `LBA1 signature "EFI PART"`;
  - the block device registered;
  - XNU still reaches the root-device wait, with 0 panics.

  `qemu_xnu.py` gains these as PASS lines when `--nvme` is given.
- [ ] **Step 5: Docs.** Update the spec's Stage 2 with QEMU evidence and the board-open points (SMMU per G9, link state after `ExitBootServices`, MSI). Add a README file-table row and a `--kext --nvme` example.
- [ ] **Step 6: Commit** `q8b: kext target with the NVMe driver on the BAR0 UEFI enumerated (QEMU-tested)`.

### Task 5: PCIe SMMUv3 global bypass at EL2

**Files:**
- Modify: `malum-xlate/malum_el2.c` (Q8B only: `q8b_pcie_smmu()` before XNU entry, next to `q8b_watchdog()`)
- Modify: `q8b_abi.h` (header and handoff `pcie_smmu_base`, `pcie_smmu_mode`), `q8b_bundle.py`, `make_bundle.py` (`--pcie-smmu bypass|leave`, q8b default `bypass:0x14f80000`, qemu profiles `leave`)
- Modify: `qemu_xnu.py` (`--smmuv3` adds `iommu=smmuv3` to `-M virt`. The SMMUv3 base comes from the QEMU DTB and is passed as `bypass:<base>`)
- Test: `tests/test_q8b_loader.py` (validation of the new fields), QEMU runs below

**Interfaces:**
- Consumes: Task 2's ABI 5, extended in place (same ABI version, since nothing has shipped in between).
- Produces: the stub log line `[Q8B-EL2] G9 pcie_smmu CR0=… GBPA=… -> bypass` or `-> left as found`.

- [ ] **Step 1: Write failing validation tests:**
  - A mode other than `none`/`leave`/`bypass` is rejected.
  - `bypass` needs a 64 KiB-aligned nonzero base.
  - `leave` and `none` need base 0.
- [ ] **Step 2: Implement** the fields and the CLI until the tests pass.
- [ ] **Step 3: Implement `static void q8b_pcie_smmu(void)`**, the Arm SMMUv3 sequence:
  1. If `SMMU_CR0.SMMUEN` is set, write `CR0` with `SMMUEN` cleared and poll `SMMU_CR0ACK` (`0x24`), bounded by 10 ms of `CNTPCT`.
  2. Write `SMMU_GBPA` (`0x44`) with `UPDATE` (bit 31) set and `ABORT` (bit 20) cleared, leaving the other fields as read. Poll `UPDATE` back to 0 within the same bound.
  3. A timeout logs `FAIL` and continues.
- [ ] **Step 4: Run QEMU** with `qemu_xnu.py … --kext --nvme <img> --smmuv3`. Expected: the Task 4 NVMe lines appear (DMA passes through the bypassed SMMUv3). Negative control: the same with `--pcie-smmu leave`, if QEMU's reset `GBPA` aborts. If QEMU resets `GBPA` to bypass, the control instead sets `ABORT` from a test-only stub flag and expects the Identify timeout from Review Focus 6.
- [ ] **Step 5: Commit** `q8b: put the PCIe SMMUv3 in global bypass before XNU (EL2 has no hypervisor to own it)`. Add a spec Stage 2 note.

---

## Not in this plan

- **Root filesystem from NVMe** under QEMU or on the board. It needs `build_nvme_image.py`'s 48 GB image (Mac, sudo) and the APFS root path. This is a follow-up plan once Task 4 is green.
- **MSI through the ITS.** XNU's AppleARMGICv3 does not drive the ITS; this plan polls.
- **USB** (three DWC3 hosts: `a400000` with a WCH hub, probably the USB-A ports, and `a600000`/`a800000` for USB-C). It is a separate plan built on G9's USB stream results. The xHCI core of `xhci_rp1.cpp` carries over, the RP1 and PCIe binding does not.
- Anything that programs `apps_smmu`, the GPU SMMU or the PCIe root complexes, and per-stream SMMUv3 tables (Task 5 only switches to global bypass).
