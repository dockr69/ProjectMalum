/* MalumQ8BEthernet: an IOEthernetController per TC956x eMAC, over the port logic of eth_port.cpp. Built the
 * way usbdev_q8b.cpp builds its controller: IOEthernetController's vtable copied, our functions in the slots
 * AppleVirtIONetwork overrides (kSlotEthCtl*). Output uses the family's pull model (outputStart, private SPI
 * per IONetworkingFamily's sources): configureOutputPullModel in configureInterface, dequeue only what the
 * TX ring takes, kIOReturnNoResources on a full ring and signalOutputThread once completions free it. One
 * thread polls both ports every millisecond (no MSI yet); link changes go to setLinkStatus on the
 * controller's work loop. Media and flag values: macOS SDK net/if_media.h and IONetworkMedium.h. */

#include "eth_q8b.hpp"
#include "eth_port.hpp"
#include "kheap.hpp"
#ifdef MALUM_ETH_CROSSOVER
#include "eth_crossover.hpp"
#endif
#include "vma2_kpi.hpp"

namespace malum::eth_q8b {

namespace {

constexpr uint32_t kInstanceSize = 0x200u; /* IOEthernetController is 0x118 (its MetaClass constructor) */
constexpr uint32_t kPortField = 0x1f8u;    /* ours: past the base object */
constexpr IOReturn kIOReturnNoResources = static_cast<IOReturn>(0xe00002beU);
constexpr uint32_t kInputOptionQueuePacket = 0x1u, kMbufDontWait = 1u;
constexpr uint32_t kIfmEther = 0x20u, kIfmFdx = 0x00100000u, kIfmHdx = 0x00200000u;
constexpr uint32_t kLinkValid = 0x1u, kLinkActive = 0x2u;

struct MediumDef {
    uint32_t subtype, mbps;
    bool full;
};
constexpr MediumDef kMedia[] = {{0u, 0u, true},       {3u, 10u, false},    {3u, 10u, true},
                                {6u, 100u, false},    {6u, 100u, true},    {16u, 1000u, false},
                                {16u, 1000u, true},   {22u, 2500u, true}}; /* auto, 10/100/1000 HD+FD, 2500 FD */
constexpr uint32_t kMediaCount = sizeof(kMedia) / sizeof(kMedia[0]);

struct PortState {
    void *self;
    void *iface;
    IOLock *lock;
    bool promisc, mc_mode;
    uint32_t mc_count;
};

CustomMetaClass g_meta{};
uint64_t *g_vptr = nullptr;
eth::EthHw g_hw{};
eth::Port *g_port = nullptr; /* both ports on the heap: kheap.hpp */
uint32_t g_live = 0u;        /* ports with a controller (bit per port) */
bool g_quiesced = false;     /* shutdown_q8b: polling stops, the ports are stopped */
PortState g_ps[2]{};
void *g_media[kMediaCount]{};
bool g_started = false;

template <typename Ret, typename... Args> Ret vcall(void *obj, uint32_t slot, Args... args) noexcept {
    auto *vt = *reinterpret_cast<uint64_t **>(obj);
    using Fn = Ret (*)(void *, Args...);
    return reinterpret_cast<Fn>(vt[slot])(obj, args...);
}
template <typename Fn> Fn base_slot(uint32_t slot) noexcept {
    return reinterpret_cast<Fn>(kpi_vtable_IOEthernetController[2u + slot]);
}
uint32_t port_of(const void *self) noexcept {
    return *reinterpret_cast<const uint32_t *>(static_cast<const uint8_t *>(self) + kPortField) & 1u;
}
void release(void *o) noexcept {
    if (o) kpi_OSObject_release(static_cast<const OSObject *>(o));
}

/* ---- the family side of a port ---- */

IOReturn gated_link(OSObject *self, void *status, void *medium, void *speed, void *) noexcept {
    kpi_IONetworkController_setLinkStatus(self, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(status)),
                                          medium, reinterpret_cast<uint64_t>(speed), nullptr);
    return kIOReturnSuccess;
}

void f_set_link(void *, uint32_t port, const eth::Link &l) noexcept {
    void *self = g_ps[port].self;
    void *wl = self ? vcall<void *>(self, kpi::kSlotGetWorkLoop) : nullptr;
    if (!wl) return;
    void *medium = nullptr;
    for (uint32_t i = 1; l.up && i < kMediaCount; ++i)
        if (kMedia[i].mbps == l.mbps && kMedia[i].full == l.full_duplex) medium = g_media[i];
    const uint32_t status = l.up ? kLinkValid | kLinkActive : kLinkValid;
    const uint64_t bps = l.up ? uint64_t(l.mbps) * 1000000u : 0u;
    kpi_IOWorkLoop_runAction(wl, gated_link, static_cast<OSObject *>(self),
                             reinterpret_cast<void *>(static_cast<uintptr_t>(status)), medium,
                             reinterpret_cast<void *>(bps), nullptr);
}

void *f_dequeue(void *, uint32_t port) noexcept {
    mbuf_t head = nullptr;
    uint32_t count = 0u;
    void *iface = g_ps[port].iface;
    if (!iface || kpi_IONetworkInterface_dequeueOutputPackets(iface, 1u, &head, nullptr, &count, nullptr) !=
                      kIOReturnSuccess)
        return nullptr;
    return head;
}

uint32_t f_copy(void *, void *pkt, uint8_t *buf, uint32_t cap) noexcept {
    const size_t len = kpi_mbuf_pkthdr_len(static_cast<mbuf_t>(pkt));
    if (len > cap) return static_cast<uint32_t>(len > 0xffffffffu ? 0xffffffffu : len);
    if (kpi_mbuf_copydata(static_cast<mbuf_t>(pkt), 0u, len, buf) != 0) return 0u;
    return static_cast<uint32_t>(len);
}

void f_free(void *, void *pkt) noexcept {
    kpi_mbuf_freem(static_cast<mbuf_t>(pkt));
}

bool f_input(void *, uint32_t port, const uint8_t *frame, uint32_t len) noexcept {
    void *iface = g_ps[port].iface;
    mbuf_t m = nullptr;
    unsigned int chunks = 1u; /* one buffer: a frame of at most 1518 bytes fits a cluster */
    if (!iface || kpi_mbuf_allocpacket(kMbufDontWait, len, &chunks, &m) != 0 || !m) return false;
    auto *d = static_cast<uint8_t *>(kpi_mbuf_data(m));
    for (uint32_t i = 0; i < len; ++i) d[i] = frame[i];
    kpi_mbuf_setlen(m, len);
    kpi_mbuf_pkthdr_setlen(m, len);
    kpi_IONetworkInterface_inputPacket(iface, m, len, kInputOptionQueuePacket, nullptr);
    return true;
}

void f_flush(void *, uint32_t port) noexcept {
    if (g_ps[port].iface) kpi_IONetworkInterface_flushInputQueue(g_ps[port].iface);
}
void f_signal(void *, uint32_t port) noexcept {
    if (g_ps[port].iface) kpi_IONetworkInterface_signalOutputThread(g_ps[port].iface, 0u);
}
void f_lock(void *, uint32_t port) noexcept {
    kpi_IOLockLock(g_ps[port].lock);
}
void f_unlock(void *, uint32_t port) noexcept {
    kpi_IOLockUnlock(g_ps[port].lock);
}
void f_log(const char *fmt, uint32_t a, uint32_t b) noexcept {
    klog(fmt, a, b);
}
/* The pull model leaves Opkts/Obytes/Oerrors to the driver (QEMU showed Opkts 0 while frames went out). */
void f_count_tx(void *, uint32_t port, uint32_t packets, uint32_t bytes, uint32_t errors) noexcept {
    malum::ifnet_t ifp = g_ps[port].iface ? kpi_IONetworkInterface_getIfnet(g_ps[port].iface) : nullptr;
    if (ifp) kpi_ifnet_stat_increment_out(ifp, packets, bytes, errors);
}

const eth::Family kFamily{nullptr, f_set_link, f_dequeue, f_copy,   f_free, f_input,   f_flush,
                          f_signal, f_lock,    f_unlock,  f_log,    f_count_tx};

/* ---- controller hooks ---- */

const OSMetaClass *h_getMetaClass(const void *) noexcept {
    return g_meta.as_meta();
}
void h_dtor(void *) noexcept {}

bool publish_media(void *self) noexcept {
    OSObject *dict = kpi_OSDictionary_withCapacity(kMediaCount);
    if (!dict) return false;
    bool ok = true;
    for (uint32_t i = 0; i < kMediaCount; ++i) {
        if (!g_media[i]) {
            const MediumDef &m = kMedia[i];
            const uint32_t type = kIfmEther | m.subtype | (m.mbps ? (m.full ? kIfmFdx : kIfmHdx) : 0u);
            g_media[i] = kpi_IONetworkMedium_medium(type, uint64_t(m.mbps) * 1000000u, 0u, i, nullptr);
        }
        ok = ok && g_media[i] &&
             kpi_IONetworkMedium_addMedium(reinterpret_cast<malum::OSDictionary *>(dict),
                                           static_cast<const malum::IONetworkMedium *>(g_media[i]));
    }
    ok = ok && kpi_IONetworkController_publishMediumDictionary(self, reinterpret_cast<malum::OSDictionary *>(dict));
    release(dict);
    return ok;
}

bool h_start(void *self, IOService *provider) noexcept {
    const uint32_t port = port_of(self);
    using StartFn = bool (*)(void *, IOService *);
    if (!base_slot<StartFn>(kpi::kSlotEthCtlStart)(self, provider)) {
        klog("[Q8B-ETH] eMAC%u IOEthernetController::start failed\n", port);
        return false;
    }
    if (!publish_media(self)) {
        klog("[Q8B-ETH] eMAC%u medium dictionary not published\n", port);
        return false;
    }
    kpi_IONetworkController_setLinkStatus(self, kLinkValid, nullptr, 0u, nullptr);
    void *iface = nullptr;
    if (!kpi_IONetworkController_attachInterface(self, &iface, true) || !iface) {
        klog("[Q8B-ETH] eMAC%u network interface not attached\n", port);
        return false;
    }
    g_ps[port].iface = iface;
    return true;
}

bool h_configure_interface(void *self, void *iface) noexcept {
    using Fn = bool (*)(void *, void *);
    if (!base_slot<Fn>(kpi::kSlotEthCtlConfigureInterface)(self, iface)) return false;
    /* before the interface attaches to the data link layer, which freezes its configuration */
    return kpi_IONetworkInterface_configureOutputPullModel(iface, 64u, 0u, 0u, 0u, 0u) == kIOReturnSuccess;
}

IOReturn h_output_start(void *self, void *, IOOptionBits) noexcept {
    return g_port[port_of(self)].output() == eth::kOutputDone ? kIOReturnSuccess : kIOReturnNoResources;
}

/* The port runs since bring-up; enable/disable only gate the family's output thread. In the pull model
 * (configureOutputPullModel) that thread starts stopped, and DLIL never reaches outputStart until the
 * driver starts it: before this, ifconfig up plus ping sent no frame at all (QEMU, 2026-12-20). */
IOReturn h_enable(void *, void *iface) noexcept {
    if (!iface) return kIOReturnSuccess; /* the kernel debugger client: no output thread */
    return kpi_IONetworkInterface_startOutputThread(iface, 0u);
}
IOReturn h_disable(void *, void *iface) noexcept {
    if (!iface) return kIOReturnSuccess;
    return kpi_IONetworkInterface_stopOutputThread(iface, 0u);
}

IOReturn h_get_hw_address(void *self, uint8_t *addr) noexcept {
    const uint8_t *mac = g_port[port_of(self)].mac();
    for (int i = 0; i < 6; ++i) addr[i] = mac[i];
    return kIOReturnSuccess;
}

void apply_filter(uint32_t port) noexcept {
    const PortState &s = g_ps[port];
    g_port[port].set_filter(s.promisc, s.mc_mode, s.mc_count); /* no hash filter: multicast passes as a whole */
}
IOReturn h_set_promisc(void *self, bool on) noexcept {
    g_ps[port_of(self)].promisc = on;
    apply_filter(port_of(self));
    return kIOReturnSuccess;
}
IOReturn h_set_mc_mode(void *self, bool on) noexcept {
    g_ps[port_of(self)].mc_mode = on;
    apply_filter(port_of(self));
    return kIOReturnSuccess;
}
IOReturn h_set_mc_list(void *self, const void *, uint32_t count) noexcept {
    g_ps[port_of(self)].mc_count = count;
    apply_filter(port_of(self));
    return kIOReturnSuccess;
}

const OSObject *h_vendor(const void *) noexcept {
    return kpi_OSString_withCString("Toshiba");
}
const OSObject *h_model(const void *self) noexcept {
    return kpi_OSString_withCString(port_of(self) ? "TC956x eMAC1" : "TC956x eMAC0");
}

void install_hooks() noexcept {
    set_vslot(g_vptr, kpi::kSlotDtorD1, h_dtor);
    set_vslot(g_vptr, kpi::kSlotDtorD0, h_dtor);
    set_vslot(g_vptr, kpi::kSlotGetMetaClass, h_getMetaClass);
    set_vslot(g_vptr, kpi::kSlotEthCtlStart, h_start);
    set_vslot(g_vptr, kpi::kSlotEthCtlConfigureInterface, h_configure_interface);
    set_vslot(g_vptr, kpi::kSlotEthCtlOutputStart, h_output_start);
    set_vslot(g_vptr, kpi::kSlotEthCtlEnable, h_enable);
    set_vslot(g_vptr, kpi::kSlotEthCtlDisable, h_disable);
    set_vslot(g_vptr, kpi::kSlotEthCtlGetHardwareAddress, h_get_hw_address);
    set_vslot(g_vptr, kpi::kSlotEthCtlSetPromiscuousMode, h_set_promisc);
    set_vslot(g_vptr, kpi::kSlotEthCtlSetMulticastMode, h_set_mc_mode);
    set_vslot(g_vptr, kpi::kSlotEthCtlSetMulticastList, h_set_mc_list);
    set_vslot(g_vptr, kpi::kSlotEthCtlNewVendorString, h_vendor);
    set_vslot(g_vptr, kpi::kSlotEthCtlNewModelString, h_model);
}

/* ---- creation ---- */

bool create_controller(uint32_t port) noexcept {
    void *self = kpi_IOMallocData(kInstanceSize);
    g_ps[port].lock = kpi_IOLockAlloc();
    if (!self || !g_ps[port].lock) return false;
    kpi_bzero(self, kInstanceSize);
    kpi_IOEthernetController_ctor(self, g_meta.as_meta());
    install_vptr(self, g_vptr);
    *reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(self) + kPortField) = port;
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!vcall<bool>(self, kpi::kSlotInitDict, static_cast<OSDictionary *>(nullptr))) {
        klog("[Q8B-ETH] eMAC%u IOEthernetController::init failed\n", port);
        return false;
    }
    kpi_IORegistryEntry_setName(self, "MalumQ8BEthernet", nullptr);
    kpi_IORegistryEntry_setPropStr(self, "IOClass", "MalumQ8BEthernet");
    IOService *res = kpi_IOService_getResourceService();
    if (!res || !kpi_IOService_attach(static_cast<IOService *>(self), res)) return false;
    g_ps[port].self = self; /* link reports may go to the work loop from here on */
    if (!h_start(self, res)) {
        g_ps[port].self = nullptr;
        return false;
    }
    klog("[Q8B-ETH] eMAC%u controller MalumQ8BEthernet attached\n", port);
    return true;
}

