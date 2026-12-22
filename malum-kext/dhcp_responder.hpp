#pragma once
/* A minimal DHCP server for the QEMU Ethernet crossover test (eth_crossover.cpp), free of kernel calls
 * (host-tested in tests/test_dhcp_responder.py). It answers a client's DISCOVER with an OFFER and its REQUEST with
 * an ACK for one fixed lease (mask 255.255.255.0, router = server, 1 h), and recognises the first frame the client
 * sends from the leased address: the proof that macOS's own DHCP client (IPConfiguration) took the lease. */
#include <stdint.h>

namespace ravyn::dhcp {

struct Lease {
    uint32_t client_ip, server_ip; /* host byte order */
};

inline constexpr uint32_t kMaxReply = 400;
inline constexpr uint32_t kReplyTypeOffset = 284; /* option 53's value in a reply: 2 OFFER, 5 ACK */

/* The OFFER or ACK for a client DISCOVER or REQUEST in `frame` (Ethernet), written to `out`: its length, or 0 for
 * any other frame (or `cap` too small). Broadcast at both layers: the client has no address yet. */
uint32_t reply(const uint8_t *frame, uint32_t len, const Lease &lease, uint8_t *out, uint32_t cap) noexcept;

/* True when `frame` comes from `ip`: an ARP packet with it as sender address, or an IPv4 packet with it as source. */
bool uses_address(const uint8_t *frame, uint32_t len, uint32_t ip) noexcept;

}  // namespace ravyn::dhcp
