#pragma once
/* Audio packets of the Q8B's DisplayPort controller 2 (behind the DP-to-HDMI bridge): makes the running main link
 * carry the samples the audio DSP plays (q8b_dp_play). Free of kernel calls; host-tested in tests/q8b_dp_audio.cpp.
 *
 * Facts, no code, from Linux drivers/gpu/drm/msm/dp (dp_reg.h, dp_audio.c, dp_utils.*, dp_ctrl.c) and
 * sc8280xp.dtsi displayport-controller@ae9a000. [board: unproven]
 *
 * Offsets are relative to the controller's link region. The caller maps it as device memory, orders the accesses,
 * serialises them against other users of the registers, and calls only while the block is clocked: a read of an
 * unclocked block can stall the bus, so the link check here cannot protect against that. */
#include <stdint.h>

namespace malum::q8b_dp_audio {

inline constexpr uint64_t kDp2LinkPhys = 0x0ae9a400;  // the DT's third region; q8b_regdump's "dp2.link"
inline constexpr uint32_t kDp2LinkSize = 0x600;

struct Bus {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t off);
    void (*wr)(void *ctx, uint32_t off, uint32_t value);
};

enum class Result : uint8_t {
    kOk,
    kBadArgument,  // channels or rate; nothing read or written
    kLinkDown,     // main link off, in reset or not ready for video; nothing written
    kBadLanes,     // the controller reports three lanes; nothing written
    kNotHeld,      // written, but the enable bit does not read back as asked
};

/* channels: 2..8. lane_mbps: 1620, 2700, 5400 or 8100, the rate the link was trained at. It is a parameter because
 * no known register of the controller states it: MVID/NVID only gives the pixel clock as a fraction of the link
 * clock. The lane count comes from the controller. May be repeated, e.g. for another channel count. */
Result enable(const Bus &b, uint32_t channels, uint32_t lane_mbps) noexcept;
/* Clears the enable bit only and leaves the packet setup, as Linux does; works with the main link down too. */
Result disable(const Bus &b) noexcept;

/* The lane rate at which the running video mode has the refresh rate `mhz` (1/1000 Hz), or 0. The controller holds the
 * pixel clock only as a fraction of the link clock, so the refresh rate has to come from elsewhere: measured
 * (q8b_audio_check::refresh_mhz), or 60 Hz as a guess, which takes 30 Hz at 2700 for 60 Hz at 5400. The rates are far
 * apart, so 10 % is allowed: a frame more or less in half a second. */
uint32_t rate_at(const Bus &b, uint32_t mhz) noexcept;

/* The parity byte that follows each packet header byte. */
uint8_t header_parity(uint8_t header) noexcept;

} // namespace malum::q8b_dp_audio
