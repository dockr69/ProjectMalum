/* Clean-room BCM2712 PCIe1 x1 Root Complex binding for the NVMe core (`RavynPi5NVMe`).
 *
 * Implements native PCIe1 link/ECAM bring-up and the proven BCM2712 RC_BAR4+UBUS inbound DMA window, then
 * hands BAR0 to nvme_core with the BCM2712 DMA translation and explicit ARM64 cache maintenance.
 */

#include "nvme_bcm2712.hpp"
#include "malum_platform.hpp"
#include "nvme_core.hpp"
#include "pcie_bcm2712.hpp"
#include "led_bcm2712.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::nvme {

namespace {

inline constexpr uint32_t kPcieStatusPhylinkup = (1u << 4);
inline constexpr uint32_t kPcieStatusDlActive = (1u << 5);
inline constexpr uint32_t kPcieCapLinkStatusOff = 0xBCu;

} // namespace

bool register_nvme() noexcept {
    if (nvme_core::is_online()) return true;

    MmioRegion rc{};
    if (!rc.map(platform::kPcie1RcBase, 0x10000u)) return false;

    const uint32_t pcie_st = rc.rd32(platform::kPcieMiscPcieStatus);
    if ((pcie_st & (kPcieStatusPhylinkup | kPcieStatusDlActive)) !=
        (kPcieStatusPhylinkup | kPcieStatusDlActive)) {
        uint32_t gen = 2u; /* bcm2712.dtsi max-link-speed */
        kpi_PE_parse_boot_argn("pi5_pcie_gen", &gen, sizeof(gen));
        if (gen < 1u || gen > 3u) gen = 2u;
        klog("[PI5-NVME] PCIe1 link down (status=0x%08x); bringing up RC at Gen%u\n", pcie_st, gen);
        if (!pcie::bring_up_pcie1(rc, static_cast<uint8_t>(gen))) {
            klog("[PI5-NVME] PCIe1 bring-up failed (no NVMe SSD attached?)\n");
            return false;
        }
    }

    const uint32_t lnksta = rc.rd32(kPcieCapLinkStatusOff) >> 16;
    const uint8_t link_gen = static_cast<uint8_t>(lnksta & 0xFu);
    const uint8_t link_width = static_cast<uint8_t>((lnksta >> 4) & 0x3Fu);

    /* Program proven BCM2712 64 GiB hole-free inbound DMA (RC_BAR4=0x15 + UBUS_BAR4_REMAP) */
    platform::configure_bcm2712_inbound_dma(rc);

    const uint32_t id = pcie::ep_rd32(rc, 0x00u);
    const uint32_t cls = pcie::ep_rd32(rc, 0x08u);
    if (id == 0xFFFFFFFFu || id == 0u || ((cls >> 8) & 0xFFFFFFu) != 0x010802u) {
        klog("[PI5-NVME] PCIe1 Gen%u x%u endpoint id=0x%08x class=0x%06x is not NVMe\n", link_gen, link_width,
             id, (cls >> 8) & 0xFFFFFFu);
        return false;
    }

    const uint32_t cmd_reg = pcie::ep_rd32(rc, 0x04u);
    pcie::ep_wr32(rc, 0x04u, (cmd_reg & 0xFFFFu) | 0x0006u);

    const uint32_t bar0_lo = pcie::ep_rd32(rc, 0x10u) & ~0xFu;
    const uint32_t bar0_hi = pcie::ep_rd32(rc, 0x14u);
    uint64_t bar0_pa = (static_cast<uint64_t>(bar0_hi) << 32) | bar0_lo;
    if (bar0_pa < platform::kPcie1MemBase) bar0_pa = platform::kPcie1MemBase | (bar0_pa & 0xFFFFFFFu);

    nvme_core::Hw hw{};
    if (!hw.bar0.map(bar0_pa, 0x10000u)) {
        klog("[PI5-NVME] Failed to map BAR0 @ 0x%llx\n", bar0_pa);
        return false;
    }
    hw.to_dma = platform::phys_to_bcm2712_dma;
    hw.cache_maintenance = true;
    hw.tag = "[PI5-NVME]";
    hw.activity = led::activity;
    klog("[PI5-NVME] PCIe1 Gen%u x%u\n", link_gen, link_width);
    const nvme_core::Identity ident{link_gen, link_width, static_cast<uint16_t>(id & 0xFFFFu),
                                    static_cast<uint16_t>(id >> 16)};
    if (!nvme_core::start(hw, ident)) return false;
    return nvme_core::register_block_device(
        {"RavynPi5NVMeController", "RavynPi5NVMe", "BCM2712 NVMe", "BCM2712 PCIe1 NVMe"});
}

} // namespace ravyn::nvme
