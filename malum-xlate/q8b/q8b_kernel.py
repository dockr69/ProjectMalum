"""Q8B-only patches to the translated vma2 kernelcache (vma2_arm64_e.img).

Console relay: the Q8B has no PL011, and with HCR_EL2.VM = 0 the EL2 stub cannot trap MMIO. XNU's
serial_putc() is replaced by an HVC to the stub (MALUM_HVC_CONSOLE_PUTC, x1 = character), which
writes the character to its own console (GENI on the board, PL011 under QEMU). serial_putc is
located through com.apple.kernel's LC_SYMTAB and its original prologue is checked before patching.
The console (cons_ops[0].putc) does not call serial_putc: it points at a one-instruction thunk right
before it that branches to the internal serial_putc_options(c, poll). That thunk becomes a NOP, so the
console falls through into the relay too (poll is ignored; the stub's console wait is bounded).
Input takes the same route: serial_getc() and cons_ops[0].getc (a static function that walks the pl011
ops itself; w0 = wait) become HVCs (MALUM_HVC_CONSOLE_GETC) that return the stub console's next character
or -1; with wait set the console one asks again until a character comes. The 26B131 console getc also
counted a repeated debug key there; that count is dropped with it. Left alone, XNU's pl011 getc would read the RAM page below: UARTFR = 0
means RXFE clear ("a character is waiting") and UARTDR = 0, so the console thread fed NULs into the tty
without end and single-user mode never reached its shell (QEMU, 2026-12-19).
XNU's serial_init still needs a PL011 to register, so q8b_dt.py points uart0 at an unused RAM page
below the kernel (q8b_bundle.CONSOLE_PAGE_OFFSET); the pl011 driver's register writes land there.

Pointer authentication off: malum_xlate.py rewrites RETAB/BRAA/AUT*/PAC* (non-HINT) for the PAuth-less
Cortex-A76, but leaves the HINT-space PACIBSP/AUTIBSP in place (NOPs there). XNU still sets
SCTLR_EL1.EnIA/EnIB/EnDA/EnDB: once at boot, and on four exception paths. On a core with FEAT_PAuth
(SC8280XP's Cortex-A78C/X1C), PACIBSP would sign LR and the translated RET would jump to the signed
address. Clearing those bits in the kernel's own constants makes every PAC HINT a NOP again. In the
architecture's IsAPI*KeyEnabled(), Enable == 0 is checked before HCR_EL2.API and SCR_EL3.API, so nothing
traps whatever the firmware sets. The kernel never accesses the key registers (APK traps stay unused).
"""
from __future__ import annotations

import struct
import tempfile
from pathlib import Path

FILESET_ENTRY = 0x80000035  # LC_FILESET_ENTRY
LC_SYMTAB = 0x2
MH_MAGIC_64 = 0xFEEDFACF
KERNEL_ENTRY_ID = "com.apple.kernel"
LINK_BASE = 0xFFFFFE0007004000  # vma2 kernelcache link address; the image is flat (fileoff == vmaddr - base)

HVC_CONSOLE_PUTC = 0x77770008  # malum_el2.c MALUM_HVC_CONSOLE_PUTC
HVC_CONSOLE_GETC = 0x77770009  # malum_el2.c MALUM_HVC_CONSOLE_GETC
NOP = 0xD503201F

# 26B131 serial_putc prologue: pacibsp; stp x22, x21, [sp, #-0x30]!; stp x20, x19, [sp, #0x10];
# stp x29, x30, [sp, #0x20]; add x29, sp, #0x20
SERIAL_PUTC_PROLOGUE = (0xD503237F, 0xA9BD57F6, 0xA9014FF4, 0xA9027BFD, 0x910083FD)
CONSOLE_RELAY = (
    0xAA0003E1,  # mov  x1, x0
    0xD2800100,  # movz x0, #0x0008
    0xF2AEEEE0,  # movk x0, #0x7777, lsl #16
    0xD4000002,  # hvc  #0
    0xD65F03C0,  # ret
)

