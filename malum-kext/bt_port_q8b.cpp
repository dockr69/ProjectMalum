/* Kernel side of the Q8B Bluetooth serial port; what it does is in bt_port_core.hpp and bt_identity.hpp.
 * The service and the hv_vmm_present hook follow the Pi 5 driver (bluetooth_cyw43455.cpp). */
#include "bt_port_q8b.hpp"

#include "bt_phy.hpp"
#include "bt_port_core.hpp"
#include "bt_trace.hpp"
#include "vma2_kpi.hpp"

namespace malum::bt::q8b {
namespace {

struct KpiOs {
    IOLock *mutex;
    void lock() noexcept { kpi_IOLockLock(mutex); }
    void unlock() noexcept { kpi_IOLockUnlock(mutex); }
    static void *event(const void *channel) noexcept { return const_cast<void *>(channel); }
    bool sleep(const void *channel) noexcept {
        return kpi_IOLockSleep(mutex, event(channel), kThreadAbortsafe) != kThreadInterrupted;
    }
    void nap(const void *channel, uint32_t us) noexcept {
        uint64_t now = 0, delta = 0;
        kpi_clock_get_uptime(&now);
        kpi_nanoseconds_to_absolutetime(static_cast<uint64_t>(us) * 1000u, &delta);
        (void)kpi_IOLockSleepDeadline(mutex, event(channel), now + delta, kThreadUnint);
    }
    void wake(const void *channel) noexcept { kpi_IOLockWakeup(mutex, event(channel), false); }
};

struct alignas(8) Service {
    uint8_t base[256]; /* IORS232SerialStreamSync, size checked before construction */
    Port<KpiOs> *port;
};

CustomMetaClass g_meta{};
uint64_t *g_vptr = nullptr;
Service *g_service = nullptr;
Host g_host{};
bool g_hide_vmm = false; /* for bluetoothd only */
bool g_published = false;

bool str_eq(const char *a, const char *b) noexcept {
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

Port<KpiOs> &port_of(void *self) noexcept {
    return *static_cast<Service *>(self)->port;
}

IOReturn io_return(Status status) noexcept {
    switch (status) {
    case Status::kOk: return kIOReturnSuccess;
    case Status::kNotOpen: return kIOReturnNotOpen;
    case Status::kExclusive: return kIOReturnExclusiveAccess;
    case Status::kAborted: return kIOReturnAborted;
    case Status::kNotReady: return kIOReturnNotReady;
    case Status::kBadArgument: return kIOReturnBadArgument;
    }
    return kIOReturnBadArgument;
}

/* ---- IORS232SerialStreamSync ---- */

const OSMetaClass *get_metaclass(void *) {
    return g_meta.as_meta();
}
void free_service(void *) {} /* stays for the whole boot */
OSObject *meta_alloc(const OSMetaClass *) {
    return reinterpret_cast<OSObject *>(g_service);
}

IOReturn acquire_port(void *self, bool sleep) {
    char name[32];
    mem_zero(name, sizeof(name));
    kpi_proc_selfname(name, static_cast<int>(sizeof(name)));
    const bool bluetool = str_eq(name, "BlueTool");
    const Status status = port_of(self).acquire(sleep, bluetool);
    if (status != Status::kExclusive)
        klog("[Q8B-BT] port open by '%s': %s\n", name,
             status == Status::kOk ? bluetool ? "ok, answered here" : "ok" : "refused, no controller");
    return io_return(status);
}
IOReturn release_port(void *self) {
    const Status status = port_of(self).release();
    if (status == Status::kOk)
        klog("[Q8B-BT] port closed (dropped=%u bad bytes=%u)\n", port_of(self).dropped(),
             port_of(self).bad_bytes());
    return io_return(status);
}
IOReturn set_state(void *self, uint32_t state, uint32_t mask) {
    return io_return(port_of(self).set_state(state, mask));
}
uint32_t get_state(void *self) {
    return port_of(self).get_state();
}
IOReturn watch_state(void *self, uint32_t *state, uint32_t mask) {
    return io_return(port_of(self).watch_state(state, mask));
}
uint32_t next_event(void *self) {
    return port_of(self).next_event();
}
IOReturn execute_event(void *self, uint32_t event, uint32_t data) {
    return io_return(port_of(self).execute_event(event, data));
}
IOReturn request_event(void *self, uint32_t event, uint32_t *data) {
    return io_return(port_of(self).request_event(event, data));
}
IOReturn enqueue_event(void *self, uint32_t event, uint32_t data, bool) {
    return execute_event(self, event, data);
}
IOReturn dequeue_event(void *self, uint32_t *event, uint32_t *data, bool sleep) {
    return io_return(port_of(self).dequeue_event(event, data, sleep));
}
IOReturn enqueue_data(void *self, uint8_t *buffer, uint32_t size, uint32_t *count, bool sleep) {
    return io_return(port_of(self).enqueue_data(buffer, size, count, sleep));
}
IOReturn dequeue_data(void *self, uint8_t *buffer, uint32_t size, uint32_t *count, uint32_t min) {
    return io_return(port_of(self).dequeue_data(buffer, size, count, min));
}

/* ---- controller reports ---- */

bool g_trace = false; /* malum_bt_trace=1 */
Controller g_controller{};

void trace(char way, Packet type, const uint8_t *data, size_t len) noexcept {
    const uint32_t n = g_trace ? trace_length(type, data, len) : 0u;
    if (!n) return;
    char hex[kTraceBytes * 2u + 1u];
    for (uint32_t i = 0; i < n; ++i) {
        hex[i * 2u] = "0123456789abcdef"[data[i] >> 4];
        hex[i * 2u + 1u] = "0123456789abcdef"[data[i] & 15u];
    }
    hex[n * 2u] = 0;
    klog("[Q8B-BT] %c %u at %u ms len=%u %s\n", way, static_cast<uint32_t>(type),
         static_cast<uint32_t>(now_usec() / 1000u), static_cast<uint32_t>(len), hex);
}

PhyStarter g_phy{};
IOLock *g_phy_lock = nullptr;

struct PhyLock {
    PhyLock() noexcept { kpi_IOLockLock(g_phy_lock); }
    ~PhyLock() { kpi_IOLockUnlock(g_phy_lock); }
    PhyLock(const PhyLock &) = delete;
    PhyLock &operator=(const PhyLock &) = delete;
};

bool send(Packet type, const uint8_t *data, size_t len) noexcept {
    const bool taken = g_controller.send(g_controller.ctx, type, data, len);
    if (taken) trace('>', type, data, len);
    return taken;
}
bool send_from_host(void *, Packet type, const uint8_t *data, size_t len) {
    const bool command = type == Packet::kCommand && len >= 3u;
    if (command) {
        PhyLock hold;
        if (!g_phy.host_command(static_cast<uint16_t>(data[0] | (data[1] << 8)))) return false;
    }
    const bool taken = send(type, data, len);
    if (command && !taken) {
        PhyLock hold;
        g_phy.host_not_sent();
    }
    return taken;
}

void host_received(void *ctx, Packet type, const uint8_t *data, size_t len) {
    trace('<', type, data, len);
    auto &port = *static_cast<Port<KpiOs> *>(ctx);
    if (type != Packet::kEvent) return (void)port.received(type, data, len);
    uint8_t done[PhyStarter::kDone], command[PhyStarter::kCommand];
    bool fake = false, pass = true, start = false;
    {
        PhyLock hold;
        pass = g_phy.event(data, len, done, fake);
        start = g_phy.next(command);
    }
    if (pass) port.received(type, data, len);
    if (fake) port.received(type, done, sizeof(done));
    if (start && !send(Packet::kCommand, command, sizeof(command))) {
        PhyLock hold;
        g_phy.not_sent();
    }
}
void host_ready(void *ctx, bool up) {
    klog("[Q8B-BT] controller %s\n", up ? "ready" : "gone or failed");
    if (up)
        g_hide_vmm = true;
    else if (!g_published)
        g_hide_vmm = false; /* bluetoothd then sees what it sees in a virtual machine */
    {
        PhyLock hold;
        g_phy.reset();
    }
    static_cast<Port<KpiOs> *>(ctx)->ready(up);
}

/* ---- worker ---- */

void print(const Note &n) noexcept {
    char hex[sizeof(n.bytes) * 2u + 2u];
    uint32_t at = 0u;
    for (uint32_t i = 0; i < n.size; ++i) {
        hex[at++] = "0123456789abcdef"[n.bytes[i] >> 4];
        hex[at++] = "0123456789abcdef"[n.bytes[i] & 15u];
    }
    if (!at) hex[at++] = '-';
    hex[at] = 0;
    switch (n.kind) {
    case Note::kVendor:
        if (n.answered)
            klog("[Q8B-BT] vendor 0x%04x len=%u params=%s answered here, status=0x%02x%s\n", n.opcode, n.total,
                 hex, n.status, n.bluetool ? " (BlueTool)" : "");
        else
            klog("[Q8B-BT] vendor 0x%04x len=%u params=%s passed on%s\n", n.opcode, n.total, hex,
                 n.bluetool ? " (BlueTool)" : "");
        break;
    case Note::kError: klog("[Q8B-BT] command 0x%04x refused, status=0x%02x\n", n.opcode, n.status); break;
    case Note::kVersion: /* status, HCI version, revision, LMP version, manufacturer, LMP subversion */
        klog("[Q8B-BT] controller version reply %s\n", hex);
        break;
    }
}

void publish(Service *s) noexcept {
    auto *svc = reinterpret_cast<IOService *>(s);
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(svc, resources)) {
        klog("[Q8B-BT] cannot attach BLTH to IOResources\n");
        return;
    }
    kpi_IOService_registerService(svc, 0u);
    g_published = true;
    klog("[Q8B-BT] BLTH registered -> /dev/cu.BLTH at %u ms uptime\n",
         static_cast<uint32_t>(now_usec() / 1000u));
}

void worker(void *arg) {
    auto *s = static_cast<Service *>(arg);
    Port<KpiOs> &port = *s->port;
    Note note;
    for (;;) {
        const Step step = port.step();
        while (port.take_note(note))
            print(note);
        if (port.take_publish()) publish(s);
        if (step != Step::kWorked) port.idle(step == Step::kRetry ? 2000u : 1000000u);
    }
}

} // namespace

bool enabled() noexcept {
    int on = 0;
    return kpi_PE_parse_boot_argn("malum_bt", &on, sizeof(on)) && on == 1;
}

bool register_port() noexcept {
    if (!enabled() || g_vptr) return true;
    const auto size = kpi_OSMetaClass_getClassSize(&kpi_gMetaClass_IORS232SerialStreamSync);
    if (!size || size > sizeof(Service::base)) return false;
    void *mod = mod_load_begin("com.apple.driver.FairPlayIOKit");
    if (!mod) return false;
    const bool ok = g_meta.init("MalumQ8BBluetoothPort", &kpi_gMetaClass_IORS232SerialStreamSync,
                                static_cast<uint32_t>(sizeof(Service)), meta_alloc);
    mod_load_end(mod);
    if (!ok) return false;
    uint64_t *v = clone_vtable(kpi_vtable_IORS232SerialStreamSync, kpi::kVtableSlotsIORS232SerialStreamSync);
    if (!v) return false;
    set_vslot(v, kpi::kSlotGetMetaClass, get_metaclass);
    set_vslot(v, kpi::kSlotFree, free_service);
    set_vslot(v, kpi::kSlotSerAttach, kpi_IOService_attach);
    set_vslot(v, kpi::kSlotSerAcquirePort, acquire_port);
    set_vslot(v, kpi::kSlotSerReleasePort, release_port);
    set_vslot(v, kpi::kSlotSerSetState, set_state);
    set_vslot(v, kpi::kSlotSerGetState, get_state);
    set_vslot(v, kpi::kSlotSerWatchState, watch_state);
    set_vslot(v, kpi::kSlotSerNextEvent, next_event);
    set_vslot(v, kpi::kSlotSerExecuteEvent, execute_event);
    set_vslot(v, kpi::kSlotSerRequestEvent, request_event);
    set_vslot(v, kpi::kSlotSerEnqueueEvent, enqueue_event);
    set_vslot(v, kpi::kSlotSerDequeueEvent, dequeue_event);
    set_vslot(v, kpi::kSlotSerEnqueueData, enqueue_data);
    set_vslot(v, kpi::kSlotSerDequeueData, dequeue_data);
    g_vptr = v;
    return true;
}

const Host *connect(const Controller &controller) noexcept {
    if (!enabled() || !g_vptr || g_service) return nullptr;
    auto *s = static_cast<Service *>(kpi_IOMallocData(sizeof(Service)));
    auto *port = static_cast<Port<KpiOs> *>(kpi_IOMallocData(sizeof(Port<KpiOs>)));
    IOLock *lock = kpi_IOLockAlloc();
    g_phy_lock = kpi_IOLockAlloc();
    if (!s || !port || !lock || !g_phy_lock) return nullptr; /* a boot-time allocation that fails is not recovered */
    mem_zero(s, sizeof(Service));
    mem_zero(port, sizeof(Port<KpiOs>));
    port->os().mutex = lock;
    int on = 0;
    g_trace = kpi_PE_parse_boot_argn("malum_bt_trace", &on, sizeof(on)) && on == 1;
    g_controller = controller;
    port->connect(Controller{nullptr, send_from_host});
    int manufacturer = 0; /* malum_bt_mfr=15: present the controller as Broadcom's */
    if (kpi_PE_parse_boot_argn("malum_bt_mfr", &manufacturer, sizeof(manufacturer)))
        port->set_manufacturer(static_cast<uint16_t>(manufacturer));
    s->port = port;
    g_service = s;

    kpi_IORS232SerialStreamSync_ctor(s, g_meta.as_meta());
    install_vptr(s, g_vptr);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    auto *svc = reinterpret_cast<IOService *>(s);
    if (!kpi_IOService_init(svc, nullptr)) return nullptr;
    kpi_IORegistryEntry_setName(svc, "BLTH", nullptr);
    kpi_IORegistryEntry_setPropStr(svc, "IOTTYBaseName", "BLTH");
    kpi_IORegistryEntry_setPropStr(svc, "IOTTYSuffix", "");

    g_host = {port, host_received, host_ready};
    g_hide_vmm = true; /* before bluetoothd starts; the controller may take longer to come up */
    if (!kpi_IOCreateThread(worker, s)) {
        g_hide_vmm = false;
        return nullptr;
    }
    klog("[Q8B-BT] port prepared, waiting for the controller\n");
    return &g_host;
}

} // namespace malum::bt::q8b

