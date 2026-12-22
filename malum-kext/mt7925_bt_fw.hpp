#pragma once
/* MT7925 Bluetooth patch image and its WMT download, free of kernel calls (host-tested in
 * tests/mt7925_bt_fw.cpp). Research R10.3; layout and protocol as the Linux MT79xx loader uses them
 * (drivers/bluetooth/btmtk.c btmtk_setup_firmware_79xx, btmtk.h; written fresh from that description):
 *
 *   image   32-byte header (build time [16], platform [4], hwver, swver LE16, magic LE32)
 *           64-byte global descriptor (patch version, subsystem, feature options, section count: LE32 at +12)
 *           64 bytes per section map: type, payload offset, payload size (LE32), then a 52-byte download spec
 *           whose first two words are the target address and the download size
 *   download per section with a download size: one WMT "patch download" carrying mode byte 0 plus the spec,
 *           then the payload in blocks of at most 250 bytes flagged start / continue / end
 *   WMT     HCI vendor command 0xfc6f: dir 1, op, LE16 (data length + 1), flag, data
 *
 * The firmware file (linux-firmware mediatek/mt7925/BT_RAM_CODE_MT7925_1_<n>_hdr.bin) is loaded at run time
 * and never committed. */
#include <stddef.h>
#include <stdint.h>

namespace malum::mt7925bt {

inline constexpr uint32_t kHeaderSize = 32;
inline constexpr uint32_t kGlobalSize = 64;
inline constexpr uint32_t kSectionMapSize = 64;
inline constexpr uint32_t kSectionSpecOffset = 12;  // within a section map
inline constexpr uint32_t kSectionSpecSize = 52;
inline constexpr uint32_t kBlockSize = 250;
inline constexpr uint16_t kWmtOpcode = 0xfc6f;
inline constexpr uint8_t kWmtPatchDownload = 0x01;
inline constexpr uint8_t kPktStart = 1, kPktContinue = 2, kPktEnd = 3;

enum class Err : uint8_t { kOk, kTooSmall, kNoSections, kTruncated, kNoSuchSection, kSectionOutOfBounds };

struct Image {
    uint16_t hwver, swver;
    uint32_t sections;
    char datetime[17];  // NUL-terminated copy of the header's build time
};

struct Section {
    uint32_t type, offset, size;  // as the section map states them
    uint32_t dl_addr, dl_size;    // from the download spec; dl_size 0 = not downloaded
    const uint8_t *spec;          // kSectionSpecSize bytes, sent with the section's announcement
    const uint8_t *payload;       // dl_size bytes at offset, checked to lie inside the image
};

/* Header and section count; the maps of all sections must lie inside len. */
Err parse(const uint8_t *fw, size_t len, Image &out) noexcept;
/* Section i of an image parse() accepted; its payload must lie inside len. */
Err section(const uint8_t *fw, size_t len, uint32_t i, Section &out) noexcept;

/* One HCI command packet (opcode LE16, parameter length, parameters) carrying a WMT command; returns its
 * length, or 0 if data exceeds kBlockSize + 1 bytes or out is too small. */
size_t wmt_command(uint8_t op, uint8_t flag, const uint8_t *data, uint16_t dlen, uint8_t *out, size_t cap) noexcept;
/* The section announcement: WMT patch download, flag 0, data = mode byte 0 + the 52-byte spec. */
size_t announce(const Section &s, uint8_t *out, size_t cap) noexcept;

/* Splits a payload into WMT patch download blocks. The first block is flagged start (even when it is also the
 * last), the last of several end, the others continue. */
struct Chunker {
    const uint8_t *p;
    uint32_t left;
    bool started = false;

    bool next(const uint8_t *&data, uint16_t &len, uint8_t &flag) noexcept;
};

/* "mediatek/mt7925/BT_RAM_CODE_MT7925_1_<n>_hdr.bin", n = (fw_version & 0xff) + 1 in hex. False for any chip
 * but 0x7925 or a buffer too small. */
bool firmware_name(uint32_t dev_id, uint32_t fw_version, char *out, size_t cap) noexcept;

}  // namespace malum::mt7925bt