# 26B131 serial_getc prologue: pacibsp; stp x20, x19, [sp, #-0x20]!; stp x29, x30, [sp, #0x10];
# add x29, sp, #0x10
SERIAL_GETC_PROLOGUE = (0xD503237F, 0xA9BE4FF4, 0xA9017BFD, 0x910043FD)
CONSOLE_GETC_RELAY = (
    0xD2800120,  # movz x0, #0x0009
    0xF2AEEEE0,  # movk x0, #0x7777, lsl #16
    0xD4000002,  # hvc  #0  (w0 = character or -1)
    0xD65F03C0,  # ret
)

# 26B131 cons_ops[0].getc prologue: SERIAL_PUTC_PROLOGUE's five words, then mov x20, x30; mov x19, x0
CONS_GETC_PROLOGUE = SERIAL_PUTC_PROLOGUE + (0xAA1E03F4, 0xAA0003F3)
CONS_GETC_RELAY = (
    0xAA0003E1,  # mov  x1, x0              (wait)
    0xD2800120,  # movz x0, #0x0009
    0xF2AEEEE0,  # movk x0, #0x7777, lsl #16
    0xD4000002,  # hvc  #0                  (the stub preserves x1)
    0x36F80060,  # tbz  w0, #31, ret        (a character)
    0x36000041,  # tbz  w1, #0, ret         (no wait: -1)
    0x17FFFFFB,  # b    movz
    0xD65F03C0,  # ret
)

SCTLR_EL1_PAUTH = (1 << 31) | (1 << 30) | (1 << 27) | (1 << 13)  # EnIA | EnIB | EnDA | EnDB
SCTLR_EL1_BOOT = 0x12001000FC14793D  # 26B131 start: movk x0 x4; msr sctlr_el1, x0
PAUTH_MASK_SITES = 5  # 26B131: four exception paths OR SCTLR_EL1_PAUTH in, one BICs it out
TEXT_EXEC = (0x00F94000, 0x028D0000)  # malum_xlate.VMA2_TEXT_EXEC_OFF / _SIZE (file offset, size)
MSR_SCTLR_EL1 = 0xD5181000  # | Rt
SCTLR_WINDOW = 8  # words: a patched constant must end at most this far before each msr sctlr_el1


def _movk(rd: int, imm16: int, hw: int) -> int:
    return 0xF2800000 | (hw << 21) | (imm16 << 5) | rd


def _movk_seq(rd: int, value: int) -> tuple[int, ...]:
    """movk rd, #value[63:48], lsl #48 ... movk rd, #value[15:0], as XNU builds 64-bit constants."""
    return tuple(_movk(rd, (value >> (16 * hw)) & 0xFFFF, hw) for hw in (3, 2, 1, 0))


def _find_words(img: bytes, words: tuple[int, ...], lo: int, hi: int) -> list[int]:
    needle = struct.pack(f"<{len(words)}I", *words)
    found, at = [], img.find(needle, lo, hi)
    while at >= 0:
        if at % 4 == 0:
            found.append(at)
        at = img.find(needle, at + 1, hi)
    return found


def _load_commands(img: bytes, base: int):
    magic, _, _, _, ncmds, _, _, _ = struct.unpack_from("<8I", img, base)
    if magic != MH_MAGIC_64:
        raise ValueError(f"no 64-bit Mach-O header at {base:#x}")
    off = base + 32
    for _ in range(ncmds):
        cmd, size = struct.unpack_from("<II", img, off)
        if size < 8 or off + size > len(img):
            raise ValueError("malformed load command")
        yield cmd, off
        off += size


def kernel_symbol(img: bytes, name: str) -> int:
    """Address of a defined symbol in the com.apple.kernel fileset entry."""
    for cmd, off in _load_commands(img, 0):
        if cmd != FILESET_ENTRY:
            continue
        _vmaddr, fileoff, id_off = struct.unpack_from("<QQI", img, off + 8)
        entry_id = img[off + id_off:img.index(b"\0", off + id_off)].decode()
        if entry_id != KERNEL_ENTRY_ID:
            continue
        for cmd2, off2 in _load_commands(img, fileoff):
            if cmd2 != LC_SYMTAB:
                continue
            symoff, nsyms, stroff, strsize = struct.unpack_from("<4I", img, off2 + 8)
            want = name.encode()
            found = []
            for i in range(nsyms):
                strx, _ntype, _sect, _desc, value = struct.unpack_from("<IBBHQ", img, symoff + 16 * i)
                if strx >= strsize:
                    raise ValueError("symbol name offset outside the string table")
                s = stroff + strx
                if img[s:s + len(want) + 1] == want + b"\0" and value:
                    found.append(value)
            if len(found) != 1:
                raise ValueError(f"{name}: expected one definition in {KERNEL_ENTRY_ID}, found {len(found)}")
            return found[0]
    raise ValueError(f"{KERNEL_ENTRY_ID} or its LC_SYMTAB not found")


