#pragma once
/* MT7925 MCU protocol: command and event format, the patch semaphore, both firmware downloads and the capability
 * query. Facts as in Linux mt76 (mt76_connac_mcu.c/.h, mt7925/mcu.c); not yet seen on this board. */
#include "mt7925_dma.hpp"

namespace malum::mt7925 {

inline constexpr uint8_t kCmdTargetAddress = 0x01, kCmdFwStart = 0x02, kCmdPatchStart = 0x05,
                         kCmdPatchFinish = 0x07, kCmdPatchSem = 0x10;
inline constexpr uint16_t kUniChipConfig = 0x0e, kUniNicCapability = 3;
inline constexpr uint32_t kCmdHeader = 64, kUniHeader = 48, kEventHeader = 44;
/* patch semaphore: request, then the answers */
inline constexpr uint32_t kSemRelease = 0, kSemGet = 1;
inline constexpr uint8_t kSemIsDownloaded = 1, kSemGranted = 2, kSemReleased = 3;
inline constexpr uint32_t kPatchStartAddr0 = 0x900000u, kPatchStartAddr1 = 0xe0002800u;
inline constexpr uint32_t kFwdlChunk = 4096;
inline constexpr uint32_t kFwReady = 3u; /* CONN_ON_MISC */
inline constexpr uint32_t kEventTimeoutUs = 3000000u;

/* A command without the "uni" format; `event` receives the whole answer, `event_len` its length. */
Err command(Dev &dev, uint8_t cid, const void *payload, uint32_t n, uint8_t *event, uint32_t cap,
            uint32_t &event_len) noexcept;

/* status: what the chip answered (kSemGranted, kSemIsDownloaded or kSemReleased) */
Err patch_semaphore(Dev &dev, uint32_t op, uint8_t &status) noexcept;

uint32_t patch_mode(uint32_t sec_info) noexcept;
uint32_t ram_mode(uint8_t feature_set) noexcept;

/* Semaphore, sections, finish, release. A chip that already has the patch is left alone. */
Err load_patch(Dev &dev, const uint8_t *file, size_t size) noexcept;
/* Every downloadable region, then FW_START and the wait for CONN_ON_MISC to report it running. */
Err load_ram(Dev &dev, const uint8_t *file, size_t size) noexcept;

struct Capability {
    bool has_mac, has_phy;
    uint8_t mac[6];
    uint8_t nss; /* spatial streams; antennas are the low nss bits */
    uint8_t has_5ghz, has_6ghz, max_bw, dbdc, he, eht;
    uint64_t chip_cap;
};
Err read_capability(Dev &dev, Capability &cap) noexcept;

} // namespace malum::mt7925
