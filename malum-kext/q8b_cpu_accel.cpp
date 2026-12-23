/* CPU-only accelerator service for the upstream Metal plug-in on the Q8B; see q8b_cpu_accel.hpp. The class and
 * property names are the ones the Pi 5 accelerator publishes (malum_v3d_service.cpp), so the plug-in finds this
 * one the same way. */
#include "q8b_cpu_accel.hpp"

#include "cpu_accel_proto.hpp"
#include "gpu_a690_accel.hpp"
#include "q8b_devtree.hpp"
#include "v3d_service_class.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_cpu_accel {

namespace {

using v3d_svc::ServiceClass;

inline constexpr uint32_t kSvcInstanceSize = 0x400u, kUcInstanceSize = 0x200u;
inline constexpr IOOptionBits kIOMapWriteCombineCache = 0x400u;

ServiceClass<kSvcInstanceSize> g_accel{};
ServiceClass<kUcInstanceSize> g_clients{};
cpu_accel::Framebuffer g_fb{};
IOMemoryDescriptor *g_fb_md = nullptr;
using DtorFn = void (*)(void *);
DtorFn g_uc_base_dtor = nullptr;

bool read_gop(cpu_accel::Framebuffer &fb) noexcept {
    uint64_t reg[2] = {};
    uint32_t depth = 0;
    const char *node = "/chosen/malum-fb";
    if (!q8b_devtree::read_property(node, "reg", reg, sizeof(reg)) ||
        !q8b_devtree::read_property(node, "stride", &fb.stride, 4u) ||
        !q8b_devtree::read_property(node, "width", &fb.width, 4u) ||
        !q8b_devtree::read_property(node, "height", &fb.height, 4u) ||
        !q8b_devtree::read_property(node, "depth", &depth, 4u) || depth != 32u)
        return false;
    fb.phys = reg[0], fb.size = reg[1], fb.generation = 1;
    return true;
}

bool g_screen_handed_over = false; /* the EL2 screen console was switched off */

/* WindowServer (uid 88) or root may map the framebuffer, as on the Pi 5 */
bool may_scan_out() noexcept {
    const uint32_t uid = kpi_kauth_getuid();
    if (uid == 0u) return true;
    if (uid != 88u) return false;
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    constexpr char expected[] = "WindowServer";
    for (size_t i = 0; i < sizeof(expected); ++i)
        if (name[i] != expected[i]) return false;
    return true;
}

const OSMetaClass *uc_getMetaClass(const void *) noexcept { return g_clients.type.as_meta(); }
const OSMetaClass *svc_getMetaClass(const void *) noexcept { return g_accel.type.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }
void dtor_noop(void *) noexcept {}

void uc_dtor_d1(void *self) noexcept {
    if (g_uc_base_dtor) g_uc_base_dtor(self);
}
void uc_dtor_d0(void *self) noexcept {
    uc_dtor_d1(self);
    kpi_IOFreeData(self, kUcInstanceSize);
}

IOReturn uc_clientClose(void *self) noexcept {
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}

IOReturn uc_clientMemoryForType(void *, uint32_t type, IOOptionBits *options, IOMemoryDescriptor **memory) noexcept {
    if (!memory) return kIOReturnBadArgument;
    uint64_t phys = 0, size = 0;
    const uint32_t rc = cpu_accel::memory_for_type(type, may_scan_out(), g_fb, phys, size);
    if (type == MALUM_FB_PRIMARY) {
        char name[32]{};
        kpi_proc_selfname(name, sizeof(name));
        klog("[Q8B-WSCPU] framebuffer mapping for %s -> 0x%x\n", name, rc);
    }
    if (rc != cpu_accel::kSuccess) return IOReturn(rc);
    if (!g_fb_md) return kIOReturnNoMemory;
    if (!g_screen_handed_over && cpu_accel::desktop_takes_screen(type, rc, kpi_kauth_getuid())) {
        g_screen_handed_over = true;
        register uint64_t x0 __asm__("x0") = cpu_accel::kHvcScreenConsoleOff;
        __asm__ volatile("hvc #0" : "+r"(x0) : : "memory");
        klog("[Q8B-WSCPU] screen console off: WindowServer owns the framebuffer\n");
    }
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(g_fb_md));
    *memory = g_fb_md;
    if (options) *options = kIOMapWriteCombineCache; /* CPU-written frames reach memory without cache upkeep */
    return kIOReturnSuccess;
}