def _chained_target(raw: int) -> int:
    """Target of a kernel-cache chained pointer (DYLD_CHAINED_PTR_64_KERNEL_CACHE: low 30 bits are the
    offset from the cache base)."""
    return LINK_BASE + (raw & 0x3FFFFFFF)


def patch_console_relay(img: bytearray) -> int:
    """Rewrites serial_putc, the console thunk and serial_getc to the HVC relay in place; returns serial_putc's
    address. Refuses (image unchanged) an image whose code or cons_ops do not match 26B131."""
    snapshot = bytes(img)
    va = kernel_symbol(snapshot, "_serial_putc")
    off = va - LINK_BASE
    if not 4 <= off <= len(img) - 4 * len(CONSOLE_RELAY):
        raise ValueError(f"_serial_putc {va:#x} lies outside the image")
    got = struct.unpack_from(f"<{len(SERIAL_PUTC_PROLOGUE)}I", img, off)
    if got != SERIAL_PUTC_PROLOGUE:
        raise ValueError(f"_serial_putc at {va:#x} does not have the expected 26B131 prologue: "
                         + " ".join(f"{w:08x}" for w in got))
    getc_off = kernel_symbol(snapshot, "_serial_getc") - LINK_BASE
    if not 0 <= getc_off <= len(img) - 4 * len(SERIAL_GETC_PROLOGUE):
        raise ValueError("_serial_getc lies outside the image")
    got = struct.unpack_from(f"<{len(SERIAL_GETC_PROLOGUE)}I", img, getc_off)
    if got != SERIAL_GETC_PROLOGUE:
        raise ValueError("_serial_getc does not have the expected 26B131 prologue: "
                         + " ".join(f"{w:08x}" for w in got))
    thunk, = struct.unpack_from("<I", img, off - 4)
    cons_ops_off = kernel_symbol(snapshot, "_cons_ops") - LINK_BASE
    if not 0 <= cons_ops_off <= len(img) - 16:
        raise ValueError("_cons_ops lies outside the image")
    if (thunk & 0xFC000000) != 0x14000000 or _chained_target(struct.unpack_from("<Q", img, cons_ops_off)[0]) != va - 4:
        raise ValueError(f"cons_ops[0].putc is not the B thunk at {va - 4:#x}")
    cons_getc_off = _chained_target(struct.unpack_from("<Q", img, cons_ops_off + 8)[0]) - LINK_BASE
    if not 0 <= cons_getc_off <= len(img) - 4 * len(CONS_GETC_RELAY) or \
            struct.unpack_from(f"<{len(CONS_GETC_PROLOGUE)}I", img, cons_getc_off) != CONS_GETC_PROLOGUE:
        raise ValueError("cons_ops[0].getc is not the expected 26B131 console getc")
    struct.pack_into("<I", img, off - 4, NOP)
    struct.pack_into(f"<{len(CONSOLE_RELAY)}I", img, off, *CONSOLE_RELAY)
    struct.pack_into(f"<{len(CONSOLE_GETC_RELAY)}I", img, getc_off, *CONSOLE_GETC_RELAY)
    struct.pack_into(f"<{len(CONS_GETC_RELAY)}I", img, cons_getc_off, *CONS_GETC_RELAY)
    return va