bool load_family() noexcept {
    const int rc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IONetworkingFamily");
    const bool ready =
        rc == 0 && *reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOEthernetController) != 0u;
    if (!ready) klog("[Q8B-ETH] IONetworkingFamily not loaded (rc=0x%x)\n", rc);
    return ready;
}

const char *board_serial(size_t &n) noexcept {
    OSDictionary *match = kpi_IOService_serviceMatching("MalumQ8BNVMeController", nullptr);
    IOService *nvme = match ? kpi_IOService_copyMatchingService(match) : nullptr;
    if (match) release(match);
    const OSObject *s = nvme ? kpi_IORegistryEntry_getProperty(nvme, "Serial Number") : nullptr;
    const char *serial = s ? kpi_OSString_getCStringNoCopy(s) : nullptr;
    n = 0u;
    while (serial && serial[n] != '\0' && n < 64u) ++n;
    return serial ? serial : "";
}

void run(void *) noexcept {
    if (!load_family() || !register_classes()) return;
    g_vptr = clone_vtable(kpi_vtable_IOEthernetController, kpi::kVtableSlotsIOEthernetController);
    if (!g_vptr) return;
    install_hooks();
    size_t n = 0u;
    const char *serial = board_serial(n);
    const uint32_t up = eth::bring_up_all(g_hw, kFamily, g_port, reinterpret_cast<const uint8_t *>(serial), n);
    uint32_t live = 0u;
    for (uint32_t p = 0; p < 2; ++p)
        if ((up >> p) & 1u) {
            const uint8_t *m = g_port[p].mac();
            klog("[Q8B-ETH] eMAC%u address %02x:%02x:%02x:%02x:%02x:%02x\n", p, m[0], m[1], m[2], m[3], m[4], m[5]);
            if (create_controller(p)) live |= 1u << p;
        }
    klog("[Q8B-ETH] controllers up: mask 0x%x of 0x%x brought up\n", live, up);
    __atomic_store_n(&g_live, live, __ATOMIC_RELEASE);
    if (!live) return;
#ifdef MALUM_ETH_CROSSOVER
    if (live == 3u) (void)eth_crossover::self_test(g_hw, g_port);
#endif
    while (!__atomic_load_n(&g_quiesced, __ATOMIC_ACQUIRE)) {
        for (uint32_t p = 0; p < 2; ++p)
            if ((live >> p) & 1u) g_port[p].poll();
        kpi_IOSleep(1u);
    }
}

} // namespace

