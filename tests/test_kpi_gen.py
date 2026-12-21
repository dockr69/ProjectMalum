#!/usr/bin/env python3
"""Unit tests for malum-kext/gen_vma2_kpi.py and synthetic-KPI safety guards."""
from __future__ import annotations

import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO_ROOT / "malum-kext"))

import gen_vma2_kpi  # noqa: E402


class TestGenVma2Kpi(unittest.TestCase):
    def test_required_kpis_have_no_duplicates(self) -> None:
        aliases = [alias for alias, _sym in gen_vma2_kpi.REQUIRED_KPIS]
        self.assertEqual(len(aliases), len(set(aliases)), "Duplicate linker aliases in REQUIRED_KPIS")

    def test_synthetic_mode_emits_all_required_kpis_and_slots(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td)
            proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "malum-kext" / "gen_vma2_kpi.py"),
                    "--synthetic",
                    "--out-dir",
                    str(out_dir),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)

            ld_path = out_dir / "vma2_kpi_addrs.ld"
            hpp_path = out_dir / "vma2_kpi_slots.hpp"
            self.assertTrue(ld_path.is_file())
            self.assertTrue(hpp_path.is_file())

            ld_text = ld_path.read_text()
            self.assertIn("MALUM_SYNTHETIC_KPI_DO_NOT_DEPLOY", ld_text)
            for alias, _sym in gen_vma2_kpi.REQUIRED_KPIS:
                pattern = rf"PROVIDE\({re.escape(alias)}\s*=\s*0x[0-9a-fA-F]+\);"
                self.assertRegex(ld_text, pattern, f"Missing synthetic KPI symbol {alias}")

            # Spot-check Phase 2 KPI additions across all target subsystems.
            for expected_kpi in (
                "kpi_copyout",
                "kpi_gMetaClass_AppleSMC",
                "kpi_vtable_AppleSMC",
                "kpi_vtable_IOHIDEventService",
                "kpi_IOHIDEvent_temperatureEvent",
                "kpi_processor_info",
                "kpi_IOStateReporter_with",
                "kpi_vtable_IORS232SerialStreamSync",
                "kpi_vtable_IOAudioDevice",
                "kpi_vtable_IOAudioEngine",
                "kpi_vtable_IO80211Controller",
                "kpi_vtable_IO80211InfraProtocol",
                "kpi_SkywalkPool_allocatePacket",
                "kpi_IORegistryEntry_fromPath",
            ):
                pattern = rf"PROVIDE\({re.escape(expected_kpi)}\s*=\s*0x[0-9a-fA-F]+\);"
                self.assertRegex(ld_text, pattern, f"Missing Phase 2 KPI {expected_kpi}")

            hpp_text = hpp_path.read_text()
            self.assertIn("inline constexpr bool kMalumSyntheticKpiBuild = true;", hpp_text)
            emitted_slots = re.findall(r"inline constexpr uint32_t (\w+)\s*=", hpp_text)
            self.assertEqual(len(emitted_slots), len(set(emitted_slots)), "Duplicate slot constants emitted")
            for slot_name in (
                "kSlotMetaClassAlloc",
                "kSlotStart",
                "kSlotConfigureReport",
                "kSlotUpdateReport",
                "kSlotMatchPropertyTableScore",
                "kSlotMatchPropertyTable",
                "kSlotUCExternalMethod",
                "kSlotUCRegisterNotificationPort",
                "kSlotBlkDoAsyncReadWrite",
                "kSlotBlkDoDiscard",
                "kSlotBlkDoUnmap",
                "kSlotEthGetIfnet",
                "kSlotMfbDisplayWidth",
                "kSlotHidNewReportDescriptor",
                "kVtableSlotsAppleSMC",
                "kVtableSlotsIOHIDEventService",
                "kSlotHidSvcHandleStart",
                "kSlotHidSvcGetPrimaryUsagePage",
                "kSlotHidSvcGetPrimaryUsage",
                "kSlotHidSvcCopyEvent",
                "kSlotHidSvcGetWorkLoop",
                "kVtableSlotsIORS232SerialStreamSync",
                "kSlotSerAttach",
                "kSlotSerAcquirePort",
                "kSlotSerDequeueData",
                "kVtableSlotsIOAudioDevice",
                "kSlotAudioDeviceInitHardware",
                "kVtableSlotsIOAudioEngine",
                "kSlotAudioCurrentFrame",
                "kSlotAudioHiRes",
                "kVtableSlotsIO80211Controller",
                "kSlotWifiCtlGetPower",
                "kSlotWifiCtlFaultReporter",
                "kVtableSlotsIO80211InfraProtocol",
                "kSlotWifiStaScan",
                "kSlotWifiStaLinkUpDone",
                "kSlotWifiFaultRegisterCallbacks",
                "kSlotWifiFaultUnregisterCallbacks",
            ):
                self.assertIn(f"inline constexpr uint32_t {slot_name} =", hpp_text)

    def test_missing_kernelcache_fails_cleanly(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td)
            proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "malum-kext" / "gen_vma2_kpi.py"),
                    "--kc",
                    str(out_dir / "does_not_exist.img"),
                    "--out-dir",
                    str(out_dir),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(proc.returncode, 0)

    def test_build_malum_kext_rejects_deployable_synthetic_build(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "malum-kext" / "build_malum_kext.py"),
                    "--synthetic-kpi",
                    "--build-dir",
                    td,
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(proc.returncode, 0)
            self.assertIn("--compile-only", proc.stderr)

    def test_build_malum_kext_never_uses_x18(self) -> None:
        import re
        import shutil

        objdump = shutil.which("llvm-objdump")
        if not shutil.which("clang++") or not objdump:
            self.skipTest("clang++ or llvm-objdump not installed")
        with tempfile.TemporaryDirectory() as td:
            build_dir = Path(td)
            proc = subprocess.run(
                [
                    sys.executable,
                    str(REPO_ROOT / "malum-kext" / "build_malum_kext.py"),
                    "--synthetic-kpi",
                    "--compile-only",
                    "--build-dir",
                    str(build_dir),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr)
            disasm = subprocess.check_output(
                [objdump, "-d", str(build_dir / "pi5_kext_SYNTHETIC_DO_NOT_DEPLOY.elf")],
                text=True,
            )
            x18_hits = [ln for ln in disasm.splitlines() if re.search(r"\b[xw]18\b", ln)]
            self.assertEqual(x18_hits, [], f"unexpected x18/w18 instructions: {x18_hits[:5]}")


def chained_image(fmt: int, vtable: list[int]) -> bytes:
    """Mach-O header + LC_DYLD_CHAINED_FIXUPS (one segment) + vtable at offset 0x200."""
    fixups_off = 0x100
    lc = struct.pack("<4I", gen_vma2_kpi.LC_DYLD_CHAINED_FIXUPS, 16, fixups_off, 0x40)
    header = struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 12, 1, len(lc), 0, 0) + lc
    fixups = struct.pack("<7I", 0, 0x20, 0, 0, 0, 1, 0).ljust(0x20, b"\0")
    fixups += struct.pack("<2I", 1, 8) + struct.pack("<IHHQQH", 22, 0x4000, fmt, 0, 0, 0)
    img = bytearray(0x200)
    img[: len(header)] = header
    img[fixups_off : fixups_off + len(fixups)] = fixups
    return bytes(img) + struct.pack("<2Q", 0, 0) + struct.pack(f"<{len(vtable)}Q", *vtable) + bytes(16)


