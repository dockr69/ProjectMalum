#pragma once
/* MAC addresses of the USB network link, stable across boots: derived from a board serial (the NVMe serial on
 * the Q8B) with FNV-1a, locally administered unicast. The host side differs in the last bit. Host-tested in
 * tests/test_q8b_usb.py (TestUsbMac). */

#include <stddef.h>
#include <stdint.h>

namespace ravyn::usb_mac {

inline void derive(const uint8_t *serial, size_t n, uint8_t out[6]) noexcept {
    if (!serial || n == 0u) {
        const uint8_t fallback[6] = {0x02u, 0x00u, 0x00u, 0x00u, 0x00u, 0x01u};
        for (int i = 0; i < 6; ++i)
            out[i] = fallback[i];
        return;
    }
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; ++i)
        h = (h ^ serial[i]) * 0x100000001b3ull;
    for (int i = 0; i < 6; ++i)
        out[i] = static_cast<uint8_t>(h >> (8 * i));
    out[0] = static_cast<uint8_t>((out[0] & 0xfcu) | 0x02u); /* locally administered, unicast */
}

inline void host_of(const uint8_t device[6], uint8_t out[6]) noexcept {
    for (int i = 0; i < 6; ++i)
        out[i] = device[i];
    out[5] = static_cast<uint8_t>(out[5] ^ 1u);
}

} // namespace ravyn::usb_mac
