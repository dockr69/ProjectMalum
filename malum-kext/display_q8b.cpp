/* Q8B display (Stage 3a): the firmware's GOP framebuffer as a CPU-rendered macOS desktop.
 *
 * No mode setting: the resolution is whatever UEFI left on the DisplayPort. The firmware keeps scanning the
 * buffer out after ExitBootServices or it does not (gate G6); the kext cannot tell, so it logs the first word
 * before and after a test write to show that the buffer is live memory, and only a person can confirm what
 * the monitor shows. There is no vsync source and no blanking control, so iomfb_pi5 paces frames by the
 * clock at 60 Hz. The DP controllers are dma-coherent masters reading normal memory; the buffer is mapped
 * write-combined, as on the Pi.
 */

#include "display_q8b.hpp"
#include "iomfb_pi5.hpp"
#include "q8b_devtree.hpp"
#include "vma2_kpi.hpp"

namespace malum::display_q8b {

namespace {

constexpr uint32_t kProvInstanceSize = 0x200u;
constexpr uint32_t kIOMapWriteCombineCache = 0x400u;
constexpr uint32_t kDpi = 96u; /* no EDID: the physical size is an estimate */

struct Gop {
    uint64_t base, size;
    uint32_t stride, width, height, depth;
};

CustomMetaClass g_prov_meta{};
uint64_t *g_prov_vptr = nullptr;
void *g_prov_inst = nullptr;
IOService *g_boot_fb = nullptr;
IOService *g_mfb = nullptr;

const OSMetaClass *prov_getMetaClass(const void *) noexcept {
    return g_prov_meta.as_meta();
}
OSObject *meta_alloc_null(const OSMetaClass *) noexcept {
    return nullptr;
}
void dtor_noop(void *) noexcept {}

template <typename Ret, typename... Args> Ret vcall(void *obj, uint32_t slot, Args... args) noexcept {
    auto *vt = *reinterpret_cast<uint64_t **>(obj);
    using Fn = Ret (*)(void *, Args...);
    return reinterpret_cast<Fn>(vt[slot])(obj, args...);
}

bool read_gop(Gop &g) noexcept {
    uint64_t reg[2] = {};
    const char *node = "/chosen/malum-fb";
    if (!q8b_devtree::read_property(node, "reg", reg, sizeof(reg))) return false;
    g.base = reg[0];
    g.size = reg[1];
    return q8b_devtree::read_property(node, "stride", &g.stride, 4u) &&
           q8b_devtree::read_property(node, "width", &g.width, 4u) &&
           q8b_devtree::read_property(node, "height", &g.height, 4u) &&
           q8b_devtree::read_property(node, "depth", &g.depth, 4u);
}

const char *unusable(const Gop &g) noexcept {
    if (g.base == 0u || g.width == 0u || g.height == 0u) return "none (headless boot?)";
    if (g.depth != 32u) return "not 32 bpp";
    if (g.stride < g.width * 4u) return "stride below width * 4";
    if (static_cast<uint64_t>(g.stride) * g.height > g.size) return "smaller than stride * height";
    return nullptr;
}

/* The word the firmware left at the first pixel, a test write and its readback, then the original back. */
void log_live_memory(uint8_t *pixels) noexcept {
    auto *word = reinterpret_cast<volatile uint32_t *>(pixels);
    const uint32_t before = *word;
    *word = ~before;
    const uint32_t readback = *word;
    *word = before;
    klog("[Q8B-DISP] framebuffer word 0 = 0x%08x; test write 0x%08x read back 0x%08x (%s)\n", before, ~before,
         readback, readback == ~before ? "live memory" : "NOT memory");
}

bool register_provider_class() noexcept {
    if (g_prov_meta.vptr) return true;
    void *mod = mod_load_begin("com.apple.driver.FairPlayIOKit");
    const bool ok =
        g_prov_meta.init("MalumQ8BDisplay", &kpi_gMetaClass_IOService, kProvInstanceSize, meta_alloc_null);
    mod_load_end(mod);
    return ok;
}

IOService *make_provider(const Gop &g) noexcept {
    const bool meta_ok = register_provider_class();
    g_prov_vptr = meta_ok ? clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService) : nullptr;
    g_prov_inst = g_prov_vptr ? kpi_IOMallocData(kProvInstanceSize) : nullptr;
    if (!g_prov_inst) return nullptr;
    mem_zero(g_prov_inst, kProvInstanceSize);
    set_vslot(g_prov_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_prov_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_prov_vptr, kpi::kSlotGetMetaClass, prov_getMetaClass);
    auto *prov = static_cast<IOService *>(g_prov_inst);
    kpi_IOService_ctor(prov, g_prov_meta.as_meta());
    install_vptr(prov, g_prov_vptr);
    kpi_OSMetaClass_instanceConstructed(g_prov_meta.as_meta());
    if (!kpi_IOService_init(prov, nullptr)) return nullptr;
    kpi_IORegistryEntry_setName(prov, "MalumQ8BDisplay", nullptr);
    kpi_IORegistryEntry_setPropStr(prov, "IOClass", "MalumQ8BDisplay");
    kpi_IORegistryEntry_setPropStr(prov, "device_type", "display");
    kpi_IORegistryEntry_setPropU64(prov, "AAPL,boot-display", 1ULL, 32u);
    kpi_IORegistryEntry_setPropU64(prov, "width", g.width, 32u);
    kpi_IORegistryEntry_setPropU64(prov, "height", g.height, 32u);
    kpi_IORegistryEntry_setPropU64(prov, "stride", g.stride, 32u);
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(prov, resources)) return nullptr;
    kpi_IOService_start(prov, resources);
    kpi_IOService_registerService(prov, 0u);
    return prov;
}

