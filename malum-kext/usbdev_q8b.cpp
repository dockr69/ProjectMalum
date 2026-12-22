/* Q8B USB gadget, Apple side: MalumQ8BUSBDevice, an IOUSBDeviceController whose hardware hooks drive a UsbHw
 * backend. IOUSBDeviceFamily does descriptors, standard requests and configurations; AppleUSBDeviceNCM provides
 * the NCM function and its network interface. Hook semantics follow AppleVirtIOUSBDeviceController, the one
 * in-kernel controller (usbdev_abi.hpp, spec "Recovered contract").
 *
 * Data goes through one physically contiguous bounce buffer per endpoint: the family's buffers need not be
 * contiguous, and the controller DMAs physical addresses (the stub leaves its stream ID in bypass). Each endpoint
 * runs one transfer at a time from a FIFO of the family's requests.
 */

#include "usbdev_q8b.hpp"
#include "usb_epq.hpp"
#include "usb_mac.hpp"
#include "usbdev_abi.hpp"
#include "kheap.hpp"
#include "vma2_kpi.hpp"

namespace malum::usbdev_q8b {

namespace {

namespace abi = usbdev::abi;

constexpr uint32_t kInstanceSize = 0x600u; /* IOUSBDeviceController is 0x448 (its MetaClass constructor) */
constexpr uint32_t kSmallBytes = 4096u;    /* endpoint 0 and interrupt endpoints */
constexpr uint32_t kBulkBytes = 65536u;    /* largest NCM transfer block taken */
constexpr uint32_t kIOMemoryPhysicallyContiguous = 0x10u;
constexpr uint32_t kIODirectionBoth = 3u;
constexpr IOReturn kIOReturnAborted = static_cast<IOReturn>(0xe00002ebU);
constexpr uint32_t kWatchMs = 30000u;

/* Our own requests on endpoint 0 OUT: the data stage of a control OUT and the host's status after IN data. */
void *const kTagCtrlOutData = reinterpret_cast<void *>(1);
void *const kTagCtrlOutStatus = reinterpret_cast<void *>(2);

struct Ep {
    bool active, stalled;
    uint8_t type;
    uint16_t mps;
    IOBufferMemoryDescriptor *bounce;
    uint8_t *va;
    uint64_t pa;
    uint32_t cap;
    EpQueue fifo;
};

CustomMetaClass g_meta{};
uint64_t *g_vptr = nullptr;
void *g_self = nullptr;
UsbHw g_hw{};
Ep *g_ep = nullptr; /* 32 endpoints (direction, number) on the heap: kheap.hpp */
uint32_t g_speed = abi::kSpeedHigh;
uint32_t g_ctrl_out_len = 0u;
bool g_on_bus = false;
bool g_quiesced = false; /* shutdown_q8b: off the bus for good, goOnBus no longer reconnects */
uint8_t g_setup[8]{};

template <typename Ret, typename... Args> Ret vcall(void *obj, uint32_t slot, Args... args) noexcept {
    auto *vt = *reinterpret_cast<uint64_t **>(obj);
    using Fn = Ret (*)(void *, Args...);
    return reinterpret_cast<Fn>(vt[slot])(obj, args...);
}

template <typename T> T &at(void *p, uint32_t off) noexcept {
    return *reinterpret_cast<T *>(static_cast<uint8_t *>(p) + off);
}

Ep &ep(uint8_t addr) noexcept {
    return g_ep[((addr & 0x0fu) << 1) | (addr >> 7)];
}

void *control_request() noexcept {
    return g_self ? at<void *>(g_self, abi::kCtrlControlRequest) : nullptr;
}

const OSMetaClass *dev_getMetaClass(const void *) noexcept {
    return g_meta.as_meta();
}
void dtor_noop(void *) noexcept {}

bool ensure_bounce(Ep &e, uint32_t cap) noexcept {
    if (e.bounce && e.cap >= cap) return true;
    if (e.bounce) { /* M4: the address was an interrupt endpoint before and is bulk now; the caller idled it */
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(e.bounce));
        e.bounce = nullptr;
        e.va = nullptr;
        e.pa = 0u;
        e.cap = 0u;
    }
    IOBufferMemoryDescriptor *md = kpi_IOBufferMemoryDescriptor_withOptions(
        kIOMemoryPhysicallyContiguous | kIODirectionBoth, cap, 4096u);
    if (!md) return false;
    IOByteCount seg = 0u;
    e.va = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(md));
    e.pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(reinterpret_cast<IOMemoryDescriptor *>(md), 0u,
                                                            &seg, 0u);
    if (!e.va || !e.pa || seg < cap) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(md));
        e.va = nullptr;
        return false;
    }
    e.bounce = md;
    e.cap = cap;
    return true;
}

