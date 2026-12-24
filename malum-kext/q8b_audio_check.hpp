#pragma once
/* What has to be true before the Q8B's HDMI audio touches hardware, free of kernel calls (host-tested in
 * tests/q8b_audio_check.cpp). Facts, no code, from Linux gcc-sc8280xp.c, dispcc-sc8280xp.c, sc8280xp.dtsi.
 *
 *  - Display: an access to a block without power or clocks is never answered and stops the whole SoC. Each register
 *    in kDpPower is readable once the ones before it are on, so the walk ends at the first that is off.
 *  - DMA: the audio DSP reads the samples as stream 0xc01, which has to bypass apps_smmu like the USB streams. */
#include <stdint.h>

#include "q8b_usb_host.hpp"

namespace malum::q8b_audio_check {

struct Power {
    const char *name;
    uint64_t phys;
    enum Kind : uint8_t {
        kDomain,  // GDSCR: bit 31 set is on
        kClock,   // CBCR: bit 31 clear is on
        kGated,   // CBCR of a bus clock the hardware may gate while idle: enabled and gated (bits 0, 1) is on, too
    } kind;
};
inline constexpr uint64_t kGcc = 0x00100000, kDispcc0 = 0x0af00000;
inline constexpr uint32_t kDispccWindow = 0x4000;
inline constexpr Power kDpPower[] = {
    {"gcc disp_ahb", kGcc + 0x27004, Power::kGated},  // the path to dispcc0 itself
    {"mdss gdsc", kDispcc0 + 0x3000, Power::kDomain},
    {"mdss_ahb", kDispcc0 + 0x20bc, Power::kClock},
    {"mdss_mdp", kDispcc0 + 0x200c, Power::kClock},
    {"mdss_vsync", kDispcc0 + 0x203c, Power::kClock},
    {"dptx2_aux", kDispcc0 + 0x20a4, Power::kClock},
    {"dptx2_link", kDispcc0 + 0x2090, Power::kClock},
    {"dptx2_link_intf", kDispcc0 + 0x2094, Power::kClock},
    {"dptx2_pixel0", kDispcc0 + 0x207c, Power::kClock},
};

bool is_on(Power::Kind kind, uint32_t value) noexcept;

struct Bus {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint64_t phys);
    void (*seen)(void *ctx, const Power &p, uint32_t value, bool on);  // after each read
};
/* nullptr when everything DisplayPort controller 2 needs is on, else the first that is not; reads nothing after it. */
const Power *first_off(const Bus &b) noexcept;

inline constexpr uint16_t kAudioSid = 0xc01;
using Dma = q8b_usb_host::Dma;
/* Where the stream goes now, without a write: Switched stands for "a group translates or faults it". */
Dma route(const volatile uint32_t *gr0, uint16_t sid) noexcept;
const char *route_text(Dma d) noexcept;
/* Lets the stream bypass: by its group's S2CR, or with a group of its own if none takes it. *index: the group
 * touched, or -1. Only Bypass and Switched are good. A claim that does not hold is taken back. */
using Write = q8b_usb_host::S2crWrite;
Dma open_stream(volatile uint32_t *gr0, uint16_t sid, int32_t *index, Write write = q8b_usb_host::write_s2cr) noexcept;

/* Refresh rate in 1/1000 Hz from a 32-bit frame counter read twice; 0 if it stands still or makes no sense. */
uint32_t refresh_mhz(uint32_t before, uint32_t after, uint64_t elapsed_ns) noexcept;

} // namespace malum::q8b_audio_check