def patch_pauth_off(img: bytearray, text_exec: tuple[int, int] = TEXT_EXEC) -> list[int]:
    """Clears EnIA/EnIB/EnDA/EnDB from every SCTLR_EL1 constant XNU builds, in place; returns the patched
    VAs. Refuses (image unchanged) unless it finds exactly the 26B131 sites and, afterwards, every
    msr sctlr_el1 in __TEXT_EXEC follows a patched constant."""
    lo, size = text_exec
    hi = lo + size
    if not (0 <= lo <= hi <= len(img) and lo % 4 == 0):
        raise ValueError("__TEXT_EXEC range lies outside the image")
    boot = _movk_seq(0, SCTLR_EL1_BOOT) + (MSR_SCTLR_EL1,)
    boot_sites = _find_words(img, boot, lo, hi)
    if len(boot_sites) != 1:
        raise ValueError(f"boot SCTLR_EL1 constant: expected 1 site, found {len(boot_sites)}")
    mask_sites = [(off, rd) for rd in range(31)
                  for off in _find_words(img, _movk_seq(rd, SCTLR_EL1_PAUTH), lo, hi)]
    if len(mask_sites) != PAUTH_MASK_SITES:
        raise ValueError(f"SCTLR_EL1 PAuth mask: expected {PAUTH_MASK_SITES} sites, found {len(mask_sites)}")
    ends = [off + 12 for off in boot_sites] + [off + 12 for off, _ in mask_sites]  # last movk
    for rt in range(32):
        for msr in _find_words(img, (MSR_SCTLR_EL1 | rt,), lo, hi):
            if not any(0 < msr - end <= 4 * SCTLR_WINDOW for end in ends):
                raise ValueError(f"msr sctlr_el1 at {LINK_BASE + msr:#x} does not follow a known constant")
    struct.pack_into("<4I", img, boot_sites[0], *_movk_seq(0, SCTLR_EL1_BOOT & ~SCTLR_EL1_PAUTH))
    for off, rd in mask_sites:
        struct.pack_into("<4I", img, off, *_movk_seq(rd, 0))
    return sorted(LINK_BASE + off for off in [boot_sites[0]] + [o for o, _ in mask_sites])


MRS_MPIDR_X15 = 0xD53800AF  # mrs x15, mpidr_el1
AND_X0_X15_FF = 0x92401DE0  # and x0, x15, #0xff
AND_X0_X15_FFFF = 0x92403DE0  # and x0, x15, #0xffff


def patch_cache_maintenance(img: bytearray) -> int:
    """XNU as built cleans its D-cache in 128-byte steps and does not clean pages it zeroed or maps non-write-back:
    on the Cortex-A78C/X1C (64-byte lines, no coherent fabric) stale zero lines get evicted over what was written
    since. inject_el1_shim.py has the hooks, but an image injected before it had them lacks them, so the bundle
    applies them itself. Returns the number of sites newly patched; refuses a kernel with unknown words there."""
    import inject_el1_shim as shim  # here, so importing this module needs no parent directory on sys.path

    with tempfile.TemporaryDirectory() as td:
        code, syms = shim.link_cache_support(Path(td))
    return shim.ensure_cache_support(img, code, syms, allow_already_patched=True)


def require_current_shim(img: bytes | bytearray) -> None:
    """Refuse a kernel whose EL1 shim was injected before the shim covered what userland needs. Without FRINT32Z every
    page with JavaScript killed its WebKit process on the Q8B; nothing at build time had said that the image was old."""
    import inject_el1_shim as shim

    old = [what for what, va, stock in (
        ("FJCVTZS, FRINTTS and FlagM", shim.EL0_SYNC_VECTOR_VA,
         shim.enc_b(shim.EL0_SYNC_VECTOR_VA, shim.XNU_EL0_SYNC_STUB_VA)),
        ("unaligned atomics", shim.LSE2_CALL_VA, shim.enc_bl(shim.LSE2_CALL_VA, shim.LSE2_ALIGN_FAULT_VA)),
    ) if shim.rd32(img, va) == stock]
    if old:
        raise ValueError(f"the kernel's EL1 shim is too old, it lacks {' and '.join(old)}: run inject_el1_shim.py "
                         "--reinject --kc-in OLD --kc-out NEW and use NEW")


