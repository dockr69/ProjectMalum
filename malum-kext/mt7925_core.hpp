#pragma once
/* MediaTek MT7925 (PCIe Wi-Fi), the part that needs no kernel: register addressing through BAR0, the ownership
 * handshake, chip ID, and the two firmware files. Register facts as in Linux mt76 (mt7925/pci.c, mt792x_core.c,
 * mt792x_regs.h, mt76_connac_mcu.h); not yet seen on this board. Host-tested (tests/mt7925_core_driver.cpp). */
#include <stddef.h>
#include <stdint.h>

namespace malum::mt7925 {

enum class Err : uint8_t {
    kOk,
    kOutOfBar,        /* the register lies beyond the BAR the loader handed over */
    kNoDevice,        /* reads all ones: nothing answers */
    kFwOwnTimeout,    /* the chip did not take ownership */
    kDrvOwnTimeout,   /* the chip did not give ownership to the host */
    kWrongChip,
    kPatchShort,
    kPatchSectionCount,
    kPatchSectionType,
    kPatchSectionRange,
    kRamShort,
    kRamRegionCount,
    kRamRegionRange,
    kBadPool,         /* DMA memory missing, unaligned, too small or not below 4 GiB */
    kResetTimeout,    /* the subsystem did not come back from its reset */
    kDmaBusy,         /* the DMA engine did not go idle */
    kRingRefused,     /* a ring register did not take its value */
    kTxTimeout,       /* the card did not take a buffer */
    kEventTimeout,    /* no answer from the MCU */
    kTooLong,
    kPatchSemaphore,
    kPatchRefused,
    kNotReady,        /* the firmware did not report itself running */
    kNoCapability,
    kMcuRefused,      /* the MCU answered a command with an error status */
    kBadClc,          /* the CLC tables of the RAM code file do not hold together */
    kNoBuffer,        /* every transmit buffer is still with the card */
};
const char *err_name(Err e) noexcept;

inline constexpr uint32_t kVendorDevice = 0x792514c3u; /* config space register 0 */
inline constexpr uint32_t kChipId = 0x70010200u, kHwRev = 0x70010204u;
inline constexpr uint32_t kLpctl = 0x7c060010u, kConnMisc = 0x7c0600f0u;
inline constexpr uint32_t kSetOwn = 1u << 0, kClrOwn = 1u << 1, kOwnSync = 1u << 2; /* kOwnSync: the chip has it */
inline constexpr uint32_t kRemapL1 = 0x155024u, kRemapL2 = 0x0120u, kRemapWindow = 0x130000u;
inline constexpr uint32_t kRemapL2Base = 0x18500000u;
inline constexpr uint32_t kLpctlOffset = 0x0e0010u; /* kLpctl in the fixed map */
inline constexpr uint32_t kMinBarSize = kRemapL1 + 4u;

inline constexpr uint32_t kOwnTries = 10, kOwnPolls = 50, kOwnPollUs = 1000, kClrOwnSettleUs = 2000;

/* How a chip address is reached: below 2 MiB and in the fixed map directly, else through the 64 KiB window at
 * kRemapWindow, set up by the L1 register, or for the rest of the chip by L1 pointing at L2. */
enum class Window : uint8_t { kBar, kL1, kL2 };
struct Target {
    Window window;
    uint32_t offset; /* in BAR0 */
};
Target resolve(uint32_t addr) noexcept;

struct Io {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t offset);
    void (*wr)(void *ctx, uint32_t offset, uint32_t value);
    void (*sleep_us)(void *ctx, uint32_t us);
    /* Called before the accesses it names (an access may never return), may be null. */
    void (*note)(void *ctx, const char *what, uint32_t offset);
    uint32_t bar_size;
};

/* One register of the chip. A remap register is put back right after the access. */
Err read32(const Io &io, uint32_t addr, uint32_t &value) noexcept;
Err write32(const Io &io, uint32_t addr, uint32_t value) noexcept;

/* Ownership handshake, both bounded to kOwnTries * kOwnPolls polls. */
Err firmware_own(const Io &io) noexcept;
Err driver_own(const Io &io) noexcept;

struct Chip {
    uint32_t id, rev;
};
/* kWrongChip still fills `chip`. */
Err read_chip(const Io &io, Chip &chip) noexcept;

/* WIFI_MT7925_PATCH_MCU_1_1_hdr.bin: big-endian header and section table at the start. */
inline constexpr uint32_t kMaxPatchSections = 8;
struct PatchSection {
    uint32_t addr, len, offset, sec_info; /* offset: of the data in the file */
};
struct Patch {
    char build_date[17], platform[5];
    uint32_t hw_sw_ver, patch_ver, sections;
    PatchSection section[kMaxPatchSections];
};
Err parse_patch(const uint8_t *file, size_t size, Patch &patch) noexcept;

/* WIFI_RAM_CODE_MT7925_1_1.bin: data from the start, then the region table and a little-endian trailer. */
inline constexpr uint32_t kMaxRamRegions = 16;
inline constexpr uint8_t kRegionNotDownloaded = 1u << 6; /* feature_set: kept by the driver (the CLC tables) */
inline constexpr uint8_t kRegionClc = 2;                 /* type */
struct RamRegion {
    uint32_t addr, len, offset;
    uint8_t feature_set, type;
};
struct Ram {
    char fw_version[11], build_date[16];
    uint8_t chip_id, eco, regions;
    RamRegion region[kMaxRamRegions];
};
Err parse_ram(const uint8_t *file, size_t size, Ram &ram) noexcept;

} // namespace malum::mt7925
