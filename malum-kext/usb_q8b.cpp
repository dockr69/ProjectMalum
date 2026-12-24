/* Q8B USB gadget on the board: the DWC3 that /chosen/malum-usb names (make_bundle.py --usb-gadget) runs in
 * device mode (dwc3_dev) under Apple's device stack (usbdev_q8b). The loader has already checked that the
 * controller's stream reaches memory untranslated (the dma flag); the controller is not DMA-coherent
 * (sc8280xp.dtsi has no dma-coherent on it), so every DMA buffer gets explicit cache maintenance. */

#include "usb_q8b.hpp"
#include "dwc3_dev.hpp"
#include "q8b_devtree.hpp"
#include "usbdev_q8b.hpp"
#include "vma2_kpi.hpp"

namespace malum::usb_q8b {

namespace {

constexpr uint64_t kCoreBytes = 0xcd00u, kQscratchBytes = 0x400u;
constexpr uint32_t kIOMemoryPhysicallyContiguous = 0x10u, kIODirectionBoth = 3u;

MmioRegion g_core, g_qs;
IOLock *g_lock = nullptr;

uint32_t core_rd(uint32_t off) noexcept {
    return g_core.rd32(off);
}
void core_wr(uint32_t off, uint32_t v) noexcept {
    g_core.wr32(off, v);
}
uint32_t qs_rd(uint32_t off) noexcept {
    return g_qs.rd32(off);
}
void qs_wr(uint32_t off, uint32_t v) noexcept {
    g_qs.wr32(off, v);
}
void sync(void *va, uint32_t len) noexcept {
    cpu_cache_clean_inv(va, len);
}
void lock() noexcept {
    kpi_IOLockLock(g_lock);
}
void unlock() noexcept {
    kpi_IOLockUnlock(g_lock);
}
void delay_us(uint32_t us) noexcept {
    kpi_IODelay(us);
}

/* Events are polled: no interrupt handler is registered for the controller's SPI. */
void poll_thread(void *) noexcept {
    for (;;) {
        const uint32_t dsts = core_rd(0xc70cu);
        if (dwc3::dev_poll())
            klog("[Q8B-USB] no host answers: controller restarted (DSTS 0x%x DCTL 0x%x PHYCFG 0x%x HS_PHY 0x%x)\n", dsts,
                 core_rd(0xc704u), core_rd(0xc200u), qs_rd(0x10u));
        kpi_IOSleep(1u);
    }
}

bool dma_area(dwc3::DmaArea &out) noexcept {
    IOBufferMemoryDescriptor *md = kpi_IOBufferMemoryDescriptor_withOptions(
        kIOMemoryPhysicallyContiguous | kIODirectionBoth, dwc3::kDmaBytes, 4096u);
    if (!md) return false;
    IOByteCount seg = 0u;
    out.va = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(md));
    out.pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(reinterpret_cast<IOMemoryDescriptor *>(md), 0u,
                                                              &seg, 0u);
    out.bytes = dwc3::kDmaBytes;
    return out.va && out.pa && seg >= dwc3::kDmaBytes; /* kept for the kernel's lifetime */
}

} // namespace

bool start_gadget() noexcept {
    uint64_t reg[4] = {};
    uint32_t sid = 0u, dma = 0u;
    if (!q8b_devtree::read_property("/chosen/malum-usb", "reg", reg, sizeof(reg))) return false; /* none */
    (void)q8b_devtree::read_property("/chosen/malum-usb", "sid", &sid, sizeof(sid));
    (void)q8b_devtree::read_property("/chosen/malum-usb", "dma", &dma, sizeof(dma));
    klog("[Q8B-USB] gadget DWC3 0x%llx qscratch 0x%llx SID 0x%x\n", reg[0], reg[2], sid);
    if (dma != 1u) {
        klog("[Q8B-USB] gadget off: the loader found no untranslated route for SID 0x%x\n", sid);
        return false;
    }
    if (reg[1] < kCoreBytes || reg[3] < kQscratchBytes || !g_core.map(reg[0], kCoreBytes) ||
        !g_qs.map(reg[2], kQscratchBytes)) {
        klog("[Q8B-USB] gadget registers could not be mapped\n");
        return false;
    }
    dwc3::Env env{{core_rd, core_wr}, {qs_rd, qs_wr}, {}, sync, lock, unlock, delay_us};
    g_lock = kpi_IOLockAlloc();
    if (!g_lock || !dma_area(env.dma)) {
        klog("[Q8B-USB] gadget DMA memory could not be allocated\n");
        return false;
    }
    klog("[Q8B-USB] GSNPSID 0x%x GCTL 0x%x DSTS 0x%x PHYCFG 0x%x HS_PHY 0x%x before init\n", core_rd(0xc120u),
         core_rd(0xc110u), core_rd(0xc70cu), core_rd(0xc200u), qs_rd(0x10u));
    if (!dwc3::dev_init(env)) {
        klog("[Q8B-USB] DWC3 device-mode init failed (soft reset or endpoint 0 command)\n");
        return false;
    }
    klog("[Q8B-USB] DWC3 in device mode, high speed\n");
    if (!usbdev_q8b::start(dwc3::dev_backend())) return false;
    (void)kpi_IOCreateThread(poll_thread, nullptr);
    return true;
}

} // namespace malum::usb_q8b
