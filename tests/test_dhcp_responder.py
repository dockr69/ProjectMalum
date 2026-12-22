"""Host tests for malum-kext/dhcp_responder (the DHCP server of the QEMU Ethernet crossover test). The frames are
built and the replies decoded here in Python, independently of the C++ code (tests/dhcp_responder.cpp is a CLI:
`reply HEX LEASE_IP SERVER_IP` prints the reply frame as hex or "none"; `uses HEX IP` prints yes/no)."""
import shutil
import struct
import subprocess
import tempfile
import unittest
from ipaddress import IPv4Address
from pathlib import Path

TESTS = Path(__file__).resolve().parent
KEXT = TESTS.parent / "malum-kext"
MAC = bytes.fromhex("024d616c0000")
LEASE, SERVER = "10.77.0.10", "10.77.0.1"
COOKIE = bytes.fromhex("63825363")


def csum(b: bytes) -> int:
    if len(b) % 2:
        b += b"\0"
    s = sum(struct.unpack(f"!{len(b) // 2}H", b))
    while s >> 16:
        s = (s & 0xFFFF) + (s >> 16)
    return ~s & 0xFFFF


def ipv4(src: str, dst: str, proto: int, payload: bytes) -> bytes:
    hdr = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), 1, 0, 64, proto, 0,
                      IPv4Address(src).packed, IPv4Address(dst).packed)
    return hdr[:10] + struct.pack("!H", csum(hdr)) + hdr[12:] + payload


def dhcp_client(msg_type: int, xid: int = 0x11223344, extra: bytes = b"", sport: int = 68, dport: int = 67,
                op: int = 1, cookie: bytes = COOKIE, opts: bytes | None = None) -> bytes:
    bootp = struct.pack("!BBBBIHH4s4s4s4s16s64s128s", op, 1, 6, 0, xid, 0, 0x8000, b"\0" * 4, b"\0" * 4,
                        b"\0" * 4, b"\0" * 4, MAC + b"\0" * 10, b"", b"")
    if opts is None:
        opts = cookie + bytes([53, 1, msg_type]) + extra + bytes([255])
    udp_payload = bootp + opts
    udp = struct.pack("!HHHH", sport, dport, 8 + len(udp_payload), 0) + udp_payload
    return b"\xff" * 6 + MAC + b"\x08\x00" + ipv4("0.0.0.0", "255.255.255.255", 17, udp)


def arp(sender_ip: str, op: int = 1) -> bytes:
    body = struct.pack("!HHBBH6s4s6s4s", 1, 0x0800, 6, 4, op, MAC, IPv4Address(sender_ip).packed, b"\0" * 6,
                       IPv4Address(LEASE).packed)
    return b"\xff" * 6 + MAC + b"\x08\x06" + body + b"\0" * 18


def options(b: bytes) -> dict[int, bytes]:
    out, i = {}, 0
    while i < len(b) and b[i] != 255:
        if b[i] == 0:
            i += 1
            continue
        out[b[i]] = b[i + 2:i + 2 + b[i + 1]]
        i += 2 + b[i + 1]
    return out