/* Apple's IOBootFramebuffer reads the platform console info, which XNU took from boot_args (filled from the
 * same loader fixups); it is set again here from the DeviceTree so both always agree. */
void attach_boot_framebuffer(IOService *prov, const Gop &g) noexcept {
    IOService *platform = kpi_IOService_getPlatform();
    if (platform) {
        PE_Video vid{};
        vid.v_baseAddr = static_cast<unsigned long>(g.base);
        vid.v_rowBytes = g.stride;
        vid.v_width = g.width;
        vid.v_height = g.height;
        vid.v_depth = g.depth;
        vid.v_display = 1ul; /* kPEGraphicsMode */
        vid.v_length = static_cast<unsigned long>(g.size);
        kpi_IOPlatformExpert_setConsoleInfo(platform, &vid, 1u);
    }
    IOService *fb = kpi_IOBootFramebuffer_alloc(&kpi_gMetaClass_IOBootFramebuffer);
    if (!fb || !kpi_IOService_init(fb, nullptr) || !kpi_IOService_attach(fb, prov)) {
        klog("[Q8B-DISP] IOBootFramebuffer could not be created\n");
        return;
    }
    int32_t score = 0;
    if (kpi_IOBootFramebuffer_probe(fb, prov, &score) && vcall<bool>(fb, kpi::kSlotStart, prov)) {
        kpi_IOService_registerService(fb, 0u);
        g_boot_fb = fb;
        klog("[Q8B-DISP] IOBootFramebuffer attached\n");
    } else {
        klog("[Q8B-DISP] IOBootFramebuffer probe/start failed\n");
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(fb));
    }
}

/* iomfb_pi5 subclasses IOMobileFramebufferLegacy, whose kext is not loaded this early unless something has
 * matched it: until it is, that OSMetaClass is unconstructed and registering a subclass instance panics in
 * OSMetaClass::addInstance (seen under QEMU). display_bcm2712 loads it the same way. */
bool load_mobile_graphics() noexcept {
    const int rc = kpi_OSKextLoadKextWithIdentifier("com.apple.iokit.IOMobileGraphicsFamily");
    const bool ready = rc == 0 && *reinterpret_cast<const volatile uint64_t *>(
                                      &kpi_gMetaClass_IOMobileFramebufferLegacy) != 0u;
    if (!ready) klog("[Q8B-DISP] IOMobileGraphicsFamily not loaded (rc=0x%x): no IOMobileFramebuffer\n", rc);
    return ready;
}

