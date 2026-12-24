#pragma once
/* Is the PCIe controller behind a BAR on? The SC8280XP never answers an access to a controller without power or
 * clocks, or to a device whose link is down, and the whole SoC stops. So the NVMe and Ethernet drivers ask here
 * before their first BAR access. Facts: gcc-sc8280xp.c (GDSCR bit 31 PWR_ON, CBCR bit 31 CLK_OFF, the same
 * offsets for both controllers) and the board DTB (config space, windows). Free of kernel calls (host-tested);
 * q8b_pcie.hpp does the reads. */
#include <stdint.h>

namespace malum::q8b_pcie {

struct Controller {
    const char *name;
    uint64_t gcc;    /* its register block in GCC, physical */
    uint64_t ecam;   /* config space; the root port is at its start */
    uint64_t window; /* CPU addresses of its memory windows, 1 GiB from here */
};
inline constexpr uint64_t kWindowSize = 0x40000000;
inline constexpr Controller kControllers[] = {
    {"pcie2a (M.2)", 0x0019d000, 0x500000000, 0x500000000},
    {"pcie3a (Ethernet)", 0x001a0000, 0x480000000, 0x480000000},
    {"pcie4 (Wi-Fi)", 0x0016b000, 0x400000000, 0x400000000},
};
inline constexpr uint32_t kGdscr = 0x04, kSlaveQ2aCbcr = 0x10, kSlaveCbcr = 0x14, kCfgCbcr = 0x24, kAuxCbcr = 0x28;
inline constexpr uint32_t kRootPortId = 0x010e17cb;
inline constexpr uint32_t kLinkStatus = 0x80; /* DesignWare: PCIe capability at 0x70, link control/status at + 0x10 */

inline constexpr uint32_t kCommand = 0x04, kBusMaster = 1u << 2;

/* What to write to the root port's command register so that it passes its devices' DMA on, 0 if it does already.
 * The upper half is status, cleared by writing ones: it is written as zeros. */
constexpr uint32_t command_with_bus_master(uint32_t command) noexcept {
    return command & kBusMaster ? 0 : (command & 0xffffu) | kBusMaster;
}

/* What sits between the Ethernet root port and its MACs, in order: the QPS615 switch's upstream and downstream port,
 * then both functions. Fixed on the board (loader line "G10 path"); other addresses must not be probed, an access
 * nothing answers can stop the SoC. */
struct PathFunction {
    const char *name;
    uint32_t bus, dev, fn, id;
};
inline constexpr PathFunction kEthernetPath[] = {
    {"01:00.0", 1, 0, 0, 0x06231179},
    {"02:03.0", 2, 3, 0, 0x06231179},
    {"03:00.0", 3, 0, 0, 0x02201179},
    {"03:00.1", 3, 0, 1, 0x02201179},
};
constexpr uint64_t config_address(const Controller &c, const PathFunction &f) noexcept {
    return c.ecam + ((uint64_t(f.bus) << 20) | (f.dev << 15) | (f.fn << 12));
}

/* The MT7925 behind pcie4's root port (loader line "G10 PCI 0006:01:00.0"). */
inline constexpr PathFunction kWifi = {"01:00.0", 1, 0, 0, 0x792514c3};

/* The bus address a BAR must hold for the CPU address the loader handed over: pcie4's memory window is bus
 * 0x40000000 at CPU 0x410000000, its prefetchable window (from 0x420000000) is the same on both (board DTB). */
constexpr uint64_t pcie4_bus_address(uint64_t cpu) noexcept {
    return cpu >= 0x410000000 && cpu < 0x420000000 ? cpu - 0x410000000 + 0x40000000 : cpu;
}

/* nullptr for an address outside every window. */
constexpr const Controller *controller_of(uint64_t cpu) noexcept {
    for (const Controller &c : kControllers)
        if (cpu >= c.window && cpu - c.window < kWindowSize) return &c;
    return nullptr;
}

/* Bit 0: no power, 1..4: slave_q2a, slave, cfg, aux clock off. */
constexpr uint32_t power_problems(uint32_t gdscr, uint32_t q2a, uint32_t slave, uint32_t cfg, uint32_t aux) noexcept {
    return ((gdscr >> 31) ^ 1u) | (q2a >> 31) << 1 | (slave >> 31) << 2 | (cfg >> 31) << 3 | (aux >> 31) << 4;
}

constexpr bool link_up(uint32_t link_status) noexcept {
    return link_status != 0xffffffffu && (link_status >> 29 & 1u); /* data link layer active */
}

} // namespace malum::q8b_pcie
