#pragma once
/* The receive descriptor in front of every frame the MT7925 puts on an RX ring. Layout as in Linux mt76
 * (mt7925/mac.c, mt76_connac3_mac.h); not yet seen on this board. Pure: host-tested and fuzzed. */
#include <stdint.h>

namespace malum::mt7925 {

struct RxFrame {
    const uint8_t *data; /* inside the given buffer: an 802.11 frame, or 802.3 when header_translated */
    uint32_t len;
    bool header_translated;
    uint8_t band, channel; /* band 1..3 */
    bool has_signal;
    int8_t signal; /* dBm, the strongest chain */
    uint16_t wlan_idx;
    uint8_t sec_mode, key_id; /* sec_mode 0: the card did not decrypt */
    bool icv_error, mic_error, cipher_mismatch, fcs_error;
    bool has_pn;
    uint8_t pn[6]; /* packet number, most significant first */
};

/* False for anything that is not a received frame, or that does not fit its own length. */
bool parse_rx(const uint8_t *buf, uint32_t size, RxFrame &out) noexcept;

} // namespace malum::mt7925