class TestChainedVtables(unittest.TestCase):
    targets = [gen_vma2_kpi.VIRT_BASE + 0x1000 * (i + 1) for i in range(8)]

    def test_kernel_cache_format(self) -> None:
        raw = [(1 << 63) | (0x5 << 51) | (t - gen_vma2_kpi.VIRT_BASE) for t in self.targets]
        img = chained_image(gen_vma2_kpi.DYLD_CHAINED_PTR_64_KERNEL_CACHE, raw)
        self.assertEqual(gen_vma2_kpi.vtable_slots(img, gen_vma2_kpi.VIRT_BASE + 0x200), self.targets)

    def test_arm64e_kernel_format(self) -> None:
        raw = [((1 << 63) if i % 2 else 0) | (t - gen_vma2_kpi.VIRT_BASE) for i, t in enumerate(self.targets)]
        img = chained_image(gen_vma2_kpi.DYLD_CHAINED_PTR_ARM64E_KERNEL, raw)
        self.assertEqual(gen_vma2_kpi.vtable_slots(img, gen_vma2_kpi.VIRT_BASE + 0x200), self.targets)

    def test_unsupported_format_rejected(self) -> None:
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.chained_pointer_format(chained_image(2, self.targets))

    def test_large_vtable_not_truncated_at_560(self) -> None:
        large_targets = [gen_vma2_kpi.VIRT_BASE + 0x1000 + 8 * i for i in range(690)]
        raw = [(1 << 63) | (t - gen_vma2_kpi.VIRT_BASE) for t in large_targets]
        img = chained_image(gen_vma2_kpi.DYLD_CHAINED_PTR_64_KERNEL_CACHE, raw)
        self.assertEqual(len(gen_vma2_kpi.vtable_slots(img, gen_vma2_kpi.VIRT_BASE + 0x200)), 690)