uint32_t length_of(void *tag) noexcept {
    if (tag == kTagCtrlOutData) return g_ctrl_out_len;
    if (tag == kTagCtrlOutStatus) return 0u;
    return static_cast<uint32_t>(at<uint64_t>(tag, abi::kReqLength));
}

/* EpOps.start: the bounce buffer takes the request (IN data copied in), then the hardware takes the buffer. */
int32_t start_request(uint8_t addr, void *tag) noexcept {
    Ep &e = ep(addr);
    const uint32_t len = length_of(tag);
    const bool in = (addr & 0x80u) != 0u;
    if (len > e.cap) {
        klog("[Q8B-USB] ep 0x%02x: %u bytes exceed the %u-byte bounce buffer\n", addr, len, e.cap);
        return kIOReturnBadArgument;
    }
    if (in && len != 0u)
        kpi_IOMemoryDescriptor_readBytes(at<IOMemoryDescriptor *>(tag, abi::kReqBuffer), 0u, e.va, len);
    /* The controller is not DMA-coherent: IN data reaches memory, OUT data finds no dirty line over it. */
    if (len != 0u) cpu_cache_clean_inv(e.va, len);
    const bool whole = e.mps != 0u && len != 0u && len % e.mps == 0u;
    const uint32_t w_length = uint32_t(g_setup[6]) | uint32_t(g_setup[7]) << 8;
    /* bulk IN: a whole number of packets ends with a ZLP; control IN: only when short of wLength (M2) */
    const bool zlp = in && whole && (e.type == 2u || (addr == 0x80u && len < w_length));
    return g_hw.queue(addr, e.pa, len, zlp) ? kIOReturnSuccess : kIOReturnError;
}

/* EpOps.complete: the result goes to the control request or back to the family's request. */
void complete_request(uint8_t addr, void *tag, uint32_t actual, int32_t status) noexcept {
    Ep &e = ep(addr);
    void *cr = control_request();
    if (!(addr & 0x80u) && actual != 0u)
        cpu_cache_clean_inv(e.va, actual); /* drop lines read before the DMA */
    if (tag == kTagCtrlOutData) {
        if (status == kIOReturnSuccess && cr) kpi_IOUSBDeviceControlRequest_inputDataPacket(cr, e.va, actual);
    } else if (tag == kTagCtrlOutStatus) {
        if (status == kIOReturnSuccess && cr) kpi_IOUSBDeviceControlRequest_inputDataPacket(cr, nullptr, 0u);
    } else {
        if (!(addr & 0x80u) && status == kIOReturnSuccess && actual != 0u)
            kpi_IOMemoryDescriptor_writeBytes(at<IOMemoryDescriptor *>(tag, abi::kReqBuffer), 0u, e.va,
                                              actual);
        at<uint64_t>(tag, abi::kReqActual) = actual;
        at<IOReturn>(tag, abi::kReqStatus) = status;
        kpi_IOUSBDeviceController_completeEndpointIO(g_self, tag);
    }
}

constexpr EpOps kOps{start_request, complete_request};

bool enqueue(uint8_t addr, void *tag) noexcept {
    return epq_enqueue(ep(addr).fifo, addr, tag, kOps);
}

/* Hands every queued request back as aborted; the hardware has ended the transfer in flight. */
void flush(uint8_t addr, bool restart) noexcept {
    epq_flush(ep(addr).fifo, addr, kIOReturnAborted, restart, kOps);
}

void flush_all() noexcept {
    for (uint8_t i = 0u; i < 32u; ++i)
        flush(static_cast<uint8_t>(((i & 1u) << 7) | (i >> 1)), false);
}

/* ---- IOUSBDeviceController hooks (the base's pure virtuals and VirtIO's state-change override) ---- */

