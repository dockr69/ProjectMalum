"""Host tests for the Q8B's NVMe root to userland (bundle side): the merged TrustCache that covers the whole
OS image and the extra tools, and root selection by APFS role (make_bundle --trustcache ... --root-dev)."""
from __future__ import annotations

import hashlib
import struct
import sys
import unittest
from pathlib import Path
from unittest import mock

REPO_ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO_ROOT / "malum-xlate"))
sys.path.insert(0, str(REPO_ROOT / "malum-xlate" / "q8b"))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import q8b_dt  # noqa: E402
import trustcache  # noqa: E402
from test_q8b_stage1b import apply, build, stock_dt  # noqa: E402

UUID_A, UUID_B = bytes(range(16)), bytes(range(16, 32))


def module(version: int, uuid: bytes, entries: list[bytes]) -> bytes:
    return struct.pack("<I", version) + uuid + struct.pack("<I", len(entries)) + b"".join(entries)


def code_directory(hash_type: int, tag: int = 0) -> bytes:
    """A CodeDirectory blob: hashType is byte 37, `tag` makes two of them differ."""
    cd = bytearray(struct.pack(">II", 0xFADE0C02, 64) + bytes(56))
    cd[37], cd[63] = hash_type, tag
    return bytes(cd)


def macho(*code_directories: bytes) -> bytes:
    """A 64-bit Mach-O with one LC_CODE_SIGNATURE whose SuperBlob holds the code directories, the first in slot 0
    and the others in the alternate slots 0x1000.. as codesign writes them."""
    cs_off = 0x100
    count = len(code_directories)
    index, off = b"", 12 + 8 * count
    for i, cd in enumerate(code_directories):
        index += struct.pack(">II", 0 if i == 0 else 0x1000 + i - 1, off)
        off += len(cd)
    blob = struct.pack(">III", 0xFADE0CC0, off, count) + index + b"".join(code_directories)
    header = struct.pack("<IIIIIIII", 0xFEEDFACF, 0x0100000C, 0, 2, 1, 16, 0, 0)
    lc = struct.pack("<IIII", 0x1D, 16, cs_off, len(blob))
    body = header + lc
    return body + bytes(cs_off - len(body)) + blob


class TestTrustCache(unittest.TestCase):
    def test_modules_merge_into_one_sorted_v2_module(self) -> None:
        h1, h2, h3 = b"\x30" * 20, b"\x10" * 20, b"\x20" * 20
        v2 = module(2, UUID_A, [h1 + bytes([2, 0, 7, 0]), h2 + bytes([2, 1, 3, 0])])
        v1 = module(1, UUID_B, [h3 + bytes([2, 0]), h1 + bytes([2, 0])])  # h1 again: the first one wins
        blob = trustcache.merged_blob([v2, v1])
        self.assertEqual(struct.unpack_from("<II", blob), (1, 8))  # one module at offset 8
        self.assertEqual(blob[8:12], struct.pack("<I", 2))
        self.assertEqual(blob[12:28], UUID_A)
        self.assertEqual(struct.unpack_from("<I", blob, 28)[0], 3)
        entries = [blob[32 + 24 * i:56 + 24 * i] for i in range(3)]
        # sorted by CDHash; launch-constraint category (byte 22) cleared, hash type and flags kept
        self.assertEqual(entries, [h2 + bytes([2, 1, 0, 0]), h3 + bytes([2, 0, 0, 0]), h1 + bytes([2, 0, 0, 0])])

    def test_extra_cdhashes_are_added_as_sha256_entries(self) -> None:
        extra = b"\x05" * 20
        blob = trustcache.merged_blob([module(2, UUID_A, [])], [extra])
        self.assertEqual(blob[32:56], extra + bytes([2, 0, 0, 0]))

    def test_malformed_module_is_rejected(self) -> None:
        with self.assertRaises(ValueError):
            trustcache.merged_blob([module(2, UUID_A, [b"\x01" * 24])[:-1]])
        with self.assertRaises(ValueError):
            trustcache.merged_blob([module(3, UUID_A, [])])

    def test_macho_cdhash_is_the_truncated_sha256_of_the_code_directory(self) -> None:
        cd = code_directory(2)
        self.assertEqual(trustcache.macho_cdhashes(macho(cd)), [hashlib.sha256(cd).digest()[:20]])
        fat = struct.pack(">II", 0xCAFEBABE, 1) + struct.pack(">IIIII", 0x0100000C, 0, 0x1000, len(macho(cd)), 14)
        fat += bytes(0x1000 - len(fat)) + macho(cd)
        self.assertEqual(trustcache.macho_cdhashes(fat), [hashlib.sha256(cd).digest()[:20]])

    def test_the_sha256_code_directory_counts_when_there_is_also_a_sha1_one(self) -> None:
        sha1, sha256 = code_directory(1, tag=1), code_directory(2, tag=2)
        self.assertEqual(trustcache.macho_cdhashes(macho(sha1, sha256)), [hashlib.sha256(sha256).digest()[:20]])

    def test_without_a_sha256_code_directory_it_is_refused(self) -> None:
        # the merged TrustCache only holds SHA-256 entries; a SHA-1 signature would never match
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            trustcache.macho_cdhashes(macho(code_directory(1)))

    def test_unsigned_macho_is_rejected(self) -> None:
        with self.assertRaises(ValueError):
            trustcache.macho_cdhashes(struct.pack("<IIIIIIII", 0xFEEDFACF, 0x0100000C, 0, 2, 0, 0, 0, 0))


