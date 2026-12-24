#pragma once
/* What the card must be told about the network we join, and how frames are handed to it. Commands and the transmit
 * descriptor as in Linux mt76 (mt7925/mcu.c, mac.c, mt76_connac_mcu.c); not yet seen on this board. Host-tested
 * (tests/mt7925_link_driver.cpp). */
#include "mt7925_radio.hpp"

namespace malum::mt7925 {

inline constexpr uint16_t kUniRoc = 0x27;
inline constexpr uint8_t kEventRoc = 0x27, kRocToken = 1;
inline constexpr uint8_t kRateCck1 = 14, kRateOfdm6 = 18; /* entries of the card's fixed rate table */
inline constexpr uint8_t kCipherCcmpMcu = 4;

Err set_fixed_rates(const Io &io) noexcept; /* the two basic rates management frames go out with */

/* The BSS record: the network's address, channel and security; `connected` once associated. */
Err bss_update(Dev &dev, const wlan::Bss &bss, const uint8_t own[6], bool connected) noexcept;
/* The record for the access point: before authentication, and again once associated. */
Err sta_update(Dev &dev, const wlan::Bss &bss, bool associated, uint16_t aid) noexcept;
Err sta_remove(Dev &dev) noexcept;
/* A CCMP key: the pairwise one for the access point, or the group key `index` 1..3. */
Err set_key(Dev &dev, const uint8_t bssid[6], bool pairwise, uint8_t index, const uint8_t key[16],
            const uint8_t rsc[6]) noexcept;
/* Stay on the network's channel while joining; the card grants it with an event. */
Err roc_acquire(Dev &dev, const wlan::Bss &bss, uint32_t duration_ms) noexcept;
Err roc_abort(Dev &dev) noexcept;

/* Frames given to the card and not yet given back. */
struct Tx {
    uint32_t busy;               /* a bit per frame buffer */
    uint32_t age[kTxFrames];     /* ticks since it was queued */
    uint32_t sent, full, reclaimed;
};
/* An 802.11 management frame at the basic rate `rate`. */
Err send_mgmt(Dev &dev, Tx &tx, const uint8_t *frame, uint32_t len, uint8_t rate) noexcept;
/* An Ethernet frame to the access point; `protect` once the pairwise key is in. kNoBuffer: try again later. */
Err send_data(Dev &dev, Tx &tx, const uint8_t *frame, uint32_t len, bool protect) noexcept;
/* A "frames are done" notice from the card (packet type 6); false if the buffer is something else. */
bool tx_done(Tx &tx, const uint8_t *buf, uint32_t len) noexcept;
/* One tick of time: buffers the card has kept for `limit` ticks are taken back. */
void tx_age(Tx &tx, uint32_t limit) noexcept;

} // namespace malum::mt7925
