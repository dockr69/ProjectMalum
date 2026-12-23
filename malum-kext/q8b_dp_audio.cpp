/* Audio packets of the Q8B's DisplayPort controller 2; see q8b_dp_audio.hpp. */
#include "q8b_dp_audio.hpp"

namespace malum::q8b_dp_audio {

namespace {

enum Reg : uint32_t {
    kMainlinkCtrl = 0x000,    // bit 0 enable, bit 1 reset
    kConfiguration = 0x008,   // bits 5:4: lanes - 1
    kMvid = 0x010,            // pixel clock / link clock = MVID / NVID
    kNvid = 0x018,
    kTotal = 0x01c,           // vertical total << 16 | horizontal total
    kMainlinkReady = 0x040,   // bit 0: ready for video
    kMainlinkLevels = 0x044,  // bits 4:0: safe-to-exit level
    kAudioCfg = 0x200,        // bit 0: audio enable
    kAcrCtrl = 0x210,
    kSdpCfg = 0x228,
    kSdpCfg2 = 0x22c,
    /* packet headers: two words each */
    kTimestamp = 0x230,
    kStream = 0x240,
    kCopyManagement = 0x278,
    kIsrc = 0x290,
    kInfoframe = 0x2a8,
};

constexpr uint32_t kAudioOn = 1u << 0;
/* SDP_CFG: send timestamp, stream, copy management, ISRC and infoframe packets. */
constexpr uint32_t kSdpAudio = 1u << 1 | 1u << 2 | 1u << 5 | 1u << 6 | 1u << 20;
/* SDP_CFG2: infoframe and stream header byte 3 from registers. Off: the controller takes them from the stream. */
constexpr uint32_t kFromRegisters = 1u << 0 | 1u << 1;
/* Bits 31, 14 and 8 of ACR_CTRL: Linux always sets them, without naming them. */
constexpr uint32_t kAcrFixed = 1u << 31 | 1u << 14 | 1u << 8;
constexpr uint32_t kAcrRateShift = 4;
constexpr uint32_t kLevelMask = 0x1f;
constexpr uint32_t kPacketVersion = 0x11u << 2;  // header byte 3 of timestamp and infoframe

/* Times x in GF(16) with x^4 + x + 1. */
constexpr uint32_t times_x(uint32_t v) { return (v << 1 ^ (v >> 3) * 0x13) & 0xf; }

/* A header byte in bits 7:0 and its parity in bits 15:8. */
uint32_t protect(uint32_t header) {
    return header | uint32_t{header_parity(static_cast<uint8_t>(header))} << 8;
}

void write_header(const Bus &b, uint32_t reg, uint32_t type, uint32_t hb2, uint32_t hb3) {
    b.wr(b.ctx, reg, protect(type) << 16);  // header byte 0 is 0 in all audio packets, and so is its parity
    b.wr(b.ctx, reg + 4, protect(hb2) | protect(hb3) << 16);
}

void update(const Bus &b, uint32_t reg, uint32_t clear, uint32_t set) {
    b.wr(b.ctx, reg, (b.rd(b.ctx, reg) & ~clear) | set);
}

} // namespace

/* The header nibbles h (low), g (high) and the parity nibbles p (low), q (high) form h x^3 + g x^2 + p x + q, a
 * multiple of (x + 1)(x + a) over GF(16), a = 2. Solved: p = (a^2 + a + 1) h + (a + 1) g, q = h + g + p. */
uint8_t header_parity(uint8_t header) noexcept {
    const uint32_t h = header & 0xf, g = header >> 4;
    const uint32_t h2 = times_x(h);
    const uint32_t p = times_x(h2) ^ h2 ^ h ^ times_x(g) ^ g;
    const uint32_t q = h ^ g ^ p;
    return static_cast<uint8_t>(q << 4 | p);
}

Result enable(const Bus &b, uint32_t channels, uint32_t lane_mbps) noexcept {
    if (channels < 2 || channels > 8) return Result::kBadArgument;
    uint32_t rate;
    switch (lane_mbps) {
    case 1620: rate = 0; break;
    case 2700: rate = 1; break;
    case 5400: rate = 2; break;
    case 8100: rate = 3; break;
    default: return Result::kBadArgument;
    }

    if ((b.rd(b.ctx, kMainlinkCtrl) & 3) != 1 || !(b.rd(b.ctx, kMainlinkReady) & 1)) return Result::kLinkDown;
    uint32_t level;  // Linux's values per lane count
    switch ((b.rd(b.ctx, kConfiguration) >> 4 & 3) + 1) {
    case 1: level = 14; break;
    case 2: level = 8; break;
    case 4: level = 5; break;
    default: return Result::kBadLanes;
    }

    update(b, kSdpCfg, 0, kSdpAudio);
    update(b, kSdpCfg2, kFromRegisters, 0);
    write_header(b, kStream, 0x02, 0, channels - 1);
    write_header(b, kTimestamp, 0x01, 0x17, kPacketVersion);
    write_header(b, kInfoframe, 0x84, 0x1b, kPacketVersion);
    write_header(b, kCopyManagement, 0x05, 0x0f, 0);
    write_header(b, kIsrc, 0x06, 0x0f, b.rd(b.ctx, kIsrc + 4) >> 16 & 0xff);  // Linux keeps byte 3 here
    b.wr(b.ctx, kAcrCtrl, kAcrFixed | rate << kAcrRateShift);
    /* Linux also clears bits 31:12 here. They are undocumented and shared with video, so they stay. */
    update(b, kMainlinkLevels, kLevelMask, level);
    update(b, kAudioCfg, 0, kAudioOn);
    return b.rd(b.ctx, kAudioCfg) & kAudioOn ? Result::kOk : Result::kNotHeld;
}

uint32_t rate_at(const Bus &b, uint32_t refresh_mhz) noexcept {
    const uint64_t m = b.rd(b.ctx, kMvid), n = b.rd(b.ctx, kNvid);
    const uint32_t total = b.rd(b.ctx, kTotal);
    const uint64_t pixels = uint64_t{total >> 16} * (total & 0xffff);
    if (!refresh_mhz || !m || !n || !pixels || m > 0xffffff || n > 0xffffff) return 0;  // both are 24-bit values
    static constexpr uint32_t kRates[] = {1620, 2700, 5400, 8100};
    for (const uint32_t mbps : kRates) {
        const uint64_t mhz = m * mbps * 100'000'000u / n / pixels;  // link clock: 100 kHz per Mbit/s; in 1/1000 Hz
        if (mhz * 10 >= uint64_t{refresh_mhz} * 9 && mhz * 10 <= uint64_t{refresh_mhz} * 11) return mbps;
    }
    return 0;
}

Result disable(const Bus &b) noexcept {
    update(b, kAudioCfg, kAudioOn, 0);
    return b.rd(b.ctx, kAudioCfg) & kAudioOn ? Result::kNotHeld : Result::kOk;
}

} // namespace malum::q8b_dp_audio
