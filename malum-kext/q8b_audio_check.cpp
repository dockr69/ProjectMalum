/* Preconditions of the Q8B's HDMI audio; see q8b_audio_check.hpp. */
#include "q8b_audio_check.hpp"

#include "../malum-xlate/q8b/q8b_smmu500.h"

namespace malum::q8b_audio_check {

bool is_on(Power::Kind kind, uint32_t value) noexcept {
    if (value == 0xffffffffu) return false;  // nobody answered
    const bool top = value >> 31;
    if (kind == Power::kDomain) return top;
    return !top || (kind == Power::kGated && (value & 3u) == 3u);
}

const Power *first_off(const Bus &b) noexcept {
    for (const Power &p : kDpPower) {
        const uint32_t v = b.rd(b.ctx, p.phys);
        const bool on = is_on(p.kind, v);
        if (b.seen) b.seen(b.ctx, p, v, on);
        if (!on) return &p;
    }
    return nullptr;
}

Dma route(const volatile uint32_t *gr0, uint16_t sid) noexcept {
    const int32_t r = mq8b_usb_route(gr0, sid);
    if (r >= 0) return Dma::Switched;
    if (r == MQ8B_USB_READY) return Dma::Bypass;
    if (r == MQ8B_USB_UNMATCHED) return Dma::Unmatched;
    return r == MQ8B_USB_MULTIPLE ? Dma::Multiple : Dma::Reserved;
}

const char *route_text(Dma d) noexcept {
    switch (d) {
    case Dma::Bypass: return "bypass";
    case Dma::Switched: return "translate or fault, can be switched";
    case Dma::Unmatched: return "unmatched and faulting, needs a group";
    case Dma::Multiple: return "several groups, cannot be used";
    case Dma::Reserved: return "reserved type, cannot be used";
    case Dma::WriteIgnored: return "write ignored";
    }
    return "?";
}

Dma open_stream(volatile uint32_t *gr0, uint16_t sid, int32_t *index, Write write) noexcept {
    const Dma d = q8b_usb_host::bypass_stream(gr0, sid, index, write);
    if (d != Dma::Unmatched) return d;
    const uint32_t scr0 = gr0[0];
    const bool extended = scr0 & SMMU500_SCR0_EXIDENABLE;
    if (!extended && sid > 0x7fffu) return d;
    uint32_t count = gr0[0x20u / 4u] & 0xffu;
    if (count > 128u) count = 128u;
    /* from the top: firmware and hypervisor hand groups out from 0 */
    for (uint32_t i = count; i-- > 0;) {
        volatile uint32_t *smr = gr0 + SMMU500_GR0_SMR(i) / 4u, *s2cr = gr0 + SMMU500_GR0_S2CR(i) / 4u;
        if (extended ? *s2cr & SMMU500_S2CR_EXIDVALID : *smr & SMMU500_SMR_VALID) continue;
        *index = static_cast<int32_t>(i);
        /* the write that makes the group valid comes last */
        if (extended) {
            write(smr, sid);
            write(s2cr, SMMU500_S2CR_TYPE_BYPASS | SMMU500_S2CR_EXIDVALID);
        } else {
            write(s2cr, SMMU500_S2CR_TYPE_BYPASS);
            write(smr, SMMU500_SMR_VALID | sid);
        }
        if (mq8b_usb_route(gr0, sid) == MQ8B_USB_READY) return Dma::Switched;
        write(extended ? s2cr : smr, 0);
        return Dma::WriteIgnored;
    }
    return d;
}

uint32_t refresh_mhz(uint32_t before, uint32_t after, uint64_t elapsed_ns) noexcept {
    const uint64_t frames = after - before;  // modulo 2^32
    if (elapsed_ns < 100'000'000u || !frames || frames > 100'000u) return 0;
    const uint64_t mhz = frames * 1'000'000'000'000u / elapsed_ns;
    return mhz >= 10'000 && mhz <= 250'000 ? static_cast<uint32_t>(mhz) : 0;
}

} // namespace malum::q8b_audio_check
