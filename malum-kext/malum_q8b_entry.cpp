/* Radxa Dragon Q8B (SC8280XP) driver entry for macOS 27.2.1 (vma2), hooked at bsd_init's call to
 * _IOFindBSDRoot like the Pi 5 suite. It does nothing unless the bundle sets boot-arg malum_q8b=1
 * (malum-xlate/q8b/make_bundle.py --kext), then always proceeds into _IOFindBSDRoot.
 */

#include "bt_port_q8b.hpp"
#include "display_q8b.hpp"
#include "eth_q8b.hpp"
#include "eth_tc956x.hpp"
#include "gpu_a690_spike.hpp"
#include "mt7925_bt_usb.hpp"
#ifdef MALUM_ETH_CROSSOVER
#include "eth_crossover.hpp"
#endif
#include "nvme_q8b.hpp"
#include "q8b_adsp_probe.hpp"
#include "q8b_audio_kext.hpp"
#include "q8b_cpu_accel.hpp"
#include "shutdown_q8b.hpp"
#include "q8b_disp_probe.hpp"
#include "q8b_thermal_kext.hpp"
#include "q8b_wifi.hpp"
#include "q8b_wifi_probe.hpp"
#include "rt_quantum.hpp"
#include "usb_host_q8b.hpp"
#include "usb_storage_rp1.hpp"
#include "usb_q8b.hpp"
#include "usbdev_q8b.hpp"
#include "vma2_kpi.hpp"
#ifdef MALUM_USB_LOOPBACK
#include "usb_loopback.hpp"
#endif

extern "C" uint32_t kpi_max_rt_quantum; /* XNU's max_rt_quantum: written once at boot, read by thread_policy_set only */

namespace {

void raise_rt_limit() noexcept {
    uint64_t hz = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    const uint32_t now = __atomic_load_n(&kpi_max_rt_quantum, __ATOMIC_RELAXED);
    const uint32_t want = malum::rt_quantum::limit(now, hz);
    if (want != now) __atomic_store_n(&kpi_max_rt_quantum, want, __ATOMIC_RELAXED);
    malum::klog("[MALUM-Q8B] real-time limit %u -> %u ticks at %u Hz\n", now, want, static_cast<uint32_t>(hz));
}

} // namespace

extern "C" int malum_q8b_before_find_bsd_root(char *rootName, unsigned int rootNameSize, uint32_t *rootDev,
                                              uint32_t *flags) {
    static bool s_initialized = false;
    if (!s_initialized) {
        s_initialized = true;
        int is_q8b = 0;
        if (kpi_PE_parse_boot_argn("malum_q8b", &is_q8b, sizeof(is_q8b)) && is_q8b == 1) {
            malum::klog("[MALUM-Q8B] SC8280XP driver suite starting\n");
            /* The thermal guard first: the board may run passively cooled, and nothing else in the suite watches heat */
            const bool thermal = malum::q8b_thermal_kext::start();
            raise_rt_limit(); /* before userland: CoreAudio needs it for buffers above 50 ms */
            malum::q8b_adsp_probe::run_if_requested(); /* silent without malum_adsp_probe=1 */
            /* Every OSMetaClass first, so a failure shows before any stage has registered a service */
            const bool classes = malum::nvme_q8b::register_classes() &&
                                 malum::display_q8b::register_classes() &&
                                 malum::usbdev_q8b::register_classes() &&
                                 malum::eth_q8b::register_classes() &&
                                 malum::bt::q8b::register_port(); /* nothing without malum_bt=1 */
            malum::klog("[MALUM-Q8B] OSMetaClasses registered (ok=%u)\n", classes ? 1u : 0u);
            malum::klog("[MALUM-Q8B] Stage 3a: GOP framebuffer display...\n");
            const bool display = malum::display_q8b::register_display();
            malum::q8b_disp_probe::run_if_requested(display); /* silent without malum_disp_probe=1 */
            (void)malum::q8b_cpu_accel::start_if_requested(display); /* silent without malum_ws_cpu=1 */
            malum::klog("[MALUM-Q8B] Stage 2: NVMe on the BAR0 UEFI enumerated...\n");
            const bool nvme = malum::nvme_q8b::register_nvme();
            /* Ethernet after NVMe: the port addresses derive from the NVMe serial; bring-up runs on its own thread */
            malum::eth::EthHw eth_hw{};
#ifdef MALUM_ETH_CROSSOVER
            const bool eth = malum::eth_crossover::backend(eth_hw) && malum::eth_q8b::start(eth_hw);
#else
            const bool eth = malum::eth_tc956x::backend(eth_hw) && malum::eth_q8b::start(eth_hw);
#endif
#ifdef MALUM_USB_LOOPBACK
            malum::klog("[MALUM-Q8B] Stage U: USB gadget on the QEMU loopback host (test build)...\n");
            const bool usb = malum::usbdev_q8b::start(malum::usb_loopback::backend());
#else
            const bool usb = malum::usb_q8b::start_gadget(); /* silent without /chosen/malum-usb */
#endif
            /* USB host on the multiport DWC3 (USB-A ports): board only with malum_usb_host=1 for now */
            malum::bt_usb::prepare(); /* before the host: the chip may enumerate at once */
            const bool usb_host = malum::usb_host_q8b::start();
            /* Bluetooth, only over a running USB host: without one there is no port and nothing is hidden from
             * bluetoothd. Early, so that the port and the answer to bluetoothd are there before userland. */
            if (usb_host) malum::bt_usb::start();
            (void)malum::q8b_audio::start_if_requested(display); /* silent without malum_q8b_audio=1 */
            /* NVMe write cache and xHCI DMA stopped before PSCI off/reset (halt/restart action) */
            (void)malum::shutdown_q8b::register_quiesce();
            malum::q8b_wifi_probe::run_if_requested(); /* silent without malum_wifi_probe=1..8 */
            malum::q8b_wifi::start_if_requested();      /* silent without malum_q8b_wifi=1 */
            /* Board-only GPU spike after display, NVMe, Ethernet and USB; silent without malum_gpu_spike=N */
            (void)malum::gpu_a690_spike::run_if_requested();
            malum::klog(
                "[MALUM-Q8B] bring-up complete (thermal=%u display=%u nvme=%u usb=%u usb_host=%u eth=%u) -> entering "
                "IOFindBSDRoot\n",
                thermal ? 1u : 0u, display ? 1u : 0u, nvme ? 1u : 0u, usb ? 1u : 0u, usb_host ? 1u : 0u, eth ? 1u : 0u);
        }
    }
    const int status = kpi_IOFindBSDRoot(rootName, rootNameSize, rootDev, flags);
    malum::usb_stor::root_device_resolved(); /* deferred USB disks may publish now (boot_device_q8b.cpp) */
    return status;
}
