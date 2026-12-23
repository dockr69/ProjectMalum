#pragma once
/* Asks the SC8280XP whether a PCIe BAR can be touched; see q8b_pcie_state.hpp. */
#include "q8b_devtree.hpp"
#include "q8b_pcie_state.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_pcie {

/* The loader's DeviceTree names the SoC (q8b_dt.py PROFILES); under QEMU there is nothing to check. */
inline bool on_board() noexcept {
    static constexpr char kSoc[] = "Qualcomm SC8280XP";
    char soc[sizeof(kSoc)] = {};
    if (!q8b_devtree::read_property("/product", "product-soc-name", soc, sizeof(soc))) return false;
    for (uint32_t i = 0; i < sizeof(kSoc); ++i)
        if (soc[i] != kSoc[i]) return false;
    return true;
}

/* False (with the reason in the log) if an access to `bar` could stop the SoC. Turns the root port's bus mastering
 * back on: the loader sees it on, but behind the Ethernet it was off once macOS ran (2026-12-23, command 0x0003), and
 * every DMA access of the MAC then ended in a bus error. */
inline bool reachable(const char *tag, uint64_t bar) noexcept {
    if (!on_board()) return true;
    const Controller *c = controller_of(bar);
    if (!c) {
        klog("%s BAR 0x%llx is in no PCIe window of the SC8280XP: not touched\n", tag, bar);
        return false;
    }
    MmioRegion gcc, root;
    if (!gcc.map(c->gcc, 0x100) || !root.map(c->ecam, 0x100)) {
        klog("%s cannot map the registers of %s\n", tag, c->name);
        return false;
    }
    const uint32_t gdscr = gcc.rd32(kGdscr), q2a = gcc.rd32(kSlaveQ2aCbcr), slave = gcc.rd32(kSlaveCbcr),
                   cfg = gcc.rd32(kCfgCbcr), aux = gcc.rd32(kAuxCbcr);
    klog("%s %s GDSCR 0x%08x, q2a 0x%08x, slave 0x%08x, cfg 0x%08x, aux 0x%08x\n", tag, c->name, gdscr, q2a, slave,
         cfg, aux);
    if (const uint32_t p = power_problems(gdscr, q2a, slave, cfg, aux)) {
        klog("%s %s is off after the firmware (problems 0x%x): not touched\n", tag, c->name, p);
        return false;
    }
    if (const uint32_t id = root.rd32(0); id != kRootPortId) {
        klog("%s %s root port reads 0x%08x: not touched\n", tag, c->name, id);
        return false;
    }
    const uint32_t status = root.rd32(kLinkStatus);
    klog("%s %s link status 0x%08x: %s\n", tag, c->name, status, link_up(status) ? "up" : "down, not touched");
    if (!link_up(status)) return false;
    const uint32_t before = root.rd32(kCommand);
    if (const uint32_t command = command_with_bus_master(before)) {
        root.wr32(kCommand, command);
        klog("%s %s root port did not master the bus: command 0x%08x -> 0x%08x\n", tag, c->name, before,
             root.rd32(kCommand));
    }
    return true;
}

} // namespace malum::q8b_pcie