class TestDhcpResponder(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cxx = shutil.which("clang++") or shutil.which("g++")
        if not cxx:
            raise unittest.SkipTest("no host C++ compiler")
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.exe = Path(tmp.name) / "dhcp_responder"
        subprocess.run([cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", KEXT, TESTS / "dhcp_responder.cpp", KEXT / "dhcp_responder.cpp", "-o", cls.exe],
                       check=True)

    def cli(self, *args: str) -> str:
        r = subprocess.run([self.exe, *args], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.strip()

    def reply(self, frame: bytes) -> bytes | None:
        out = self.cli("reply", frame.hex(), LEASE, SERVER)
        return None if out == "none" else bytes.fromhex(out)

    def check_reply(self, frame: bytes, want_type: int) -> dict[int, bytes]:
        r = self.reply(frame)
        self.assertIsNotNone(r)
        self.assertEqual(r[0:6], b"\xff" * 6)  # broadcast: the client has no address yet
        self.assertEqual(r[12:14], b"\x08\x00")
        ip = r[14:34]
        self.assertEqual(ip[0], 0x45)
        self.assertEqual(csum(ip), 0, "IPv4 header checksum")
        total = struct.unpack("!H", ip[2:4])[0]
        self.assertEqual(len(r), max(60, 14 + total))
        self.assertEqual((ip[9], IPv4Address(ip[12:16]), IPv4Address(ip[16:20])),
                         (17, IPv4Address(SERVER), IPv4Address("255.255.255.255")))
        sport, dport, ulen = struct.unpack("!HHH", r[34:40])
        self.assertEqual((sport, dport, ulen), (67, 68, total - 20))
        bootp = r[42:14 + total]
        self.assertEqual(bootp[0], 2)  # BOOTREPLY
        self.assertEqual(struct.unpack("!I", bootp[4:8])[0], 0x11223344)
        self.assertEqual(IPv4Address(bootp[16:20]), IPv4Address(LEASE))  # yiaddr
        self.assertEqual(bootp[28:34], MAC)
        self.assertEqual(bootp[236:240], COOKIE)
        self.assertGreaterEqual(len(bootp), 300)
        opts = options(bootp[240:])
        self.assertEqual(opts[53], bytes([want_type]))
        self.assertEqual(IPv4Address(opts[54]), IPv4Address(SERVER))
        self.assertEqual(IPv4Address(opts[1]), IPv4Address("255.255.255.0"))
        self.assertEqual(IPv4Address(opts[3]), IPv4Address(SERVER))
        self.assertEqual(struct.unpack("!I", opts[51])[0], 3600)
        return opts

    def test_discover_gets_offer(self):
        self.check_reply(dhcp_client(1), 2)

    def test_request_gets_ack_with_other_options_present(self):
        extra = bytes([0, 55, 3, 1, 3, 6, 50, 4]) + IPv4Address(LEASE).packed  # a pad, a parameter list, option 50
        self.check_reply(dhcp_client(3, extra=extra), 5)

    def test_not_answered(self):
        for frame in (dhcp_client(7),  # RELEASE
                      dhcp_client(1, sport=67, dport=68),  # a server's reply on the wire
                      dhcp_client(1, sport=1234),  # not from the client port
                      dhcp_client(1, op=2),
                      dhcp_client(1, cookie=b"\0\0\0\0"),
                      dhcp_client(1)[:200],  # cut short
                      arp(LEASE)):
            self.assertIsNone(self.reply(frame))

    def test_truncated_options_are_not_read_past_the_end(self):
        # IP and UDP lengths agree with the frame, but the options end inside option 53 (its value byte is missing)
        self.assertIsNone(self.reply(dhcp_client(1, opts=COOKIE + bytes([53, 1]))))
        self.assertIsNone(self.reply(dhcp_client(1, opts=COOKIE + bytes([12, 200]))))  # a length past the end

    def test_uses_address(self):
        self.assertEqual(self.cli("uses", arp(LEASE).hex(), LEASE), "yes")  # announcement
        self.assertEqual(self.cli("uses", arp("0.0.0.0").hex(), LEASE), "no")  # probe: not yet in use
        mdns = b"\x01\x00\x5e\x00\x00\xfb" + MAC + b"\x08\x00" + ipv4(LEASE, "224.0.0.251", 17, b"\0" * 8)
        self.assertEqual(self.cli("uses", mdns.hex(), LEASE), "yes")
        self.assertEqual(self.cli("uses", dhcp_client(3).hex(), LEASE), "no")
        self.assertEqual(self.cli("uses", arp(LEASE)[:20].hex(), LEASE), "no")


if __name__ == "__main__":
    unittest.main()