IOReturn h_soft_disconnect(void *, int) noexcept {
    g_on_bus = false;
    g_hw.connect(false);
    return kIOReturnSuccess;
}
IOReturn h_go_on_bus(void *, bool on) noexcept {
    if (on && __atomic_load_n(&g_quiesced, __ATOMIC_ACQUIRE)) return kIOReturnNotReady;
    g_on_bus = on;
    g_hw.connect(on);
    return kIOReturnSuccess;
}
bool h_accessory_cable(void *) noexcept {
    return false;
}
IOReturn h_stall(void *, int addr, bool stall) noexcept {
    Ep &e = ep(static_cast<uint8_t>(addr));
    e.stalled = stall && (addr & 0x0f) != 0; /* M3: endpoint 0 clears a protocol stall at the next setup */
    g_hw.stall(static_cast<uint8_t>(addr), stall);
    return kIOReturnSuccess;
}
IOReturn h_abort(void *, int addr) noexcept {
    g_hw.abort(static_cast<uint8_t>(addr));
    flush(static_cast<uint8_t>(addr), true);
    return kIOReturnSuccess;
}
IOReturn h_set_address_pre(void *, int addr) noexcept {
    g_hw.set_address(static_cast<uint8_t>(addr));
    return kIOReturnSuccess;
}
IOReturn h_set_address_post(void *, int) noexcept {
    return kIOReturnSuccess;
}
uint32_t h_speed(void *) noexcept {
    return g_speed;
}
IOReturn h_provide_ids(void *self, OSObject *interfaces, uint8_t *ids) noexcept {
    using Fn = IOReturn (*)(void *, OSObject *, uint8_t *);
    return reinterpret_cast<Fn>(
        kpi_vtable_AppleVirtIOUSBDeviceController[2u + kpi::kSlotUsbDevProvideEndpointIDs])(self, interfaces,
                                                                                            ids);
}
IOReturn h_prepare_config(void *, OSObject *) noexcept {
    return kIOReturnSuccess;
}
IOReturn h_activate(void *, int addr, int type, int mps, int, uint32_t) noexcept {
    const auto a = static_cast<uint8_t>(addr);
    Ep &e = ep(a);
    const uint32_t need = type == 2 ? kBulkBytes : kSmallBytes;
    if (e.bounce && e.cap < need && e.active) { /* no DMA may target the buffer ensure_bounce replaces */
        g_hw.deactivate(a);                     /* EndTransfer, waited for */
        flush(a, false);
        e.active = false;
    }
    if (!ensure_bounce(e, need)) return kIOReturnNoMemory;
    e.type = static_cast<uint8_t>(type);
    /* M1: the packet size on the wire, clamped as dwc3_dev's hw_activate does, decides the bulk ZLP */
    if (type == 2)
        mps = g_speed == abi::kSpeedFull ? 64 : g_speed >= abi::kSpeedSuper ? 1024 : 512;
    else if (type == 3 && g_speed == abi::kSpeedFull && mps > 64)
        mps = 64;
    e.mps = static_cast<uint16_t>(mps);
    e.stalled = false;
    if (!g_hw.activate(a, e.type, e.mps)) return kIOReturnError;
    e.active = true;
    epq_kick(e.fifo, a, kOps); /* requests queued while the endpoint was down */
    return kIOReturnSuccess;
}
IOReturn h_deactivate(void *, int addr) noexcept {
    const auto a = static_cast<uint8_t>(addr);
    g_hw.deactivate(a);
    flush(a, false);
    ep(a).active = false;
    return kIOReturnSuccess;
}
IOBufferMemoryDescriptor *h_create_io_buffer(void *self, uint32_t options, uint64_t size) noexcept {
    using Fn = IOBufferMemoryDescriptor *(*)(void *, uint32_t, uint64_t);
    return reinterpret_cast<Fn>(
        kpi_vtable_AppleVirtIOUSBDeviceController[2u + kpi::kSlotUsbDevCreateIOBuffer])(self, options, size);
}
bool h_is_stalled(void *, int addr) noexcept {
    return ep(static_cast<uint8_t>(addr)).stalled;
}
IOReturn h_reset_toggle(void *, int) noexcept {
    return kIOReturnSuccess;
}
IOReturn h_force_reenumeration(void *) noexcept {
    g_hw.connect(false);
    if (__atomic_load_n(&g_quiesced, __ATOMIC_ACQUIRE)) return kIOReturnNotReady;
    g_hw.connect(true);
    return kIOReturnSuccess;
}
IOReturn h_remote_wake(void *) noexcept {
    return kIOReturnUnsupported;
}
IOReturn h_io_gated(void *, void *tag) noexcept {
    const auto addr = static_cast<uint8_t>(at<uint32_t>(tag, abi::kReqEndpoint));
    Ep &e = ep(addr);
    if (!g_on_bus) return kIOReturnNotReady;
    if (!e.active) return kIOReturnNotOpen;
    at<IOReturn>(tag, abi::kReqStatus) = kIOReturnError;
    at<uint64_t>(tag, abi::kReqActual) = 0u;
    return enqueue(addr, tag) ? kIOReturnSuccess : kIOReturnBusy;
}
/* After an IN data stage the host sends a zero-length OUT status; back in idle the next setup can come. */
void h_state_change(void *, uint32_t old_state, uint32_t new_state) noexcept {
    if (old_state == abi::kCrStateInData && new_state == abi::kCrStateInDataDone)
        (void)enqueue(0x00u, kTagCtrlOutStatus);
    else if ((new_state & ~8u) == abi::kCrStateIdle)
        g_hw.ep0_idle();
}

