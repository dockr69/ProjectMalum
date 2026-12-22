/* Q8B USB host in the kernel. On the board (boot-arg malum_usb_host=1 while this is unproven): the multiport
 * DWC3 at 0xa400000 after the preflight in q8b_usb_host.hpp (power on, stream 0x800 around apps_smmu). In the
 * QEMU test build (MALUM_XHCI_QEMU) the first qemu-xhci on the virt machine's high ECAM (qemu_xnu.py --usb-host
 * sets highmem-ecam=on) instead, to prove the host stack and Apple's HID side without the board. */
#include "usb_host_q8b.hpp"
#include "q8b_usb_host.hpp"
#include "vma2_kpi.hpp"
#include "xhci_rp1.hpp"

namespace malum::usb_host_q8b {

namespace {

using namespace malum::q8b_usb_host;

#ifdef MALUM_XHCI_QEMU
constexpr uint64_t kQemuEcam = 0x4010000000ull; /* hw/arm/virt.c VIRT_HIGH_PCIE_ECAM */
constexpr uint32_t kQemuXhciBar = 0x4000;       /* hw/usb/hcd-xhci-pci.c: one 16 KiB register BAR */

bool start_qemu() noexcept {
    MmioRegion ecam;
    if (!ecam.map(kQemuEcam, 32u * 0x8000u)) return false; /* bus 0, devices 0-31, function 0 */
    for (uint32_t dev = 0; dev < 32u; ++dev) {
        const uint32_t cfg = dev << 15;
        if (ecam.rd32(cfg) == 0xffffffffu || (ecam.rd32(cfg + 8u) >> 8) != 0x0c0330u) continue;
        const uint32_t lo = ecam.rd32(cfg + 0x10u);
        const uint64_t bar = (lo & ~0xfull) | ((lo & 0x6u) == 0x4u ? uint64_t(ecam.rd32(cfg + 0x14u)) << 32 : 0u);
        ecam.wr32(cfg + 4u, ecam.rd32(cfg + 4u) | 0x6u); /* memory space + bus master */
        klog("[Q8B-USBH] test build: qemu-xhci at 00:%02x.0, BAR0 0x%llx\n", dev, static_cast<unsigned long long>(bar));
        return bar != 0u && xhci::register_usb_at(bar, kQemuXhciBar);
    }
    klog("[Q8B-USBH] test build: no xHCI on the ECAM\n");
    return false;
}
#endif

[[maybe_unused]] bool start_board() noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_usb_host", &on, sizeof(on)) || on != 1) return false;
    MmioRegion gcc, smmu;
    if (!gcc.map(kGcc + kGccWindow, kGccWindowSize) || !smmu.map(kAppsSmmu, kAppsSmmuGr0Size)) {
        klog("[Q8B-USBH] mapping GCC or apps_smmu failed: no USB host\n");
        return false;
    }
    const uint32_t gdscr = gcc.rd32(kGdscr), master = gcc.rd32(kMasterCbcr), cfg = gcc.rd32(kCfgNocCbcr),
                   aggre = gcc.rd32(kAggreCbcr);
    klog("[Q8B-USBH] usb30_mp GDSCR 0x%08x, master 0x%08x, cfg_noc 0x%08x, aggre 0x%08x\n", gdscr, master, cfg, aggre);
    const uint32_t p = power_problems(gdscr, master, cfg, aggre);
    if (p != 0u) {
        klog("[Q8B-USBH] controller not powered/clocked by the firmware (mask 0x%x): left alone, no USB host\n", p);
        return false;
    }
    int32_t idx = -1;
    const Dma d = bypass_stream(reinterpret_cast<volatile uint32_t *>(smmu.raw()), kSid, &idx);
    klog("[Q8B-USBH] stream 0x%x: %s (group %d)\n", uint32_t(kSid), dma_text(d), idx);
    if (d != Dma::Bypass && d != Dma::Switched) return false;
    return xhci::register_usb_at(kXhci, kXhciSize);
}

} // namespace

bool start() noexcept {
#ifdef MALUM_XHCI_QEMU
    return start_qemu();
#else
    return start_board();
#endif
}

} // namespace malum::usb_host_q8b
