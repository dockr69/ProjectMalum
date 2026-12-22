"""External TrustCache for a Malum boot: every OS-image TrustCache merged into one v2 module, plus the CDHashes
of extra ad-hoc-signed tools.

XNU loads only external module 0 fully (it treats module indices >= 2 as engineering TrustCaches), so all
entries go into one sorted module. The launch-constraint category is cleared so binaries on an unsealed
System volume do not hit AMFI launch-constraint violations; hash type and flags are kept. malum_pack.py (Pi 5)
does the same inline."""
from __future__ import annotations

import hashlib
import struct

LC_CODE_SIGNATURE = 0x1D
CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0
CSMAGIC_CODEDIRECTORY = 0xFADE0C02
CD_HASH_TYPE_OFFSET = 37  # CS_CodeDirectory.hashType
CS_HASHTYPE_SHA256 = 2


def _entries(module: bytes) -> list[bytes]:
    """The module's entries as 24-byte v2 entries with the constraint category cleared."""
    if len(module) < 24:
        raise ValueError("TrustCache module shorter than its header")
    version, count = struct.unpack_from("<I", module, 0)[0], struct.unpack_from("<I", module, 20)[0]
    size = {1: 22, 2: 24}.get(version)
    if size is None:
        raise ValueError(f"TrustCache module version {version} is not 1 or 2")
    if len(module) != 24 + count * size:
        raise ValueError(f"TrustCache v{version} module is {len(module)} bytes for {count} entries")
    return [module[24 + i * size:24 + i * size + 22] + b"\0\0" for i in range(count)]


def merged_blob(modules: list[bytes], extra_cdhashes: list[bytes] = ()) -> bytes:
    """One external TrustCache (header: 1 module at offset 8) holding every entry of modules (raw v1/v2, the first
    entry for a CDHash wins) and extra_cdhashes as SHA-256 entries, sorted by CDHash, with the first module's
    UUID."""
    if not modules:
        raise ValueError("no TrustCache modules")
    by_hash: dict[bytes, bytes] = {}
    for m in modules:
        for entry in _entries(m):
            by_hash.setdefault(entry[:20], entry)
    for cdhash in extra_cdhashes:
        if len(cdhash) != 20:
            raise ValueError("a CDHash is 20 bytes")
        by_hash[cdhash] = cdhash + bytes([2, 0, 0, 0])
    entries = [by_hash[k] for k in sorted(by_hash)]
    merged = struct.pack("<I", 2) + modules[0][4:20] + struct.pack("<I", len(entries)) + b"".join(entries)
    return struct.pack("<II", 1, 8) + merged


def macho_cdhashes(data: bytes) -> list[bytes]:
    """The CDHash (SHA-256 of the CodeDirectory, truncated to 20 bytes) of each slice of a thin or fat 64-bit
    Mach-O."""
    magic = struct.unpack_from("<I", data, 0)[0]
    if magic in (0xBEBAFECA, 0xCAFEBABE):
        count = struct.unpack_from(">I", data, 4)[0]
        slices = []
        for i in range(count):
            _cpu, _sub, off, size, _align = struct.unpack_from(">IIIII", data, 8 + 20 * i)
            slices.append(data[off:off + size])
    elif magic == 0xFEEDFACF:
        slices = [data]
    else:
        raise ValueError(f"not a 64-bit or fat Mach-O (magic {magic:#x})")
    hashes = []
    for s in slices:
        if struct.unpack_from("<I", s, 0)[0] != 0xFEEDFACF:
            raise ValueError("fat slice is not a 64-bit Mach-O")
        ncmds, off, cs = struct.unpack_from("<I", s, 16)[0], 32, None
        for _ in range(ncmds):
            cmd, cmdsize = struct.unpack_from("<II", s, off)
            if cmd == LC_CODE_SIGNATURE:
                cs = struct.unpack_from("<I", s, off + 8)[0]
                break
            off += cmdsize
        if cs is None:
            raise ValueError("Mach-O has no LC_CODE_SIGNATURE")
        sb_magic, _length, count = struct.unpack_from(">III", s, cs)
        if sb_magic != CSMAGIC_EMBEDDED_SIGNATURE:
            raise ValueError("code signature is not an embedded SuperBlob")
        found = False
        for i in range(count):
            _type, blob_off = struct.unpack_from(">II", s, cs + 12 + 8 * i)
            cd_magic, cd_len = struct.unpack_from(">II", s, cs + blob_off)
            if cd_magic != CSMAGIC_CODEDIRECTORY:
                continue
            found = True
            # codesign may write a SHA-1 CodeDirectory in slot 0 and the SHA-256 one in an alternate slot; the
            # merged TrustCache holds SHA-256 entries, so the SHA-256 CodeDirectory is the one AMFI must match.
            if s[cs + blob_off + CD_HASH_TYPE_OFFSET] == CS_HASHTYPE_SHA256:
                hashes.append(hashlib.sha256(s[cs + blob_off:cs + blob_off + cd_len]).digest()[:20])
                break
        else:
            raise ValueError("code signature has no SHA-256 CodeDirectory" if found
                             else "code signature has no CodeDirectory")
    return hashes