void install_hooks() noexcept {
    set_vslot(g_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_vptr, kpi::kSlotGetMetaClass, dev_getMetaClass);
    set_vslot(g_vptr, kpi::kSlotUsbDevSoftDisconnect, h_soft_disconnect);
    set_vslot(g_vptr, kpi::kSlotUsbDevGoOnBus, h_go_on_bus);
    set_vslot(g_vptr, kpi::kSlotUsbDevConnectedWithAccessoryCable, h_accessory_cable);
    set_vslot(g_vptr, kpi::kSlotUsbDevHandleStallEndpoint, h_stall);
    set_vslot(g_vptr, kpi::kSlotUsbDevHandleAbortEndpoint, h_abort);
    set_vslot(g_vptr, kpi::kSlotUsbDevSetAddressPre, h_set_address_pre);
    set_vslot(g_vptr, kpi::kSlotUsbDevSetAddressPost, h_set_address_post);
    set_vslot(g_vptr, kpi::kSlotUsbDevGetConnectionSpeed, h_speed);
    set_vslot(g_vptr, kpi::kSlotUsbDevProvideEndpointIDs, h_provide_ids);
    set_vslot(g_vptr, kpi::kSlotUsbDevPrepareConfiguration, h_prepare_config);
    set_vslot(g_vptr, kpi::kSlotUsbDevActivateEndpoint, h_activate);
    set_vslot(g_vptr, kpi::kSlotUsbDevDeactivateEndpoint, h_deactivate);
    set_vslot(g_vptr, kpi::kSlotUsbDevCreateIOBuffer, h_create_io_buffer);
    set_vslot(g_vptr, kpi::kSlotUsbDevIsEndpointStalled, h_is_stalled);
    set_vslot(g_vptr, kpi::kSlotUsbDevResetEndpointDataToggle, h_reset_toggle);
    set_vslot(g_vptr, kpi::kSlotUsbDevForceReEnumeration, h_force_reenumeration);
    set_vslot(g_vptr, kpi::kSlotUsbDevDoRemoteWakeGated, h_remote_wake);
    set_vslot(g_vptr, kpi::kSlotUsbDevIoGated, h_io_gated);
    set_vslot(g_vptr, kpi::kSlotUsbDevHandleControlRequestStateChange, h_state_change);
}

/* ---- backend events, run on the controller's work loop ---- */

