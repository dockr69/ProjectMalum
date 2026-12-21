/* Q8B USB host preflight; see q8b_usb_host.hpp. */
#include "q8b_usb_host.hpp"

#include "../malum-xlate/q8b/q8b_smmu500.h"

namespace ravyn::q8b_usb_host {

uint32_t power_problems(uint32_t gdscr, uint32_t master, uint32_t cfg_noc, uint32_t aggre) noexcept {
    uint32_t p = 0;
    if ((gdscr >> 31) == 0u) p |= 1u;
    if ((master >> 31) != 0u) p |= 2u;
    if ((cfg_noc >> 31) != 0u) p |= 4u;
    if ((aggre >> 31) != 0u) p |= 8u;
    return p;
}

void write_s2cr(volatile uint32_t *reg, uint32_t value) noexcept { *reg = value; }

Dma bypass_stream(volatile uint32_t *gr0, uint16_t sid, int32_t *index, S2crWrite write) noexcept {
    *index = -1;
    const int32_t route = mq8b_usb_route(gr0, sid);
    if (route == MQ8B_USB_READY) return Dma::Bypass;
    if (route == MQ8B_USB_UNMATCHED) return Dma::Unmatched;
    if (route == MQ8B_USB_MULTIPLE) return Dma::Multiple;
    if (route < 0) return Dma::Reserved;
    *index = route;
    volatile uint32_t *s2cr = gr0 + SMMU500_GR0_S2CR(static_cast<uint32_t>(route)) / 4u;
    uint32_t want = 0;
    (void)mq8b_s2cr_bypass(*s2cr, &want);
    write(s2cr, want);
    return *s2cr == want ? Dma::Switched : Dma::WriteIgnored;
}

const char *dma_text(Dma d) noexcept {
    switch (d) {
    case Dma::Bypass: return "bypasses apps_smmu";
    case Dma::Switched: return "S2CR switched to bypass";
    case Dma::Unmatched: return "unmatched streams fault (sCR0.USFCFG): DMA would fail";
    case Dma::Multiple: return "several stream-match groups take it: left alone";
    case Dma::Reserved: return "S2CR type reserved: left alone";
    case Dma::WriteIgnored: return "the S2CR write did not stick (hypervisor-owned?)";
    }
    return "?";
}

} // namespace ravyn::q8b_usb_host