def patch_reset_mpidr(img: bytearray, text_exec: tuple[int, int] = TEXT_EXEC) -> int:
    """XNU's reset path finds a starting CPU's cpu_data by MPIDR_EL1 & 0xff (the vma2 build has no
    HAS_CLUSTER), while the topology and GICv3 code match MPIDR & 0xffff and GICR_TYPER[47:32] against
    cpuN reg. On the SC8280XP CPU n is Aff1 = n, so reg and MPIDR must be n << 8: widen the reset mask
    to 0xffff, as XNU's HAS_CLUSTER build does. Returns the patched VA; refuses unless the site is unique."""
    lo, size = text_exec
    hi = lo + size
    if not (0 <= lo <= hi <= len(img) and lo % 4 == 0):
        raise ValueError("__TEXT_EXEC range lies outside the image")
    sites = _find_words(img, (MRS_MPIDR_X15, AND_X0_X15_FF), lo, hi)
    if len(sites) != 1:
        raise ValueError(f"reset-path MPIDR mask: expected 1 site, found {len(sites)}")
    struct.pack_into("<I", img, sites[0] + 4, AND_X0_X15_FFFF)
    return LINK_BASE + sites[0] + 4


# AppleVirtualPlatform's IOMemoryDescriptor::withPhysicalAddress(address, length, direction) calls for devices of
# Apple's virtual machine at fixed addresses: the words before each `bl`
AVP_FIXED_DEVICES = (
    ("AppleVirtualPlatformUtilStorage::initialize (0x30010000)", (0x52A60020, 0x52800062)),
    ("AppleVirtualPlatformARMPE::readDMAConfigRegister (0x4ffff8)", (0x0A190120, 0x93407D01, 0x52800062)),
    ("AppleVirtualPlatformARMPE::readStringRegisters (0x400000)", (0x8A090300, 0x52800042)),
)
MOV_X0_0 = 0xD2800000  # mov x0, #0


def patch_avp_fixed_devices(img: bytearray, text_exec: tuple[int, int] = TEXT_EXEC) -> list[int]:
    """AppleVirtualPlatform reads three devices of Apple's virtual machine at fixed physical addresses, whatever the
    device tree says. On the Pi 5 those are RAM; on the SC8280XP they are Qualcomm registers, and the first access
    stops the SoC. Each caller handles a null descriptor, so the call becomes one. Returns the patched VAs; refuses
    unless every site is unique."""
    lo, size = text_exec
    hi = lo + size
    if not (0 <= lo <= hi <= len(img) and lo % 4 == 0):
        raise ValueError("__TEXT_EXEC range lies outside the image")
    calls = []
    for name, words in AVP_FIXED_DEVICES:
        sites = [at + 4 * len(words) for at in _find_words(img, words, lo, hi - 4 * len(words) - 8)]
        # bl withPhysicalAddress; cbz x0, <failure path>
        sites = [at for at in sites if struct.unpack_from("<I", img, at)[0] >> 26 == 0x25
                 and struct.unpack_from("<I", img, at + 4)[0] & 0xFF00001F == 0xB4000000]
        if len(sites) != 1:
            raise ValueError(f"{name}: expected 1 site, found {len(sites)}")
        calls.append(sites[0])
    for at in calls:
        struct.pack_into("<I", img, at, MOV_X0_0)
    return [LINK_BASE + at for at in calls]


MOV_W9_IGROUPR0 = 0x12AFC009  # mov w9, #0x81ffffff (GICR_IGROUPR0: INTIDs 25-30 Group 0)
MOV_W9_ALL_GROUP1 = 0x12800009  # mov w9, #0xffffffff


def patch_emulate_ds0(img: bytearray) -> list[int]:
    """QEMU test only (qemu_xnu.py --ds0): XNU's two GICR_IGROUPR0 writes (pe_fiq.c and AppleARMGICv3) make
    INTIDs 25-30 Group 0. On a GIC with GICD_CTLR.DS = 0 that Non-secure write is ignored and every PPI stays
    Group 1, which QEMU's DS = 1 GIC cannot show; writing all-ones reproduces it. Returns the patched VAs."""
    sites = _find_words(img, (MOV_W9_IGROUPR0,), 0, len(img))
    if len(sites) != 2:
        raise ValueError(f"GICR_IGROUPR0 value: expected 2 sites, found {len(sites)}")
    for off in sites:
        struct.pack_into("<I", img, off, MOV_W9_ALL_GROUP1)
    return [LINK_BASE + off for off in sites]