IOReturn gated_event(OSObject *, void *kind, void *a, void *b, void *c) noexcept {
    switch (reinterpret_cast<uintptr_t>(kind)) {
    case 0: /* cable */
        vcall<void>(g_self,
                    a ? kpi::kSlotUsbDevHandleUSBCableConnect : kpi::kSlotUsbDevHandleUSBCableDisconnect);
        if (!a) flush_all();
        break;
    case 1: /* bus reset: the backend has ended every transfer */
        flush_all();
        vcall<void>(g_self, kpi::kSlotUsbDevHandleUSBReset);
        break;
    case 2: /* connection done */
        g_speed = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(a));
        vcall<void>(g_self, kpi::kSlotUsbDevHandleUSBConnectionDone);
        break;
    case 3: { /* setup packet */
        void *cr = control_request();
        if (!cr) break;
        const uint32_t before = at<uint32_t>(cr, abi::kCrState);
        if ((before & ~8u) != abi::kCrStateIdle) klog("[Q8B-USB] setup while control state %u\n", before);
        kpi_IOUSBDeviceControlRequest_inputSetupPacket(cr, g_setup);
        kpi_IOUSBDeviceControlRequest_processSetupPacket(cr);
        const uint32_t after = at<uint32_t>(cr, abi::kCrState);
        if (after - abi::kCrStateOutData <= 1u) { /* states 5 and 6 take the OUT data stage */
            g_ctrl_out_len = static_cast<uint32_t>(g_setup[6] | (g_setup[7] << 8));
            if (g_ctrl_out_len > ep(0x00u).cap) { /* M6: larger than the bounce buffer: refuse, as a stall */
                klog("[Q8B-USB] control OUT of %u bytes refused (buffer %u)\n", g_ctrl_out_len, ep(0x00u).cap);
                g_hw.stall(0x00u, true);
            } else {
                (void)enqueue(0x00u, kTagCtrlOutData);
            }
        }
        if (g_setup[0] == 0x00u && g_setup[1] == 0x09u)
            klog("[Q8B-USB] configured (configuration %u)\n", static_cast<uint32_t>(g_setup[2]));
        break;
    }
    case 4: { /* transfer done: c = ok | ticket << 1 */
        const auto addr = static_cast<uint8_t>(reinterpret_cast<uintptr_t>(a));
        const auto word = reinterpret_cast<uintptr_t>(c);
        (void)epq_done(ep(addr).fifo, addr, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(b)),
                       (word & 1u) ? kIOReturnSuccess : kIOReturnIOError, static_cast<uint32_t>(word >> 1),
                       kOps);
        break;
    }
    default:
        break;
    }
    return kIOReturnSuccess;
}

void run_gated(uintptr_t kind, uintptr_t a = 0u, uintptr_t b = 0u, uintptr_t c = 0u) noexcept {
    void *wl = g_self ? vcall<void *>(g_self, kpi::kSlotGetWorkLoop) : nullptr;
    if (!wl) return;
    kpi_IOWorkLoop_runAction(wl, gated_event, static_cast<OSObject *>(g_self), reinterpret_cast<void *>(kind),
                             reinterpret_cast<void *>(a), reinterpret_cast<void *>(b),
                             reinterpret_cast<void *>(c));
}

/* ---- creation ---- */

void set_obj(OSObject *dict, const char *key, OSObject *val) noexcept {
    if (!val) return;
    kpi_OSDictionary_setObject(dict, key, val);
    kpi_OSObject_release(val);
}

/* The NVMe controller's serial, which nvme_core publishes, or "" before NVMe is up. */
const char *board_serial() noexcept {
    OSDictionary *match = kpi_IOService_serviceMatching("MalumQ8BNVMeController", nullptr);
    IOService *nvme = match ? kpi_IOService_copyMatchingService(match) : nullptr;
    if (match) kpi_OSObject_release(reinterpret_cast<const OSObject *>(match));
    const OSObject *s = nvme ? kpi_IORegistryEntry_getProperty(nvme, "Serial Number") : nullptr;
    const char *serial = s ? kpi_OSString_getCStringNoCopy(s) : nullptr;
    return serial ? serial : "";
}

void set_mac_properties(const char *serial) noexcept {
    size_t n = 0u;
    while (serial[n] != '\0' && n < 64u)
        ++n;
    uint8_t dev[6], host[6];
    usb_mac::derive(reinterpret_cast<const uint8_t *>(serial), n, dev);
    usb_mac::host_of(dev, host);
    kpi_IORegistryEntry_setPropObj(g_self, abi::kDeviceMacKey,
                                   reinterpret_cast<OSObject *>(kpi_OSData_withBytes(dev, 6u)));
    kpi_IORegistryEntry_setPropObj(g_self, abi::kHostMacKey,
                                   reinterpret_cast<OSObject *>(kpi_OSData_withBytes(host, 6u)));
    klog("[Q8B-USB] MAC device %02x:%02x:%02x:%02x:%02x:%02x host ..:%02x (serial '%s')\n", dev[0], dev[1],
         dev[2], dev[3], dev[4], dev[5], host[5], serial);
}

/* One configuration with Apple's NCM function pair, the shape of the family's own fallback description, set as
 * the DeviceDescription property that readyForHost hands to createUSBDevice. */
