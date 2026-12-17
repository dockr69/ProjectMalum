/* Clean-room Raspberry Pi 5 (BCM2712) hardware bundle entry point for macOS 27.2.1 (vma2).
 *
 * Hooked at bsd_init's call to _IOFindBSDRoot:
 *   - No-op on non-Pi5 platforms (QEMU/virtual): requires explicit boot-arg `ravyn_pi5=1`.
 *   - On Raspberry Pi 5:
 *       1. VideoCore Property Mailbox (clocks, thermal watchdog, board rev)
 *       2. BCM2712 SDHCI v3.0 microSD block storage (`RavynPi5SDHCI` -> disk0/APFS)
 *       3. Broadcom VideoCore VII V3D 7.1.7 GPU + MMU + TFU/CSD self-tests +
 *          `RavynV3DAccelerator` / `IOAccelV3DUserClient`
 *   - Proceeds straight into _IOFindBSDRoot() so APFS mounts the root volume cleanly!
 */

#include "apple_usb.hpp"
#include "display_bcm2712.hpp"
#include "eth_rp1_macb.hpp"
#include "wifi_bcm43455.hpp"
#include "xhci_rp1.hpp"
#include "malum_v3d_service.hpp"
#include "nvme_bcm2712.hpp"
#include "pwrbtn_bcm2712.hpp"
#include "rtc_bcm2712.hpp"
#include "sdhci_bcm2712.hpp"
#include "status_bcm2712.hpp"
#include "v3d71_hw.hpp"
#include "vc_mailbox.hpp"
#include "led_bcm2712.hpp"
#include "vma2_kpi.hpp"

/* The platform device already exists at bsd_init. Replace only the public
 * OSString. The device tree and the platform UUID keep their original values. */
static void publish_board_serial() noexcept {
    char serial[17];
    if (!ravyn::mbox::get_board_serial(serial)) {
        ravyn::klog("[RAVYN-ID] board serial unavailable\n");
        return;
    }
    auto *match = kpi_IOService_serviceMatching("IOPlatformExpertDevice", nullptr);
    auto *dev = match ? kpi_IOService_copyMatchingService(match) : nullptr;
    if (match) kpi_OSObject_release(reinterpret_cast<ravyn::OSObject *>(match));
    const bool ok = dev && kpi_IORegistryEntry_setPropStr(dev, "IOPlatformSerialNumber", serial);
    if (dev) kpi_OSObject_release(reinterpret_cast<ravyn::OSObject *>(dev));
    ravyn::klog("[RAVYN-ID] Pi serial=%s IOPlatformSerialNumber=%s\n", serial, ok ? "published" : "failed");
}

extern "C" int ravyn_pi5_before_find_bsd_root(char *rootName, unsigned int rootNameSize,
                                              uint32_t *rootDev, uint32_t *flags) {
    static bool s_initialized = false;
    if (!s_initialized) {
        s_initialized = true;
        int is_pi5 = 0;
        if (kpi_PE_parse_boot_argn("ravyn_pi5", &is_pi5, sizeof(is_pi5)) && is_pi5 == 1) {
            ravyn::klog("[RAVYN-PI5] macOS 27.2.1 BCM2712 native driver suite starting...\n");
            ravyn::klog("[RAVYN-PI5] Stage 1: VideoCore Property Mailbox...\n");
            ravyn::status::Stages stages{};
            stages.mailbox = ravyn::mbox::init();
            if (stages.mailbox) publish_board_serial();
            ravyn::klog("[RAVYN-PI5] Stage 1b: DA9091 PMIC Hardware RTC (IORTC)...\n");
            stages.rtc = ravyn::rtc::register_rtc();
            ravyn::klog("[RAVYN-PI5] Stage 2: BCM2712 SDHCI microSD...\n");
            stages.sd = ravyn::sdhci::register_service();
            stages.led = ravyn::led::init();
            ravyn::klog("[RAVYN-PI5] Stage 2b: BCM2712 PCIe1 NVMe 1.4+...\n");
            stages.nvme = ravyn::nvme::register_nvme();
            ravyn::klog("[RAVYN-PI5] Stage 3: Broadcom VideoCore VII V3D 7.1.7...\n");
            stages.v3d = ravyn::v3d::init();
            if (stages.v3d) stages.accelerator = ravyn::v3d_svc::register_service();
            ravyn::klog("[RAVYN-PI5] Stage 4: BCM2712 HDMI Display (IOBootFramebuffer)...\n");
            stages.display = ravyn::display::register_display();

            ravyn::klog("[RAVYN-PI5] Stage 5: RP1 Cadence GEM Gigabit Ethernet (en0)...\n");
            stages.ethernet = ravyn::eth::register_ethernet();
            ravyn::klog("[RAVYN-PI5] Stage 5b: Pi 5 fan (RP1 PWM1)...\n");
            stages.fan = ravyn::fan::init();

            stages.apple_usb = ravyn::apple_usb::selected();
            if (stages.apple_usb) {
                ravyn::klog("[RAVYN-PI5] Stage 6: RP1 USB left to AppleUSBXHCIPCI (malum_usb=apple)\n");
            } else {
                ravyn::klog("[RAVYN-PI5] Stage 6: RP1 USB 3.0 xHCI Host & Native HID...\n");
                stages.usb = ravyn::xhci::register_usb();
            }

            ravyn::klog("[RAVYN-PI5] Stage 7: BCM2712 SDIO2 + CYW43455 Wi-Fi (en1)...\n");
            stages.wifi = ravyn::wifi::register_wifi();
            ravyn::klog("[RAVYN-PI5] Stage 8: Pi 5 power button (HID Consumer Power)...\n");
            stages.power_button = ravyn::pwrbtn::register_power_button();
            if (!ravyn::status::publish(stages)) ravyn::klog("[RAVYN-STATUS] publish failed\n");
            if (stages.sd || stages.nvme) {
                ravyn::udelay(300000u);
            }
            ravyn::klog("[RAVYN-PI5] BCM2712 hardware bring-up complete -> entering IOFindBSDRoot\n");
        }
    }
    return kpi_IOFindBSDRoot(rootName, rootNameSize, rootDev, flags);
}
