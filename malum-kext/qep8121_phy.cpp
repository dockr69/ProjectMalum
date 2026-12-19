/* QEP8121 PHY (see qep8121_phy.hpp). Register values: IEEE 802.3 clauses 22/28/45 (Linux mii.h / mdio.h). */
#include "qep8121_phy.hpp"

namespace ravyn::tc956x {
namespace {

constexpr uint32_t BMCR = 0, BMSR = 1, PHYID1 = 2, PHYID2 = 3, ADVERTISE = 4, LPA = 5, CTRL1000 = 9, STAT1000 = 10;
constexpr int kMmdAn = 7, kMmdPma = 1;
constexpr uint32_t AN_10GBT_CTRL = 32, AN_10GBT_STAT = 33, SERDES_FIFO_CTRL = 0x9072;
constexpr uint16_t kBmcrAnEnable = 0x1000, kBmcrAnRestart = 0x0200;
constexpr uint16_t kBmsrLink = 0x0004, kBmsrAnComplete = 0x0020;
constexpr uint16_t kAdvSelector = 0x0001, kAdv10Full = 0x0040, kAdv100Half = 0x0080, kAdv100Full = 0x0100,
                   kAdv10Half = 0x0020, kAdvAbilities = 0x01e0;
constexpr uint16_t kAdv1000Full = 0x0200, kAdv1000Half = 0x0100, kLpa1000Full = 0x0800, kLpa1000Half = 0x0400;
constexpr uint16_t kAdv2500 = 0x0080, kLpa2500 = 0x0020, kFifoRstn = 1u << 11;

} // namespace

bool phy_probe(Mac &m, uint32_t addr, uint32_t *id_out) noexcept {
    const int hi = m.mdio_read(addr, -1, PHYID1), lo = m.mdio_read(addr, -1, PHYID2);
    const uint32_t id = hi < 0 || lo < 0 ? 0xffffffffu : uint32_t(hi) << 16 | uint32_t(lo);
    if (id_out) *id_out = id;
    return id == kQep8121Id;
}

bool phy_start_aneg(Mac &m, uint32_t addr) noexcept {
    const int adv = m.mdio_read(addr, -1, ADVERTISE), c1000 = m.mdio_read(addr, -1, CTRL1000),
              c2500 = m.mdio_read(addr, kMmdAn, AN_10GBT_CTRL), bmcr = m.mdio_read(addr, -1, BMCR);
    if (adv < 0 || c1000 < 0 || c2500 < 0 || bmcr < 0) return false;
    return m.mdio_write(addr, -1, ADVERTISE,
                        static_cast<uint16_t>((adv & ~kAdvAbilities) | kAdvSelector | kAdv10Full | kAdv100Full)) &&
           m.mdio_write(addr, -1, CTRL1000, static_cast<uint16_t>((c1000 & ~kAdv1000Half) | kAdv1000Full)) &&
           m.mdio_write(addr, kMmdAn, AN_10GBT_CTRL, static_cast<uint16_t>(c2500 | kAdv2500)) &&
           m.mdio_write(addr, -1, BMCR, static_cast<uint16_t>(bmcr | kBmcrAnEnable | kBmcrAnRestart));
}

Link phy_link(Mac &m, uint32_t addr) noexcept {
    m.mdio_read(addr, -1, BMSR); /* link status latches low: the second read is current */
    const int bmsr = m.mdio_read(addr, -1, BMSR);
    if (bmsr < 0 || !(bmsr & kBmsrLink) || !(bmsr & kBmsrAnComplete)) return Link{false, 0, false};
    const int c2500 = m.mdio_read(addr, kMmdAn, AN_10GBT_CTRL), s2500 = m.mdio_read(addr, kMmdAn, AN_10GBT_STAT);
    const int c1000 = m.mdio_read(addr, -1, CTRL1000), s1000 = m.mdio_read(addr, -1, STAT1000);
    const int adv = m.mdio_read(addr, -1, ADVERTISE), lpa = m.mdio_read(addr, -1, LPA);
    if (c2500 < 0 || s2500 < 0 || c1000 < 0 || s1000 < 0 || adv < 0 || lpa < 0) return Link{false, 0, false};
    if ((c2500 & kAdv2500) && (s2500 & kLpa2500)) return Link{true, 2500, true};
    if ((c1000 & kAdv1000Full) && (s1000 & kLpa1000Full)) return Link{true, 1000, true};
    if ((c1000 & kAdv1000Half) && (s1000 & kLpa1000Half)) return Link{true, 1000, false};
    const int common = adv & lpa;
    if (common & kAdv100Full) return Link{true, 100, true};
    if (common & kAdv100Half) return Link{true, 100, false};
    if (common & kAdv10Full) return Link{true, 10, true};
    if (common & kAdv10Half) return Link{true, 10, false};
    return Link{false, 0, false}; /* autonegotiation completed without a common mode */
}

bool phy_link_changed(Mac &m, uint32_t addr, bool up) noexcept {
    const int v = m.mdio_read(addr + 1, kMmdPma, SERDES_FIFO_CTRL);
    if (v < 0) return false;
    return m.mdio_write(addr + 1, kMmdPma, SERDES_FIFO_CTRL,
                        static_cast<uint16_t>(up ? v | kFifoRstn : v & ~kFifoRstn));
}

} // namespace ravyn::tc956x
