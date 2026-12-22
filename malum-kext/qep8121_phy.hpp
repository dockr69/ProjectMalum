#pragma once
/* Qualcomm QEP8121 (QCA8081-compatible, ID 0x004dd101) behind a TC956x eMAC's MDIO. Speed and duplex come from
 * the IEEE 802.3 resolution of our advertisement against the link partner's (clause 22 registers 4/5/9/10,
 * clause 45 MMD 7 registers 32/33 for 2.5G), not from the vendor status register. The QCA808x tuning writes
 * Linux does in config_init (fast retrain, 802.3az AFE, ADC threshold) are not done: open until the board. */

#include "tc956x_mac.hpp"

namespace malum::tc956x {

inline constexpr uint32_t kPhyAddr = 0x1c, kQep8121Id = 0x004dd101;

struct Link {
    bool up;
    uint32_t mbps;
    bool full_duplex;
};

/* True only for the QEP8121; *id_out gets what the PHY reported (0xffffffff when MDIO failed). */
bool phy_probe(Mac &m, uint32_t addr, uint32_t *id_out) noexcept;
/* Advertises 2500/1000/100/10 full duplex and restarts autonegotiation. */
bool phy_start_aneg(Mac &m, uint32_t addr) noexcept;
Link phy_link(Mac &m, uint32_t addr) noexcept;
/* On each link change, as Linux qca808x_link_change_notify: the SerDes FIFO (MMD 1 0x9072 bit 11 at addr + 1)
 * is released on link up and held on link down. */
bool phy_link_changed(Mac &m, uint32_t addr, bool up) noexcept;

} // namespace malum::tc956x