class TestSlotResolutionHelpers(unittest.TestCase):
    def test_find_slot_with_fallback_resolves_pure_virtuals(self) -> None:
        pure = 0xFFFFFE0007009000
        a_base = 0xFFFFFE0007010000
        a_impl = 0xFFFFFE0007020000
        base_vt = [a_base, pure]
        concrete_vt = [a_base, a_impl]
        addr2sym = {
            a_base: ["__ZN4Base7getMetaEv"],
            a_impl: ["__ZN8Concrete7setScanEv"],
        }
        self.assertEqual(
            gen_vma2_kpi.find_slot_with_fallback(base_vt, concrete_vt, addr2sym, pure, "getMeta"),
            0,
        )
        self.assertEqual(
            gen_vma2_kpi.find_slot_with_fallback(base_vt, concrete_vt, addr2sym, pure, "setScan"),
            1,
        )
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.find_slot_with_fallback(base_vt, concrete_vt, addr2sym, pure, "missingMethod")

    def test_find_slot_cross_checked_validates_agreement(self) -> None:
        syms = {
            "base_fn": 0xFFFFFE0007010000,
            "sub_fn": 0xFFFFFE0007020000,
            "other": 0xFFFFFE0007030000,
        }
        base_vt = [syms["other"], syms["base_fn"], syms["other"]]
        sub_vt = [syms["other"], syms["sub_fn"], syms["other"]]
        self.assertEqual(
            gen_vma2_kpi.find_slot_cross_checked(base_vt, sub_vt, syms, "base_fn", "sub_fn"),
            1,
        )
        # Mismatch between base and concrete slot must raise
        bad_sub_vt = [syms["sub_fn"], syms["other"], syms["other"]]
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.find_slot_cross_checked(base_vt, bad_sub_vt, syms, "base_fn", "sub_fn")
        # Duplicate slot in concrete vtable must raise
        dup_sub_vt = [syms["other"], syms["sub_fn"], syms["sub_fn"]]
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.find_slot_cross_checked(base_vt, dup_sub_vt, syms, "base_fn", "sub_fn")


class TestSysctlHvVmmPresent(unittest.TestCase):
    def test_resolves_from_symbol_table_first(self) -> None:
        va = 0xFFFFFE000A58961C
        self.assertEqual(
            gen_vma2_kpi.find_sysctl_hv_vmm_present(b"", {"_sysctl_hv_vmm_present": va}),
            va,
        )

    def test_resolves_from_sysctl_oid_table(self) -> None:
        base = gen_vma2_kpi.VIRT_BASE
        text_va, text_fo, text_sz = base + 0x1000, 0x1000, 0x1000
        data_va, data_fo, data_sz = base + 0x2000, 0x2000, 0x1000
        handler_va = text_va + 0x40
        str_va = data_va + 0x10

        def seg_cmd(name: bytes, va: int, fo: int, sz: int) -> bytes:
            return struct.pack(
                "<2I16s4Q4I",
                0x19,
                72,
                name.ljust(16, b"\x00"),
                va,
                sz,
                fo,
                sz,
                0,
                0,
                0,
                0,
            )

        lcs = seg_cmd(b"__TEXT_EXEC", text_va, text_fo, text_sz) + seg_cmd(
            b"__DATA_CONST", data_va, data_fo, data_sz
        )
        header = struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 12, 2, len(lcs), 0, 0) + lcs
        img = bytearray(0x3000)
        img[: len(header)] = header
        struct.pack_into("<I", img, text_fo + 0x40, 0xD503237F)  # PACIBSP
        needle = b"hv_vmm_present\x00"
        img[data_fo + 0x10 : data_fo + 0x10 + len(needle)] = needle
        # sysctl_oid: oid_name @ +0x80, oid_handler @ +0x88
        struct.pack_into("<QQ", img, data_fo + 0x80, str_va, handler_va)

        self.assertEqual(gen_vma2_kpi.find_sysctl_hv_vmm_present(bytes(img), {}), handler_va)

        # Corrupting prologue should fail cleanly
        struct.pack_into("<I", img, text_fo + 0x40, 0xD503201F)  # NOP
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.find_sysctl_hv_vmm_present(bytes(img), {})