/* Hooked at sysctl_hv_vmm_present by build_malum_kext.py. Returns 0 to bluetoothd while g_hide_vmm is set, which
 * takes malum_bt=1 and a controller half; everyone else gets the /defaults "vmm-present" value, which is what
 * the replaced function reads (there through IOKit's lookup, here through PE_get_default, as on the Pi 5). */
extern "C" int malum_hv_vmm_present_hook(void *oidp, void *arg1, int arg2, void *req) {
    (void)arg1;
    (void)arg2;
    int present = 0;
    bool hide = false;
    if (malum::bt::q8b::g_hide_vmm) {
        char name[32];
        malum::mem_zero(name, sizeof(name));
        kpi_proc_selfname(name, static_cast<int>(sizeof(name)));
        hide = malum::bt::q8b::str_eq(name, "bluetoothd");
    }
    if (!hide) {
        uint32_t value = 0u;
        (void)kpi_PE_get_default("vmm-present", &value, sizeof(value));
        present = value != 0u ? 1 : 0;
    }
    static bool s_asked = false; /* when bluetoothd first looked, to compare with the registration */
    if (malum::bt::q8b::g_service && !s_asked) {
        char name[32];
        malum::mem_zero(name, sizeof(name));
        kpi_proc_selfname(name, static_cast<int>(sizeof(name)));
        if (malum::bt::q8b::str_eq(name, "bluetoothd") &&
            !__atomic_exchange_n(&s_asked, true, __ATOMIC_RELAXED))
            malum::klog("[Q8B-BT] bluetoothd asked for hv_vmm_present at %u ms uptime, answered %u\n",
                        static_cast<uint32_t>(malum::now_usec() / 1000u), static_cast<uint32_t>(present));
    }
    return kpi_sysctl_handle_int(oidp, &present, 0, req);
}
