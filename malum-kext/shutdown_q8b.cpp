/* Halt/restart quiesce for the Q8B (see shutdown_q8b.hpp), the Pi 5's shutdown_pi5.cpp with the Q8B's masters.
 *
 * IOService::registerService() queues a service carrying an OSNumber under "IOPlatformHaltRestartAction" on the
 * halt/restart action list; IOPMrootDomain runs that list from the shutting-down thread (drivers alive,
 * filesystems synced) and calls the service's callPlatformFunction() with the action name and the type. Only that
 * vtable slot is overridden on a plain IOService; every other call is forwarded.
 *
 * Order: Ethernet, Wi-Fi, audio (the DSP only reads; bounded at 100 ms), the USB gadget and the USB host first (quick;
 * xHCI's halt is bounded at 16 ms), the NVMe last
 * (its notification can take seconds). */

#include "shutdown_q8b.hpp"
#include "eth_q8b.hpp"
#include "nvme_core.hpp"
#include "q8b_fan_kext.hpp"
#include "q8b_audio_kext.hpp"
#include "q8b_wifi_net.hpp"
#include "usbdev_q8b.hpp"
#include "quiesce_policy.hpp"
#include "vma2_kpi.hpp"
#include "xhci_rp1.hpp"

namespace malum::shutdown_q8b {

namespace {

using CallPlatformFunctionFn = IOReturn (*)(void *self, const OSObject *name, bool wait, void *p1, void *p2,
                                            void *p3, void *p4);

constexpr const char kHaltRestartActionKey[] = "IOPlatformHaltRestartAction";

CallPlatformFunctionFn g_base_call = nullptr;
bool g_quiesced = false;

bool name_is(const OSObject *sym, const char *want) noexcept {
    const char *s = sym ? kpi_OSString_getCStringNoCopy(sym) : nullptr;
    if (!s) return false;
    while (*s && *s == *want) {
        ++s;
        ++want;
    }
    return *s == *want;
}

IOReturn svc_callPlatformFunction(void *self, const OSObject *name, bool wait, void *p1, void *p2, void *p3,
                                  void *p4) noexcept {
    if (name_is(name, kHaltRestartActionKey)) {
        uint32_t type = 0u;
        if (quiesce::decode_halt_action(reinterpret_cast<uintptr_t>(p1), reinterpret_cast<uintptr_t>(p2), &type))
            quiesce_all(type == quiesce::kPeRestartCpu ? "restart" : "halt");
        return kIOReturnSuccess;
    }
    return g_base_call ? g_base_call(self, name, wait, p1, p2, p3, p4) : kIOReturnUnsupported;
}

} // namespace

void quiesce_all(const char *why) noexcept {
    if (__atomic_exchange_n(&g_quiesced, true, __ATOMIC_ACQ_REL)) return;
    const uint64_t t0 = now_usec();
    klog("[Q8B-QUIESCE] %s: stopping DMA masters before PSCI\n", why);
    q8b_fan_kext::release(); /* the PMIC keeps the duty across a restart */
    eth_q8b::quiesce();
    q8b_wifi_net::quiesce(); /* nothing without the driver */
    q8b_audio::quiesce();
    usbdev_q8b::quiesce();
    xhci::quiesce();
    const bool nvme_ok = nvme_core::shutdown_notify(0u);
    klog("[Q8B-QUIESCE] done in %u ms (nvme=%s)\n", static_cast<uint32_t>((now_usec() - t0) / 1000ULL),
         nvme_ok ? "shut down" : "absent or not confirmed");
}

bool register_quiesce() noexcept {
    uint32_t mode = 1u;
    (void)kpi_PE_parse_boot_argn("malum_quiesce", &mode, sizeof(mode));
    if (mode == 0u) {
        klog("[Q8B-QUIESCE] disabled by malum_quiesce=0\n");
        return false;
    }
    auto *provider = kpi_IOService_getResourceService();
    auto *svc = provider ? kpi_IOService_alloc(&kpi_gMetaClass_IOService) : nullptr;
    if (!svc) return false;
    if (!kpi_IOService_init(svc, nullptr)) {
        kpi_OSObject_release(reinterpret_cast<OSObject *>(svc));
        return false;
    }
    uint64_t *vptr = clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService);
    if (!vptr) {
        kpi_OSObject_release(reinterpret_cast<OSObject *>(svc));
        return false;
    }
    g_base_call = reinterpret_cast<CallPlatformFunctionFn>(vptr[kpi::kSlotCallPlatformFunction]);
    set_vslot(vptr, kpi::kSlotCallPlatformFunction, svc_callPlatformFunction);
    install_vptr(svc, vptr);
    kpi_IORegistryEntry_setName(svc, "MalumQ8BQuiesce", nullptr);
    OSObject *prio = kpi_OSNumber_withNumber(quiesce::kActionPriority, 32u); /* read by registerService() */
    const bool prio_ok = prio && kpi_IORegistryEntry_setPropObj(svc, kHaltRestartActionKey, prio);
    if (prio) kpi_OSObject_release(prio);
    if (!prio_ok || !kpi_IOService_attach(svc, provider)) {
        klog("[Q8B-QUIESCE] could not publish the halt/restart action\n");
        return false;
    }
    kpi_IOService_registerService(svc, 0u);
    klog("[Q8B-QUIESCE] halt/restart action registered (priority %u)\n", quiesce::kActionPriority);
    if (mode == 2u) quiesce_all("test (malum_quiesce=2)");
    return true;
}

} // namespace malum::shutdown_q8b