bool describe(const char *serial) noexcept {
    OSObject *dev = kpi_OSDictionary_withCapacity(12u);
    OSObject *cfg = kpi_OSDictionary_withCapacity(4u);
    OSObject *cfgs = kpi_OSArray_withCapacity(1u);
    OSObject *ifaces = kpi_OSArray_withCapacity(2u);
    if (!dev || !cfg || !cfgs || !ifaces) return false;
    OSObject *f0 = kpi_OSString_withCString(abi::kNcmControlFunction);
    OSObject *f1 = kpi_OSString_withCString(abi::kNcmDataFunction);
    kpi_OSArray_setObject(ifaces, f0);
    kpi_OSArray_setObject(ifaces, f1);
    kpi_OSObject_release(f0);
    kpi_OSObject_release(f1);
    set_obj(cfg, "Description", kpi_OSString_withCString("Malum NCM"));
    set_obj(cfg, "Attributes", kpi_OSNumber_withNumber(0xc0u, 32u)); /* self-powered */
    set_obj(cfg, "MaxPower", kpi_OSNumber_withNumber(0u, 32u));
    set_obj(cfg, abi::kInterfacesKey, ifaces);
    kpi_OSArray_setObject(cfgs, cfg);
    kpi_OSObject_release(cfg);
    set_obj(dev, "vendorID", kpi_OSNumber_withNumber(0x1209u, 32u)); /* pid.codes test ID, not Apple's */
    set_obj(dev, "productID", kpi_OSNumber_withNumber(0x0001u, 32u));
    set_obj(dev, "deviceID", kpi_OSNumber_withNumber(0x0100u, 32u));
    set_obj(dev, "deviceClass", kpi_OSNumber_withNumber(0u, 32u));
    set_obj(dev, "deviceSubClass", kpi_OSNumber_withNumber(0u, 32u));
    set_obj(dev, "deviceProtocol", kpi_OSNumber_withNumber(0u, 32u));
    set_obj(dev, "manufacturerString", kpi_OSString_withCString("Malum"));
    set_obj(dev, "productString", kpi_OSString_withCString("Malum Q8B"));
    set_obj(dev, "serialNumber", kpi_OSString_withCString(serial[0] ? serial : "0"));
    set_obj(dev, abi::kConfigurationDescriptorsKey, cfgs);
    kpi_IORegistryEntry_setPropObj(g_self, abi::kDeviceDescriptionKey, dev);
    kpi_OSObject_release(dev);
    return true;
}

/* Logs Apple's NCM function and its network interface once they exist, for at most kWatchMs. */
void watch_function() noexcept {
    bool function = false;
    for (uint32_t waited = 0u; waited < kWatchMs; waited += 200u) {
        if (!function) {
            OSDictionary *m = kpi_IOService_serviceMatching("AppleUSBDeviceNCMControl", nullptr);
            IOService *s = m ? kpi_IOService_copyMatchingService(m) : nullptr;
            if (m) kpi_OSObject_release(reinterpret_cast<const OSObject *>(m));
            if (s) {
                klog("[Q8B-USB] function AppleUSBDeviceNCMControl attached\n");
                kpi_OSObject_release(reinterpret_cast<const OSObject *>(s));
                function = true;
            }
        }
        OSDictionary *m = function ? kpi_IOService_serviceMatching("IOEthernetInterface", nullptr) : nullptr;
        IOService *eth = m ? kpi_IOService_copyMatchingService(m) : nullptr;
        if (m) kpi_OSObject_release(reinterpret_cast<const OSObject *>(m));
        if (eth) {
            /* configd names interfaces from userland; before root is mounted there is no BSD name yet. */
            const OSObject *name = kpi_IORegistryEntry_getProperty(eth, "BSD Name");
            const char *bsd = name ? kpi_OSString_getCStringNoCopy(name) : nullptr;
            klog("[Q8B-USB] network interface %s attached\n", bsd ? bsd : "(BSD name pending)");
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(eth));
            return;
        }
        kpi_IOSleep(200u);
    }
    klog("[Q8B-USB] %s not seen within %u ms\n", function ? "network interface" : "NCM function", kWatchMs);
}