/* the first call of each selector, with its result: where a client such as WindowServer got to */
uint32_t g_seen = 0;
void log_first(uint32_t selector, uint32_t rc) noexcept {
    const uint32_t bit = selector < 32u ? 1u << selector : 1u << 31;
    if (__atomic_fetch_or(&g_seen, bit, __ATOMIC_RELAXED) & bit) return;
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    klog("[Q8B-WSCPU] first selector %u from %s -> 0x%x\n", selector, name, rc);
}

IOReturn uc_externalMethod(void *, uint32_t selector, IOExternalMethodArguments *args, IOExternalMethodDispatch *,
                           OSObject *, void *) noexcept {
    if (!args) return kIOReturnBadArgument;
    cpu_accel::Call c{selector,           args->scalarInput,     args->scalarInputCount, args->scalarOutput,
                      args->scalarOutputCount, args->structureOutput, args->structureOutputSize};
    const uint32_t rc = cpu_accel::dispatch(c, g_fb);
    args->scalarOutputCount = c.nout;
    if (selector == MALUM_GPU_INFO && rc == cpu_accel::kSuccess) args->structureOutputSize = c.struct_out_size;
    log_first(selector, rc);
    return IOReturn(rc);
}

IOReturn svc_newUserClient5(void *self, task_t task, void *security, uint32_t type, OSDictionary *props,
                            IOUserClient **handler) noexcept {
    if (task && handler && type == gpu_a690_accel::kOpenType)
        return gpu_a690_accel::open_client(static_cast<IOService *>(self), task, security, props, handler);
    if (!task || type != 0u) return kIOReturnBadArgument;
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    klog("[Q8B-WSCPU] client opened by %s (uid %u)\n", name, kpi_kauth_getuid());
    return g_clients.open(static_cast<IOService *>(self), handler, [&](IOService *client) {
        return kpi_IOUserClient_initWithTask4(client, task, security, type, props);
    });
}
IOReturn svc_newUserClient4(void *self, task_t task, void *security, uint32_t type, IOUserClient **handler) noexcept {
    return svc_newUserClient5(self, task, security, type, nullptr, handler);
}

struct Base {
    const OSMetaClass *meta;
    const uint64_t *table;
    uint32_t slots;
    decltype(&kpi_IOGPU_ctor) construct;
};

/* IOGPU when IOGPUFamily loads (what Metal enumerates on current macOS), IOAccelerator otherwise */
Base accelerator_base() noexcept {
    const int status = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOGPUFamily");
    if (!status && *reinterpret_cast<const volatile uint64_t *>(&kpi_gMetaClass_IOGPU))
        return {&kpi_gMetaClass_IOGPU, kpi_vtable_IOGPU, kpi::kVtableSlotsIOGPU, kpi_IOGPU_ctor};
    return {&kpi_gMetaClass_IOAccelerator, kpi_vtable_IOAccelerator, kpi::kVtableSlotsIOAccelerator,
            kpi_IOAccelerator_ctor};
}

