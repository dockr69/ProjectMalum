#pragma once
/* After the firmware runs: the card's limits and regulatory tables, one station interface on band 0 and scans.
 * Commands as in Linux mt76 (mt7925/mcu.c, init.c, mt76_connac_mcu.c); scans proven on the board 2026-12-24.
 * Host-tested against the fake card (tests/mt7925_radio_driver.cpp). */
#include "mt7925_mcu.hpp"
#include "mt7925_rx.hpp"
#include "wlan_frames.hpp"

namespace malum::mt7925 {

inline constexpr uint16_t kUniDevInfo = 0x01, kUniBssInfo = 0x02, kUniStaRec = 0x03, kUniBandConfig = 0x08,
                          kUniSetDomain = 0x15, kUniScan = 0x16, kUniPowerLimit = 0x2c, kUniEfuse = 0x2d;
inline constexpr uint8_t kEventScanDone = 0x0e, kEventBeaconLoss = 0x0c;
inline constexpr uint32_t kEventEid = 36;
/* The one interface and its station entries, as Linux numbers them */
inline constexpr uint8_t kBssIndex = 0, kWlanSelf = 19, kWlanPeer = 1;

/* A "uni" command: `payload` starts with its 4 fixed bytes. Waits for the answer, which lands in `event`;
 * commands about the device, BSS or station fail with kMcuRefused on a non-zero status. */
Err uni(Dev &dev, uint16_t cid, const uint8_t *payload, uint32_t n, uint8_t *event, uint32_t cap,
        uint32_t &event_len, bool query = false) noexcept;
Err uni(Dev &dev, uint16_t cid, const uint8_t *payload, uint32_t n) noexcept;

/* A tag-length-value writer for the payloads. `add` returns the zeroed body, null when it does not fit. */
struct Tlv {
    uint8_t *buf;
    uint32_t cap, len;
    bool full;
    uint8_t *add(uint16_t tag, uint32_t body) noexcept;
};

/* One byte of the efuse. */
Err efuse_byte(Dev &dev, uint32_t offset, uint8_t &value) noexcept;
/* Buffer mode from the efuse, then the MAC registers (RX length, station table, both bands). */
Err radio_setup(Dev &dev) noexcept;
/* The station interface with address `mac` (Linux mt76_connac_mcu_uni_add_dev). */
Err add_interface(Dev &dev, const uint8_t mac[6]) noexcept;

/* Lets the receiver pass frames to the host: without this the card scans and hands over none (Linux
 * mt7925_configure_filter, sent whenever an interface starts). */
Err rx_filter(Dev &dev) noexcept;

/* The CLC tables of the RAM code file for the world domain "00"; `sent` counts the rules given to the card. */
Err load_clc(Dev &dev, const uint8_t *ram, size_t size, uint32_t &sent) noexcept;

struct Channel {
    uint8_t number;
    uint32_t flags; /* kNoTransmit, kRadar */
};
inline constexpr uint32_t kNoTransmit = 1u << 1, kRadar = 1u << 3; /* cfg80211's channel flags */
inline constexpr uint32_t kMaxBandChannels = 64;
/* The channels of a band in the world domain; returns their number. */
uint32_t band_channels(uint8_t band, Channel out[kMaxBandChannels]) noexcept;
/* Tells the card the domain and its channels; `bands` is a bit per band number. */
Err set_domain(Dev &dev, uint32_t bands) noexcept;

inline constexpr uint32_t kKinds = 16;
struct ScanStats {
    uint32_t frames, beacons, other, by_mcu; /* by_mcu: frames that came on the event ring */
    uint32_t unreadable, first[4]; /* buffers that are no frame, and how the first of them began */
    uint32_t ms, kinds[kKinds]; /* how long it took; frames by the high four bits of the frame control's first byte, type 0 */
    int strongest;            /* dBm over all frames, 0: none */
};
/* The network a join looks for: the strongest joinable access point with this name. */
struct ScanTarget {
    uint8_t ssid[32];
    uint8_t ssid_len;
    bool found;
    wlan::Bss best;
};
/* A passive scan of one band: nothing is transmitted. Ends with the card's "scan done" or a timeout. */
Err scan(Dev &dev, uint8_t band, wlan::ScanTable &table, ScanStats &stats, ScanTarget *target = nullptr) noexcept;

} // namespace malum::mt7925