bool register_classes() noexcept {
    if (g_meta.vptr) return true;
    void *mod = mod_load_begin("com.apple.driver.FairPlayIOKit");
    const bool ok = g_meta.init("MalumQ8BEthernet", &kpi_gMetaClass_IOEthernetController, kInstanceSize,
                                [](const OSMetaClass *) noexcept -> OSObject * { return nullptr; });
    mod_load_end(mod);
    return ok;
}

void quiesce() noexcept {
    if (__atomic_exchange_n(&g_quiesced, true, __ATOMIC_ACQ_REL)) return;
    const uint32_t live = __atomic_load_n(&g_live, __ATOMIC_ACQUIRE);
    for (uint32_t p = 0; p < 2; ++p)
        if ((live >> p) & 1u && g_hw.stop) {
            f_lock(nullptr, p);
            g_hw.stop(g_hw.ctx, p);
            f_unlock(nullptr, p);
            klog("[Q8B-ETH] eMAC%u stopped (DMA and MAC off)\n", p);
        }
}

bool start(const eth::EthHw &hw) noexcept {
    if (g_started) return true;
    if (!g_port && !(g_port = kheap::array<eth::Port>(2))) {
        klog("[Q8B-ETH] no heap for the port state: Ethernet stays off\n");
        return false;
    }
    g_started = true;
    g_hw = hw;
    return kpi_IOCreateThread(run, nullptr) != nullptr;
}

} // namespace malum::eth_q8b