class TestIdentity(unittest.TestCase):
    """The identity AVPBooter writes on a real virtual Mac (CPID FE00, BDID 0x20, syscfg strings), so userland
    does not see empty serial, model and region; the values are synthetic and name the port."""

    def test_identity_is_filled(self) -> None:
        dt = apply(*build())
        root = "/device-tree"
        for name, value in ((b"serial-number", q8b_dt.SERIAL), (b"mlb-serial-number", q8b_dt.MLB_SERIAL),
                            (b"model-number", q8b_dt.MODEL_NUMBER), (b"region-info", q8b_dt.REGION)):
            got = dt.get(root, name.decode())
            self.assertEqual(len(got), 0x20, name)
            self.assertEqual(got.rstrip(b"\0"), value, name)
        self.assertTrue(q8b_dt.SERIAL.startswith(b"MALUM"))
        self.assertEqual(dt.get(root + "/chosen", "chip-id"), (0xFE00).to_bytes(4, "little"))
        self.assertEqual(dt.get(root + "/chosen", "board-id"), (0x20).to_bytes(4, "little"))
        self.assertNotIn("unique-chip-id", dt.nodes[root + "/chosen"])  # left as the stock tree has it


class TestRootSelection(unittest.TestCase):
    def test_root_matching_selects_the_apfs_system_role(self) -> None:
        dt = apply(*build(root_matching=True))
        got = dt.get("/device-tree/chosen", "root-matching")
        self.assertEqual(got, q8b_dt.ROOT_MATCH_SYSTEM)
        self.assertIn(b"<string>AppleAPFSVolume</string>", got)
        self.assertIn(b"<string>System</string>", got)
        self.assertNotIn("root-matching", apply(*build()).nodes["/device-tree/chosen"])

    def run_make_bundle(self, **kw) -> dict:
        import make_bundle
        seen = {}

        def fake_build(**args):
            seen.update(args)
            return b""

        with mock.patch.object(make_bundle.qb, "build", fake_build), \
                mock.patch.multiple(make_bundle.q8b_kernel, patch_pauth_off=mock.DEFAULT,
                                    patch_reset_mpidr=mock.DEFAULT, patch_avp_fixed_devices=mock.DEFAULT,
                                    patch_cache_maintenance=mock.DEFAULT, require_current_shim=mock.DEFAULT,
                                    patch_console_relay=mock.DEFAULT):
            make_bundle.make_bundle(el2_elf=b"", el2_bin=b"", kernel=b"", stock_dt=stock_dt(), trustcache=b"",
                                    profile="q8b", console="relay", mem_size=0xBC000000, random_seed=bytes(256), **kw)
        return seen

    def test_make_bundle_root_dev(self) -> None:
        seen = self.run_make_bundle(root_dev="system")
        self.assertNotIn(" rd=", seen["cmdline"])
        self.assertIn("root-matching", apply(*seen["devicetree"](0, 0x5000, 0, 0)).nodes["/device-tree/chosen"])
        seen = self.run_make_bundle(root_dev="disk0s3", extra_args="-s")
        self.assertTrue(seen["cmdline"].endswith(" rd=disk0s3 -s cpus=1"), seen["cmdline"])
        self.assertNotIn("root-matching", apply(*seen["devicetree"](0, 0x5000, 0, 0)).nodes["/device-tree/chosen"])


if __name__ == "__main__":
    unittest.main()
