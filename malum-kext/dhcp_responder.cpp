/* Minimal DHCP server for the QEMU crossover test; see dhcp_responder.hpp. RFC 2131/2132 layout: BOOTP fixed part
 * (236 bytes), magic cookie, then options. */
#include "dhcp_responder.hpp"

namespace ravyn::dhcp {

namespace {

constexpr uint32_t kEth = 14, kIp = 20, kUdp = 8, kBootp = 236, kMinBootp = 300;
constexpr uint32_t kLeaseSeconds = 3600;
constexpr uint8_t kCookie[4] = {0x63, 0x82, 0x53, 0x63};
constexpr uint8_t kServerMac[6] = {0x02, 0x4d, 0x61, 0x6c, 0xff, 0xfe}; /* locally administered */
enum : uint8_t { kDiscover = 1, kOffer = 2, kRequest = 3, kAck = 5 };
static_assert(kEth + kIp + kUdp + kBootp + 4 + 2 == kReplyTypeOffset, "cookie, then option 53 first");

uint16_t be16(const uint8_t *p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
uint32_t be32(const uint8_t *p) {
    return uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3];
}
void put16(uint8_t *p, uint32_t v) { p[0] = uint8_t(v >> 8), p[1] = uint8_t(v); }
void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16), put16(p + 2, v); }

/* The client's message type (option 53), or 0 when `frame` is not a well-formed client message. */
uint8_t client_message(const uint8_t *f, uint32_t len) {
    if (len < kEth + kIp + kUdp + kBootp + 4 || be16(f + 12) != 0x0800) return 0;
    const uint8_t *ip = f + kEth;
    const uint32_t ihl = (ip[0] & 0xfu) * 4u;
    if ((ip[0] >> 4) != 4 || ihl < kIp || ip[9] != 17) return 0;
    const uint32_t ip_end = kEth + be16(ip + 2);
    const uint8_t *udp = ip + ihl;
    const uint32_t bootp_at = kEth + ihl + kUdp;
    if (ip_end > len || bootp_at + kBootp + 4 > ip_end) return 0;
    if (be16(udp) != 68 || be16(udp + 2) != 67) return 0;
    const uint8_t *b = f + bootp_at;
    if (b[0] != 1 || b[1] != 1 || b[2] != 6) return 0;
    for (int i = 0; i < 4; ++i)
        if (b[kBootp + i] != kCookie[i]) return 0;
    for (uint32_t i = bootp_at + kBootp + 4; i < ip_end;) {
        const uint8_t code = f[i];
        if (code == 255) break;
        if (code == 0) {
            ++i;
            continue;
        }
        if (i + 2 > ip_end || i + 2 + f[i + 1] > ip_end) return 0;
        if (code == 53 && f[i + 1] == 1) return f[i + 2];
        i += 2 + f[i + 1];
    }
    return 0;
}

uint16_t checksum(const uint8_t *p, uint32_t n) {
    uint32_t s = 0;
    for (uint32_t i = 0; i + 1 < n; i += 2) s += be16(p + i);
    while (s >> 16) s = (s & 0xffffu) + (s >> 16);
    return static_cast<uint16_t>(~s);
}

}  // namespace

uint32_t reply(const uint8_t *f, uint32_t len, const Lease &lease, uint8_t *out, uint32_t cap) noexcept {
    const uint8_t type = client_message(f, len);
    if ((type != kDiscover && type != kRequest) || !out) return 0;
    const uint32_t ihl = (f[kEth] & 0xfu) * 4u;
    const uint8_t *req = f + kEth + ihl + kUdp;
    const uint32_t total = kEth + kIp + kUdp + kMinBootp;
    if (cap < total) return 0;
    for (uint32_t i = 0; i < total; ++i) out[i] = 0;
    uint8_t *eth = out, *ip = out + kEth, *udp = ip + kIp, *b = udp + kUdp;
    for (int i = 0; i < 6; ++i) eth[i] = 0xff, eth[6 + i] = kServerMac[i];
    put16(eth + 12, 0x0800);
    ip[0] = 0x45, ip[8] = 64, ip[9] = 17;
    put16(ip + 2, kIp + kUdp + kMinBootp);
    put32(ip + 12, lease.server_ip);
    put32(ip + 16, 0xffffffffu);
    put16(ip + 10, checksum(ip, kIp));
    put16(udp, 67), put16(udp + 2, 68), put16(udp + 4, kUdp + kMinBootp); /* UDP checksum 0: none (IPv4) */
    b[0] = 2, b[1] = 1, b[2] = 6;
    for (int i = 0; i < 4; ++i) b[4 + i] = req[4 + i];   /* xid */
    b[10] = req[10], b[11] = req[11];                     /* flags */
    put32(b + 16, lease.client_ip);                       /* yiaddr */
    put32(b + 20, lease.server_ip);                       /* siaddr */
    for (int i = 0; i < 16; ++i) b[28 + i] = req[28 + i]; /* chaddr */
    uint8_t *o = b + kBootp;
    for (int i = 0; i < 4; ++i) *o++ = kCookie[i];
    *o++ = 53, *o++ = 1, *o++ = type == kDiscover ? kOffer : kAck;
    *o++ = 54, *o++ = 4, put32(o, lease.server_ip), o += 4;
    *o++ = 51, *o++ = 4, put32(o, kLeaseSeconds), o += 4;
    *o++ = 1, *o++ = 4, put32(o, 0xffffff00u), o += 4;
    *o++ = 3, *o++ = 4, put32(o, lease.server_ip), o += 4;
    *o = 255;
    return total;
}

bool uses_address(const uint8_t *f, uint32_t len, uint32_t addr) noexcept {
    if (!f || len < kEth + 28) return false;
    const uint16_t type = be16(f + 12);
    if (type == 0x0806) return be16(f + kEth + 2) == 0x0800 && be32(f + kEth + 14) == addr;
    return type == 0x0800 && (f[kEth] >> 4) == 4 && be32(f + kEth + 12) == addr;
}

}  // namespace ravyn::dhcp