bool define_classes(const OSMetaClass *base) noexcept {
    void *mod = mod_load_begin("com.apple.driver.FairPlayIOKit");
    const bool ok = g_clients.type.init("IOAccelV3DUserClient", &kpi_gMetaClass_IOUserClient, kUcInstanceSize,
                                        no_alloc) &&
                    g_accel.type.init("MalumV3DAccelerator", base, kSvcInstanceSize, no_alloc);
    mod_load_end(mod);
    return ok && g_clients.prepare(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient, [](uint64_t *m) {
        g_uc_base_dtor = reinterpret_cast<DtorFn>(m[kpi::kSlotDtorD1]);
        set_vslot(m, kpi::kSlotDtorD1, uc_dtor_d1);
        set_vslot(m, kpi::kSlotDtorD0, uc_dtor_d0);
        set_vslot(m, kpi::kSlotGetMetaClass, uc_getMetaClass);
        set_vslot(m, kpi::kSlotUCClientClose, uc_clientClose);
        set_vslot(m, kpi::kSlotUCClientMemoryForType, uc_clientMemoryForType);
        set_vslot(m, kpi::kSlotUCExternalMethod, uc_externalMethod);
    });
}

void describe(IOService *svc) noexcept {
    kpi_IORegistryEntry_setName(svc, "MalumV3DAccelerator", nullptr);
    kpi_IORegistryEntry_setPropStr(svc, "IOClass", "MalumV3DAccelerator");
    kpi_IORegistryEntry_setPropStr(svc, "IOMatchCategory", "IOAccelerator");
    kpi_IORegistryEntry_setPropStr(svc, "IOUserClientClass", "IOAccelV3DUserClient");
    kpi_IORegistryEntry_setPropStr(svc, "MetalPluginName", "MalumV3DMetal");
    kpi_IORegistryEntry_setPropStr(svc, "MetalPluginClassName", "MalumV3DMTLDevice");
    kpi_IORegistryEntry_setPropStr(svc, "model", "Malum CPU compositor (Q8B)");
    kpi_IORegistryEntry_setPropU64(svc, "IOAccelRevision", 2ULL, 32u);
    kpi_IORegistryEntry_setPropU64(svc, "IOAcceleratorTypes", 1ULL, 32u);
    kpi_IORegistryEntry_setPropU64(svc, "GPUCoreCount", cpu_accel::kQpus, 32u);
    kpi_IORegistryEntry_setPropU64(svc, "gpu-core-count", cpu_accel::kQpus, 32u);
}

}  // namespace

bool start_if_requested(bool display) noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_ws_cpu", &on, sizeof(on)) || on != 1) return false;
    if (!display || !read_gop(g_fb)) {
        klog("[Q8B-WSCPU] no GOP framebuffer: CPU accelerator not started\n");
        return false;
    }
    g_fb_md = kpi_IOMemoryDescriptor_withPhysicalAddress(g_fb.phys, g_fb.size, kIODirectionInOut);
    const Base base = accelerator_base();
    if (!g_fb_md || !define_classes(base.meta) ||
        !g_accel.prepare(base.table, base.slots, [](uint64_t *m) {
            set_vslot(m, kpi::kSlotDtorD1, dtor_noop);
            set_vslot(m, kpi::kSlotDtorD0, dtor_noop);
            set_vslot(m, kpi::kSlotGetMetaClass, svc_getMetaClass);
            set_vslot(m, kpi::kSlotNewUserClient4, svc_newUserClient4);
            set_vslot(m, kpi::kSlotNewUserClient5, svc_newUserClient5);
        })) {
        klog("[Q8B-WSCPU] class setup failed\n");
        return false;
    }
    IOService *svc = g_accel.create(base.construct);
    IOService *resources = kpi_IOService_getResourceService();
    if (!svc || !kpi_IOService_init(svc, nullptr) || !resources) return false;
    describe(svc);
    if (!kpi_IOService_attach(svc, resources) || !kpi_IOService_start(svc, resources)) {
        klog("[Q8B-WSCPU] accelerator did not start\n");
        return false;
    }
    kpi_IOService_registerService(svc, 0u);
    klog("[Q8B-WSCPU] MalumV3DAccelerator (CPU only, %s) on the %ux%u GOP framebuffer\n",
         base.meta == &kpi_gMetaClass_IOGPU ? "IOGPU" : "IOAccelerator", g_fb.width, g_fb.height);
    return true;
}

}  // namespace malum::q8b_cpu_accel
