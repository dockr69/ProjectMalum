#pragma once
/* Q8B USB host on the multiport DWC3 (usb@a400000, dr_mode "host" in the board DTS: the USB-A ports and the
 * hub behind them), free of kernel calls (host-testable). Before the xHCI driver (xhci_rp1.cpp, MALUM_Q8B)
 * touches the controller:
 *  - power: UEFI drove these ports, so it should leave them powered; an unclocked block can stall the bus, so
 *    the GDSC (gcc-sc8280xp.c usb30_mp_gdsc, GDSCR 0xab004 bit 31 PWR_ON) and the branches the controller needs
 *    (usb30_mp_master 0xab010, cfg_noc_usb3_mp_axi 0xab088, aggre_usb3_mp_axi 0xab084: CBCR bit 31 CLK_OFF)
 *    must be on, else nothing is touched;
 *  - DMA: its stream (iommus <&apps_smmu 0x800 0>) must bypass apps_smmu; a translating or faulting group's S2CR
 *    becomes bypass, the same rule the EL2 stub applies to the gadget (malum-xlate/q8b/q8b_smmu500.h).
 */
#include <stdint.h>

namespace ravyn::q8b_usb_host {

inline constexpr uint64_t kGcc = 0x00100000, kGccWindow = 0xab000, kGccWindowSize = 0x100;
inline constexpr uint32_t kGdscr = 0x04, kMasterCbcr = 0x10, kAggreCbcr = 0x84, kCfgNocCbcr = 0x88; /* - 0xab000 */
inline constexpr uint64_t kXhci = 0x0a400000;
inline constexpr uint32_t kXhciSize = 0xd950;
inline constexpr uint64_t kAppsSmmu = 0x15000000;
inline constexpr uint32_t kAppsSmmuGr0Size = 0x1000;
inline constexpr uint16_t kSid = 0x800;

/* Which of the four words keeps the controller off (0: all on); bit 0 GDSC, 1 master, 2 cfg_noc, 3 aggre. */
uint32_t power_problems(uint32_t gdscr, uint32_t master, uint32_t cfg_noc, uint32_t aggre) noexcept;

enum class Dma { Bypass, Switched, Unmatched, Multiple, Reserved, WriteIgnored };
/* Routes `sid` around apps_smmu (GR0 page at `gr0`); *index is the SMR group it touched (or -1). `write` stores
 * the new S2CR (the default writes it; tests pass one that a hypervisor-owned SMMU would be like). */
using S2crWrite = void (*)(volatile uint32_t *reg, uint32_t value);
void write_s2cr(volatile uint32_t *reg, uint32_t value) noexcept;
Dma bypass_stream(volatile uint32_t *gr0, uint16_t sid, int32_t *index, S2crWrite write = write_s2cr) noexcept;
const char *dma_text(Dma d) noexcept;

} // namespace ravyn::q8b_usb_host
