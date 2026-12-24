/* Which HCI packets malum_bt_trace=1 logs, and how much of each: advertising and inquiry traffic would hide the rest,
 * and keys stay out of the log. */
#pragma once
#include "bt_link.hpp"

namespace malum::bt {

inline constexpr uint32_t kTraceBytes = 32u;

/* The number of bytes to print, 0: leave the packet out. */
inline uint32_t trace_length(Packet type, const uint8_t *d, size_t len) noexcept {
    const uint32_t all = len < kTraceBytes ? static_cast<uint32_t>(len) : kTraceBytes;
    const auto word = [d](uint32_t at) { return static_cast<uint32_t>(d[at] | (d[at + 1u] << 8)); };
    const auto noise = [](uint32_t opcode) { /* scan and advertising set-up, inquiry */
        return (opcode >= 0x2005u && opcode <= 0x200cu) || (opcode >= 0x2035u && opcode <= 0x2042u) ||
               opcode == 0x0401u || opcode == 0x0402u;
    };
    if (type == Packet::kCommand && len >= 3u) {
        const uint32_t opcode = word(0u);
        if (noise(opcode)) return 0u;
        /* link key and PIN replies, LE Encrypt, Start Encryption, Long Term Key reply, resolving list */
        const bool key = opcode == 0x040bu || opcode == 0x040du || opcode == 0x0411u || opcode == 0x2017u ||
                         opcode == 0x2019u || opcode == 0x201au || opcode == 0x2027u;
        return key ? 3u : all;
    }
    if (type == Packet::kEvent && len >= 3u) {
        if (d[0] == 0x3eu && (d[2] == 0x02u || d[2] == 0x0bu || d[2] == 0x0du)) return 0u; /* advertising */
        if (d[0] == 0x01u || d[0] == 0x02u || d[0] == 0x22u || d[0] == 0x2fu) return 0u;   /* inquiry */
        if (d[0] == 0x0eu && len >= 5u) {
            if (noise(word(3u))) return 0u;
            if (word(3u) == 0x2017u || word(3u) == 0x2018u) return 6u; /* LE Encrypt, LE Rand */
        }
        if (d[0] == 0x0fu && len >= 6u && noise(word(4u))) return 0u;
        if (d[0] == 0x18u) return 2u;                      /* link key notification */
        if (d[0] == 0x3eu && (d[2] == 0x08u || d[2] == 0x09u)) return 4u; /* public key, DH key */
        return all;
    }
    if (type == Packet::kAcl && len >= 4u) {
        if (len >= 9u && word(6u) == 0x0006u) return 9u; /* pairing: only what kind of message */
        return all;
    }
    return all < 4u ? all : 4u;
}

} // namespace malum::bt