void start_thread(void *) noexcept {
    IOService *res = kpi_IOService_getResourceService();
    auto *svc = static_cast<IOService *>(g_self);
    using StartFn = bool (*)(void *, IOService *);
    const auto base_start = reinterpret_cast<StartFn>(kpi_vtable_IOUSBDeviceController[2u + kpi::kSlotStart]);
    if (!res || !kpi_IOService_attach(svc, res) || !base_start(g_self, res)) {
        klog("[Q8B-USB] IOUSBDeviceController::start failed\n");
        return;
    }
    Ep &out0 = ep(0x00u), &in0 = ep(0x80u);
    if (!ensure_bounce(out0, kSmallBytes) || !ensure_bounce(in0, kSmallBytes)) {
        klog("[Q8B-USB] endpoint 0 buffers could not be allocated\n");
        return;
    }
    out0.active = in0.active = true;
    out0.mps = in0.mps = 64u;
    const char *serial = board_serial();
    set_mac_properties(serial);
    if (!describe(serial)) {
        klog("[Q8B-USB] device description could not be built\n");
        return;
    }
    /* Creates the control request, the device and its functions from DeviceDescription, then registerService. */
    kpi_IOUSBDeviceController_readyForHost(g_self);
    klog("[Q8B-USB] controller registered\n");
    g_hw.ready(); /* the backend reports the cable now: handleUSBCableConnect is what calls goOnBus */
    watch_function();
}

bool load_family() noexcept {
    const int rc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOUSBDeviceFamily");
    const bool ready =
        rc == 0 && *reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOUSBDeviceController) != 0u;
    if (!ready) klog("[Q8B-USB] IOUSBDeviceFamily not loaded (rc=0x%x)\n", rc);
    return ready;
}

} // namespace

void on_cable(bool attached) noexcept {
    run_gated(0u, attached ? 1u : 0u);
}
void on_reset() noexcept {
    run_gated(1u);
}
void on_connect_done(uint32_t speed) noexcept {
    run_gated(2u, speed);
}
void on_setup(const uint8_t setup[8]) noexcept {
    for (int i = 0; i < 8; ++i)
        g_setup[i] = setup[i];
    run_gated(3u);
}
void on_complete(uint8_t addr, uint32_t actual, bool ok, uint32_t ticket) noexcept {
    run_gated(4u, addr, actual, (static_cast<uintptr_t>(ticket) << 1) | (ok ? 1u : 0u));
}

bool register_classes() noexcept {
    if (g_meta.vptr) return true;
    void *mod = mod_load_begin("com.apple.driver.FairPlayIOKit");
    const bool ok = g_meta.init("MalumQ8BUSBDevice", &kpi_gMetaClass_IOUSBDeviceController, kInstanceSize,
                                [](const OSMetaClass *) noexcept -> OSObject * { return nullptr; });
    mod_load_end(mod);
    return ok;
}

void quiesce() noexcept {
    if (__atomic_exchange_n(&g_quiesced, true, __ATOMIC_ACQ_REL) || !g_self || !g_hw.halt) return;
    g_on_bus = false;
    /* the backend latches "stopped" under its own lock: a goOnBus racing this cannot reconnect */
    if (g_hw.halt())
        klog("[Q8B-USB] gadget off the bus (controller halted)\n");
    else
        klog("[Q8B-USB] gadget did not halt in time: core soft reset to stop its DMA\n");
}

bool start(const UsbHw &hw) noexcept {
    if (g_self) return true;
    if (!g_ep && !(g_ep = kheap::array<Ep>(32))) return false;
    if (!load_family() || !register_classes()) return false;
    g_hw = hw;
    g_vptr = clone_vtable(kpi_vtable_IOUSBDeviceController, kpi::kVtableSlotsIOUSBDeviceController);
    g_self = kpi_IOMallocData(kInstanceSize);
    if (!g_vptr || !g_self) {
        g_self = nullptr;
        return false;
    }
    install_hooks();
    kpi_bzero(g_self, kInstanceSize);
    kpi_IOUSBDeviceController_ctor(g_self, g_meta.as_meta());
    install_vptr(g_self, g_vptr);
    kpi_OSMetaClass_instanceConstructed(g_meta.as_meta());
    if (!vcall<bool>(g_self, kpi::kSlotInitDict, static_cast<OSDictionary *>(nullptr))) {
        klog("[Q8B-USB] IOUSBDeviceController::init failed\n");
        g_self = nullptr;
        return false;
    }
    kpi_IORegistryEntry_setName(g_self, "MalumQ8BUSBDevice", nullptr);
    kpi_IORegistryEntry_setPropStr(g_self, "IOClass", "MalumQ8BUSBDevice");
    (void)kpi_IOCreateThread(start_thread, nullptr);
    return true;
}

} // namespace malum::usbdev_q8b
