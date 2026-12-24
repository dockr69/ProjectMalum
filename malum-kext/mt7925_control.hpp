#pragma once
/* What the user client asks of the link (malum_wifi_q8b_abi.h): every size and value checked here. The caller
 * holds the link's lock and has checked that the client is root. Host-tested (tests/mt7925_link_driver.cpp). */
#include "malum_wifi_q8b_abi.h"
#include "mt7925_link.hpp"

namespace malum::mt7925 {

inline constexpr uint32_t kEapolQueue = 4;
struct Control {
    Link *link;
    wlan::ScanTable *table;
    uint32_t generation;
    uint32_t head, count; /* EAPOL frames waiting for the helper; the oldest goes when a fifth comes */
    mwq_frame eapol[kEapolQueue];
};

void control_eapol(Control &c, const uint8_t *frame, uint32_t len) noexcept; /* the link's eapol callback */

enum class ControlResult : uint8_t { kOk, kBadArgument, kNotReady, kFailed };
ControlResult control(Control &c, uint32_t selector, const void *in, uint32_t in_size, void *out,
                      uint32_t out_size) noexcept;

} // namespace malum::mt7925