/* IOMobileFramebuffer.framework counts the children of /arm-io whose device_type is display-subsystem before it looks
 * for a framebuffer service. With none, WindowServer runs headless, on a made-up 1920x1080 screen. The Pi has the node
 * in its DeviceTree; here it is published with the screen, so that a boot without one stays headless. */
bool publish_display_node() noexcept {
    IORegistryEntry *parent = kpi_gIODTPlane ? kpi_IOBSDRegistryEntryForDeviceTree("/arm-io") : nullptr;
    if (!parent) return false;
    static const char type[] = "display-subsystem";
    OSData *data = kpi_OSData_withBytes(type, sizeof(type));
    IORegistryEntry *entry = data ? kpi_IORegistryEntry_alloc(&kpi_gMetaClass_IORegistryEntry) : nullptr;
    bool published = false;
    if (entry && kpi_IORegistryEntry_init(entry, nullptr) &&
        kpi_IORegistryEntry_setPropObj(entry, "device_type", reinterpret_cast<OSObject *>(data))) {
        kpi_IORegistryEntry_setName(entry, "disp0", kpi_gIODTPlane);
        published = kpi_IORegistryEntry_attachToParent(entry, parent, kpi_gIODTPlane);
    }
    if (entry) kpi_OSObject_release(reinterpret_cast<const OSObject *>(entry));
    if (data) kpi_OSObject_release(reinterpret_cast<const OSObject *>(data));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(parent));
    return published;
}

} // namespace

bool register_classes() noexcept {
    const bool prov = register_provider_class();
    return display::iomfb::register_class() && prov;
}

bool register_display() noexcept {
    if (g_mfb || g_boot_fb) return true;
    Gop g{};
    const char *why = read_gop(g) ? unusable(g) : "no /chosen/malum-fb in the DeviceTree";
    if (why) {
        klog("[Q8B-DISP] no usable GOP framebuffer: %s\n", why);
        return false;
    }
    klog("[Q8B-DISP] GOP %ux%u stride %u @ 0x%llx\n", g.width, g.height, g.stride, g.base);
    IOMemoryDescriptor *md = kpi_IOMemoryDescriptor_withPhysicalAddress(g.base, g.size, kIODirectionInOut);
    IOMemoryMap *map = md ? kpi_IOMemoryDescriptor_map(md, kIOMapWriteCombineCache) : nullptr;
    auto *pixels = map ? reinterpret_cast<uint8_t *>(kpi_IOMemoryMap_getVirtualAddress(map)) : nullptr;
    IOService *prov = pixels ? make_provider(g) : nullptr;
    if (!prov) {
        klog("[Q8B-DISP] mapping the framebuffer or creating the display provider failed\n");
        return false;
    }
    log_live_memory(pixels);
    attach_boot_framebuffer(prov, g);
    if (!load_mobile_graphics()) return g_boot_fb != nullptr;

    display::iomfb::Scanout so{};
    so.pixels = pixels;
    so.width = g.width;
    so.height = g.height;
    so.stride = g.stride;
    so.frame_bytes = g.stride * g.height;
    so.double_buffered = false;
    so.flip = nullptr;
    so.lock = kpi_IOLockAlloc();
    so.refresh_mhz = 60000u;
    so.width_cm = g.width * 254u / (kDpi * 100u);
    so.height_cm = g.height * 254u / (kDpi * 100u);
    so.manufacturer = "QCM";
    so.product_name = "";
    so.edid = nullptr;
    so.wait_vsync = nullptr;
    so.blank = nullptr;
    g_mfb = display::iomfb::start(prov, so);
    if (!g_mfb)
        klog("[Q8B-DISP] IOMobileFramebuffer service could not be created\n");
    else if (!publish_display_node())
        klog("[Q8B-DISP] /arm-io/disp0 could not be published: WindowServer will be headless\n");
    return g_mfb != nullptr || g_boot_fb != nullptr;
}

} // namespace malum::display_q8b