def _bl(at: int, to: int) -> int:
    return 0x94000000 | (((to - at) >> 2) & 0x3FFFFFF)


def _adrp(rd: int, at: int, target: int) -> int:
    imm = ((target & ~0xFFF) - (at & ~0xFFF)) >> 12
    return 0x90000000 | ((imm & 3) << 29) | (((imm >> 2) & 0x7FFFF) << 5) | rd


def _ldr_x(rt: int, rn: int, off: int) -> int:
    return 0xF9400000 | ((off // 8) << 10) | (rn << 5) | rt


class TestKextLock(unittest.TestCase):
    """sKextLock has no symbol; OSMetaClass::postModLoad's kext lookup takes it (IORecursiveLockLock on an
    adrp+ldr-loaded global), which is how the generator finds the variable."""

    V = gen_vma2_kpi.VIRT_BASE
    POST, LOOKUP, OTHER, LOCK = V + 0x1000, V + 0x2000, V + 0x2800, V + 0x3000
    GLOBAL = V + 0x8B08

    def image(self, callees: list[tuple[int, int | None]]) -> tuple[bytes, dict[str, int]]:
        raw = bytearray(0x10000)

        def put(va: int, words: list[int]) -> None:
            for i, w in enumerate(words):
                struct.pack_into("<I", raw, va - self.V + 4 * i, w)

        put(self.POST, [_bl(self.POST + 4 * i, fn) for i, (fn, _) in enumerate(callees)] + [0xD65F03C0])
        for fn, glob in callees:
            if glob is None:
                put(fn, [0xD503201F, _bl(fn + 4, self.LOCK), 0xD65F03C0])  # x0 not from a global
            else:
                put(fn, [_adrp(8, fn, glob), _ldr_x(0, 8, glob & 0xFFF), _bl(fn + 8, self.LOCK), 0xD65F03C0])
        syms = {"__ZN11OSMetaClass11postModLoadEPv": self.POST, "_IORecursiveLockLock": self.LOCK,
                "__next": self.POST + 0x40}
        return bytes(raw), syms

    def test_finds_the_global_the_lookup_locks(self) -> None:
        raw, syms = self.image([(self.LOOKUP, self.GLOBAL), (self.OTHER, self.GLOBAL)])
        self.assertEqual(gen_vma2_kpi.find_kext_lock(raw, syms), self.GLOBAL)

    def test_two_different_locks_are_refused(self) -> None:
        raw, syms = self.image([(self.LOOKUP, self.GLOBAL), (self.OTHER, self.GLOBAL + 8)])
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.find_kext_lock(raw, syms)

    def test_no_lock_is_refused(self) -> None:
        raw, syms = self.image([(self.LOOKUP, None)])
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.find_kext_lock(raw, syms)

    def test_drivers_register_classes_only_under_the_kext_lock(self) -> None:
        # a bare preModLoad/postModLoad pair can deadlock against a concurrent kext load: drivers call the
        # wrappers in osmetaclass_lock.cpp (which take OSKext::sKextLock), never the _raw KPIs
        raw = [f"{src.name}:{n}" for src in sorted((REPO_ROOT / "malum-kext").glob("*.cpp"))
               if src.name != "osmetaclass_lock.cpp"
               for n, line in enumerate(src.read_text().splitlines(), 1)
               if "kpi_OSMetaClass_preModLoad_raw(" in line or "kpi_OSMetaClass_postModLoad_raw(" in line]
        self.assertEqual(raw, [])
        wrapper = (REPO_ROOT / "malum-kext" / "osmetaclass_lock.cpp").read_text()
        self.assertIn("kpi_IORecursiveLockLock(klk)", wrapper)
        self.assertIn("kpi_IORecursiveLockUnlock(klk)", wrapper)

    def test_synthetic_mode_provides_the_kext_lock(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            subprocess.run([sys.executable, str(REPO_ROOT / "malum-kext" / "gen_vma2_kpi.py"), "--synthetic",
                            "--out-dir", td], check=True, capture_output=True)
            self.assertIn("PROVIDE(kpi_OSKext_sKextLock = ", (Path(td) / "vma2_kpi_addrs.ld").read_text())


class TestUsbDeviceSlots(unittest.TestCase):
    """IOUSBDeviceController hook slots, found by name in AppleVirtIOUSBDeviceController's vtable."""

    BASE = 0xfffffe0007100000
    PURE = 0xfffffe0007200000
    VIRT_ACT = 0xfffffe0007300000

    def _vtables(self, base_slot5: int) -> tuple[list[int], list[int], dict[int, list[str]]]:
        base = [self.BASE + i * 0x10 for i in range(8)]
        base[5] = base_slot5
        virt = list(base)
        virt[5] = self.VIRT_ACT
        addr2sym = {a: [f"__ZN21IOUSBDeviceController{i}fooEv"] for i, a in enumerate(base)}
        addr2sym[self.PURE] = ["___cxa_pure_virtual"]
        addr2sym[self.VIRT_ACT] = [
            "__ZN30AppleVirtIOUSBDeviceController16activateEndpointEiiii33tIOUSBDeviceInterfacePipeProperty"]
        return base, virt, addr2sym

    def test_usb_slot_lookup_is_by_name(self) -> None:
        base, virt, addr2sym = self._vtables(self.PURE)
        self.assertEqual(gen_vma2_kpi.usb_device_slot(base, virt, addr2sym, "16activateEndpointE"), 5)
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.usb_device_slot(base, virt, addr2sym, "7ioGatedE")

    def test_slot_must_be_a_controller_method_in_the_base(self) -> None:
        base, virt, addr2sym = self._vtables(0xfffffe0007400000)
        addr2sym[0xfffffe0007400000] = ["__ZN9IOService5startEP9IOService"]
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.usb_device_slot(base, virt, addr2sym, "16activateEndpointE")

    def test_every_pure_slot_needs_a_hook(self) -> None:
        base, _virt, addr2sym = self._vtables(self.PURE)
        self.assertEqual(gen_vma2_kpi.uncovered_pure_slots(base, addr2sym, {5}), [])
        self.assertEqual(gen_vma2_kpi.uncovered_pure_slots(base, addr2sym, {4}), [5])

    def test_synthetic_mode_emits_usb_device_slots(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            subprocess.run([sys.executable, str(REPO_ROOT / "malum-kext" / "gen_vma2_kpi.py"), "--synthetic",
                            "--out-dir", td], check=True, capture_output=True)
            hpp = (Path(td) / "vma2_kpi_slots.hpp").read_text()
            ld = (Path(td) / "vma2_kpi_addrs.ld").read_text()
        for hook in ("SoftDisconnect", "GoOnBus", "ConnectedWithAccessoryCable", "HandleStallEndpoint",
                     "HandleAbortEndpoint", "SetAddressPre", "SetAddressPost", "GetConnectionSpeed",
                     "ProvideEndpointIDs", "PrepareConfiguration", "ActivateEndpoint", "DeactivateEndpoint",
                     "CreateIOBuffer", "IsEndpointStalled", "ResetEndpointDataToggle", "ForceReEnumeration",
                     "DoRemoteWakeGated", "IoGated", "HandleControlRequestStateChange", "HandleUSBReset", "HandleUSBConnectionDone",
                     "HandleUSBCableConnect", "HandleUSBCableDisconnect", "HandleUSBSuspend", "HandleUSBResume"):
            self.assertIn(f"kSlotUsbDev{hook} = ", hpp)
        self.assertIn("kVtableSlotsIOUSBDeviceController = ", hpp)
        for kpi in ("kpi_vtable_IOUSBDeviceController", "kpi_gMetaClass_IOUSBDeviceController",
                    "kpi_IOUSBDeviceController_ctor", "kpi_IOUSBDeviceController_completeEndpointIO",
                    "kpi_IOUSBDeviceController_readyForHost",
                    "kpi_IOUSBDeviceControlRequest_inputSetupPacket",
                    "kpi_IOUSBDeviceControlRequest_processSetupPacket",
                    "kpi_IOUSBDeviceControlRequest_inputDataPacket", "kpi_IOWorkLoop_runAction",
                    "kpi_vtable_AppleVirtIOUSBDeviceController"):
            self.assertIn(f"PROVIDE({kpi} = ", ld)


if __name__ == "__main__":
    unittest.main()


class TestEthernetControllerSlots(unittest.TestCase):
    """IOEthernetController overrides, found by name in AppleVirtIONetwork's vtable (eth_q8b.cpp)."""

    BASE = 0xfffffe0007100000
    PURE = 0xfffffe0007200000
    VIRT_HW = 0xfffffe0007300000

    def _vtables(self, base_slot5: int) -> tuple[list[int], list[int], dict[int, list[str]]]:
        base = [self.BASE + i * 0x10 for i in range(8)]
        base[5] = base_slot5
        virt = list(base)
        virt[5] = self.VIRT_HW
        addr2sym = {a: [f"__ZN19IONetworkController{i}fooEv"] for i, a in enumerate(base)}
        addr2sym[self.PURE] = ["___cxa_pure_virtual"]
        addr2sym[self.VIRT_HW] = ["__ZN18AppleVirtIONetwork18getHardwareAddressEP17IOEthernetAddress"]
        return base, virt, addr2sym

    def test_slot_lookup_is_by_name(self) -> None:
        base, virt, addr2sym = self._vtables(self.PURE)
        self.assertEqual(gen_vma2_kpi.eth_controller_slot(base, virt, addr2sym, "18getHardwareAddressEP17IOEthernetAddress"), 5)
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.eth_controller_slot(base, virt, addr2sym, "11outputStartEP18IONetworkInterfacej")

    def test_slot_must_be_a_network_controller_method_in_the_base(self) -> None:
        base, virt, addr2sym = self._vtables(0xfffffe0007400000)
        addr2sym[0xfffffe0007400000] = ["__ZN9IOService9terminateEj"]
        with self.assertRaises(RuntimeError):
            gen_vma2_kpi.eth_controller_slot(base, virt, addr2sym, "18getHardwareAddressEP17IOEthernetAddress")

    def test_synthetic_mode_emits_ethernet_slots_and_kpis(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            subprocess.run([sys.executable, str(REPO_ROOT / "malum-kext" / "gen_vma2_kpi.py"), "--synthetic",
                            "--out-dir", td], check=True, capture_output=True)
            hpp = (Path(td) / "vma2_kpi_slots.hpp").read_text()
            ld = (Path(td) / "vma2_kpi_addrs.ld").read_text()
        for hook in ("Start", "Stop", "GetFeatures", "NewVendorString", "NewModelString", "SetMaxPacketSize",
                     "GetMaxPacketSize", "GetChecksumSupport", "Enable", "Disable", "ConfigureInterface",
                     "OutputStart", "GetHardwareAddress", "SetHardwareAddress", "SetMulticastMode",
                     "SetMulticastList", "SetPromiscuousMode"):
            self.assertIn(f"kSlotEthCtl{hook} = ", hpp)
        self.assertIn("kVtableSlotsIOEthernetController = ", hpp)
        for kpi in ("kpi_vtable_IOEthernetController", "kpi_vtable_AppleVirtIONetwork",
                    "kpi_gMetaClass_IOEthernetController", "kpi_IOEthernetController_ctor",
                    "kpi_IOEthernetController_init", "kpi_IONetworkController_attachInterface",
                    "kpi_IONetworkController_setLinkStatus", "kpi_IONetworkController_createOutputQueue",
                    "kpi_IONetworkInterface_inputPacket", "kpi_IONetworkInterface_flushInputQueue",
                    "kpi_IONetworkInterface_configureOutputPullModel", "kpi_IONetworkInterface_dequeueOutputPackets",
                    "kpi_IONetworkInterface_signalOutputThread", "kpi_IONetworkInterface_startOutputThread",
                    "kpi_IONetworkInterface_stopOutputThread", "kpi_IONetworkInterface_getIfnet",
                    "kpi_ifnet_stat_increment_out", "kpi_IONetworkMedium_medium",
                    "kpi_IONetworkMedium_addMedium", "kpi_IONetworkController_publishMediumDictionary",
                    "kpi_mbuf_copydata", "kpi_mbuf_allocpacket", "kpi_mbuf_freem"):
            self.assertIn(f"PROVIDE({kpi} = ", ld)
