#pragma once
/* Read-only register window dumps for board evidence (free of kernel calls, host-testable).
 *
 * The display probe (boot-arg malum_disp_probe=1, only while UEFI's GOP scans out) logs what the firmware left
 * in the DP2 path, so a mode change can be planned from facts (research R5.9): the DP2 controller's ahb, aux,
 * link and p0 regions (sc8280xp.dtsi displayport-controller@ae9a000), the DPU's INTF_6 (MDP 0xae01000 +
 * 0x3a000, len 0x280, dpu_8_0_sc8280xp.h: INTF_DP, MSM_DP_CONTROLLER_2) and the MDP top. Words are decoded on
 * the host; nothing is written. Reading an unclocked block can stall the bus, hence the gate.
 */
#include <stdint.h>

namespace ravyn::q8b_regdump {

struct Window {
    const char *name;
    uint64_t phys;
    uint32_t size;
};
inline constexpr Window kDisplay[] = {
    {"dp2.ahb", 0x0ae9a000, 0x200}, {"dp2.aux", 0x0ae9a200, 0x200}, {"dp2.link", 0x0ae9a400, 0x600},
    {"dp2.p0", 0x0ae9b000, 0x400},  {"mdp.top", 0x0ae01000, 0x400}, {"mdp.intf6", 0x0ae3b000, 0x280},
};
inline constexpr uint32_t kNumDisplay = sizeof(kDisplay) / sizeof(kDisplay[0]);

struct Bus {
    void *ctx;
    uint32_t (*rd)(void *ctx, uint32_t window, uint32_t off);
    /* one row: window name, offset, four words */
    void (*row)(const char *name, uint32_t off, const uint32_t w[4]);
};

/* Logs every 16-byte row of each window that holds a non-zero word; returns the rows logged. */
uint32_t dump(const Bus &b, const Window *wins, uint32_t n) noexcept;

} // namespace ravyn::q8b_regdump
