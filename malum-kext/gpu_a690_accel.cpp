#include "gpu_a690_accel.hpp"
#include "gpu_a690_clock.hpp"

#include "placement_new.hpp"

#include "gpu_a690_queue.hpp"
#include "gpu_a690_screen.hpp"
#include "gpu_a690_service.hpp"
#include "gpu_a690_uc.hpp"
#include "iomfb_pi5.hpp"
#include "malum_platform.hpp"
#include "q8b_devtree.hpp"
#include "q8b_thermal_kext.hpp"
#include "request_memory.hpp"
#include "vma2_kpi.hpp"

namespace malum::gpu_a690_accel {

namespace {

inline constexpr uint32_t kSvcInstanceSize = 0x400u, kUcInstanceSize = 0x200u;
/* our per-client state inside the user client instance, past IOUserClient's fields (as the Pi5 one) */
inline constexpr uint32_t kUcStateOffset = 0x180u;
inline constexpr IOOptionBits kIOMapWriteCombineCache = 0x400u;

struct UcState {
    uint32_t client;
    uint32_t open;
    /* Whose surfaces it may import. Referenced while open: the connection's port can be sent to another process,
     * and the client then outlives the process that opened it. */
    task_t task;
};
static_assert(kUcStateOffset + sizeof(UcState) <= kUcInstanceSize);
UcState &uc_state(void *self) noexcept {
    return *reinterpret_cast<UcState *>(static_cast<uint8_t *>(self) + kUcStateOffset);
}

IOLock *g_lock;
/* who owned each service client slot (kept after close until the slot is reused, so a culprit that already
 * closed is still found by its generation-tagged handle), and the processes a declared hang named as culprit:
 * they may not reconnect. A process is its proc_uniqueid (never reused while the system runs; newUserClient
 * runs in the opening process). The 8-entry list forgets its oldest culprit. */
struct SlotOwner {
    uint32_t client;
    uint64_t proc; /* proc_uniqueid; 0: none */
};
SlotOwner g_owner[a690svc::kMaxClients];
inline constexpr uint32_t kBannedTasks = 8;
uint64_t g_banned[kBannedTasks];
uint32_t g_nbanned;

SlotOwner &owner_of(uint32_t client) noexcept { return g_owner[((client & 0xffffu) - 1u) % a690svc::kMaxClients]; }
bool proc_banned(uint64_t id) noexcept {
    for (uint64_t b : g_banned)
        if (b && b == id) return true;
    return false;
}
uint64_t caller_proc() noexcept {
    void *p = kpi_current_proc();
    return p ? kpi_proc_uniqueid(p) : 0;
}
gpu_spike::Handoff g_h;
a690queue::Queue *g_queue;
a690svc::Service *g_svc;

/* ---- client page tables: 64 KiB uncached chunks of 16 tables, allocated on demand ---- */
inline constexpr uint32_t kChunkBytes = 0x10000u, kTablesPerChunk = 16u, kMaxChunks = 256u;
struct Chunk {
    platform::UncachedDmaRegion r;
    uint32_t used; /* bit i: table i in use */
};
Chunk *g_chunks; /* kMaxChunks, from IOMallocData (the kext's RW segment has no room) */
uint32_t g_nchunks;

void zero_table(uint64_t *t) noexcept {
    volatile uint64_t *v = t; /* device-type mapping: plain aligned stores only */
    for (uint32_t i = 0; i < 512u; ++i) v[i] = 0;
}

uint64_t *table_alloc(void *, uint64_t *phys) noexcept {
    for (uint32_t c = 0;; ++c) {
        if (c == g_nchunks) {
            if (g_nchunks == kMaxChunks || !g_chunks[c].r.alloc(kChunkBytes)) return nullptr;
            g_chunks[c].used = 0;
            ++g_nchunks;
        }
        Chunk &k = g_chunks[c];
        if (k.used == (1u << kTablesPerChunk) - 1u) continue;
        uint32_t i = 0;
        while (k.used & (1u << i)) ++i;
        k.used |= 1u << i;
        auto *t = reinterpret_cast<uint64_t *>(k.r.uncached_va + i * 4096u);
        zero_table(t);
        *phys = k.r.phys + i * 4096u;
        return t;
    }
}

Chunk *chunk_of(uint64_t phys, uint32_t &index) noexcept {
    for (uint32_t c = 0; c < g_nchunks; ++c)
        if (phys >= g_chunks[c].r.phys && phys - g_chunks[c].r.phys < kChunkBytes) {
            index = uint32_t((phys - g_chunks[c].r.phys) / 4096u);
            return &g_chunks[c];
        }
    return nullptr;
}

void table_free(void *, uint64_t phys) noexcept {
    uint32_t i = 0;
    if (Chunk *k = chunk_of(phys, i)) k->used &= ~(1u << i);
}

uint64_t *table_va(void *, uint64_t phys) noexcept {
    uint32_t i = 0;
    Chunk *k = chunk_of(phys & ~0xfffull, i);
    return k ? reinterpret_cast<uint64_t *>(k->r.uncached_va + i * 4096u) : nullptr;
}

int smmu_flush(void *, int bank) noexcept { return g_h.flush(g_h.ctx, bank); }
void barrier(void *) noexcept { platform::dsb_sy(); }

/* ---- buffer backings: wired IOBufferMemoryDescriptors; the cookie is the descriptor ---- */
IOMemoryDescriptor *md_of(uint64_t cookie) noexcept { return reinterpret_cast<IOMemoryDescriptor *>(cookie); }

uint64_t mem_alloc(void *, uint64_t bytes, bool cached) noexcept {
    if (bytes == 0 || bytes > a690vm::kMaxBoBytes) return 0;
    /* The cache mode belongs to the memory itself: IOKit takes a user mapping's mode from the caller's flags, not
     * from clientMemoryForType's options, and the GPU does not see the CPU's caches (board, 2026-12-23: the CP
     * found no valid command in a client's IB). */
    auto *buf = kpi_IOBufferMemoryDescriptor_withOptions(kIOMemoryKernelUserShared | kIODirectionInOut |
                                                             (cached ? 0u : kIOMapWriteCombineCache),
                                                         size_t(bytes), 4096u);
    if (!buf) return 0;
    auto *md = reinterpret_cast<IOMemoryDescriptor *>(buf);
    if (kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) != kIOReturnSuccess) {
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(buf));
        return 0;
    }
    if (void *va = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(buf)) {
        mem_zero(va, size_t(bytes));
        cpu_cache_clean_inv(va, size_t(bytes)); /* the GPU and a write-combined client map see the zeros */
    }
    return reinterpret_cast<uint64_t>(md);
}

IOMemoryDescriptor *g_screen; /* the firmware's framebuffer (open_screen) */
uint32_t g_screen_users;      /* buffers that are it; under the service's lock, as all of these calls */

void mem_free(void *, uint64_t cookie) noexcept {
    IOMemoryDescriptor *md = md_of(cookie);
    if (md == g_screen && g_screen_users && --g_screen_users == 0u) display::iomfb::set_client_draws(false);
    kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(md)); /* a client mapping keeps its own reference */
}

uint64_t mem_phys(void *, uint64_t cookie, uint64_t off) noexcept {
    IOByteCount len = 0;
    return kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(md_of(cookie), off, &len, 0u);
}

/* The task of the call being served (set and used under the lock); none if another process than the client's opener
 * calls, which imports no surfaces in the opener's name. */
task_t g_call_task;

IOSurfaceRoot *surface_root() noexcept {
    static IOSurfaceRoot *root = nullptr;
    if (root) return root;
    OSDictionary *match = kpi_IOService_serviceMatching("IOSurfaceRoot", nullptr);
    if (!match) return nullptr;
    root = reinterpret_cast<IOSurfaceRoot *>(kpi_IOService_copyMatchingService(match));
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(match));
    return root;
}

/* Why a surface was refused: the client only sees "not found". The first few, since a desktop asks again per draw. */
uint64_t surface_refused(uint32_t surface, const char *why) noexcept {
    static uint32_t notes = 0;
    if (notes < 8u) {
        ++notes;
        klog("[Q8B-GPU] surface %u not imported: %s\n", surface, why);
    }
    return 0;
}

bool g_coherent; /* not with boot-arg malum_gpu_coherent=0: the GPU sees the CPU's caches of surfaces */
bool g_screen_wanted; /* boot-arg malum_gpu_screen=1: WindowServer may draw on the screen with the GPU */

/* The firmware's framebuffer (/chosen/malum-fb) as one memory descriptor, made once; each open takes a reference and
 * a wiring, which mem_free gives back. The CPU's caches need nothing: it is mapped write-combined everywhere. */
uint64_t open_screen(uint64_t *size) noexcept {
    char name[32]{};
    kpi_proc_selfname(name, sizeof(name));
    if (!a690screen::may_import(g_screen_wanted, kpi_kauth_getuid(), name))
        return surface_refused(a690svc::kScreenSurface, "not for this process (boot-arg malum_gpu_screen)");
    IOMemoryDescriptor *&md = g_screen;
    static uint64_t md_bytes = 0;
    if (!md) {
        uint64_t reg[2] = {};
        uint32_t stride = 0, width = 0, height = 0, depth = 0;
        const char *node = "/chosen/malum-fb";
        if (!q8b_devtree::read_property(node, "reg", reg, sizeof(reg)) ||
            !q8b_devtree::read_property(node, "stride", &stride, 4u) ||
            !q8b_devtree::read_property(node, "width", &width, 4u) ||
            !q8b_devtree::read_property(node, "height", &height, 4u) ||
            !q8b_devtree::read_property(node, "depth", &depth, 4u))
            return surface_refused(a690svc::kScreenSurface, "no /chosen/malum-fb");
        md_bytes = a690screen::bytes(reg[0], reg[1], width, height, stride, depth);
        if (!md_bytes || md_bytes > a690vm::kMaxBoBytes)
            return surface_refused(a690svc::kScreenSurface, "framebuffer layout");
        md = kpi_IOMemoryDescriptor_withPhysicalAddress(reg[0], md_bytes, kIODirectionInOut);
        if (!md) return surface_refused(a690svc::kScreenSurface, "no descriptor");
        klog("[Q8B-GPU] screen %ux%u, stride %u: given to %s\n", width, height, stride, name);
    }
    if (kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) != kIOReturnSuccess)
        return surface_refused(a690svc::kScreenSurface, "not wired");
    kpi_OSObject_retain(reinterpret_cast<const OSObject *>(md));
    if (g_screen_users++ == 0u) display::iomfb::set_client_draws(true);
    *size = md_bytes;
    return reinterpret_cast<uint64_t>(md);
}

/* The surface's memory descriptor, wired and retained, so mem_free gives it back like one of ours. The lookup checks
 * that the task may use the surface. Dirty lines go out once; from then on the client orders the caches. */
uint64_t open_surface(void *, uint32_t, uint32_t surface, uint64_t *size) noexcept {
    if (!g_call_task) return surface_refused(surface, "the caller is not the client's opener");
    if (surface == a690svc::kScreenSurface) return open_screen(size);
    IOSurfaceRoot *root = surface_root();
    if (!root) return surface_refused(surface, "no IOSurfaceRoot");
    IOSurface *s = kpi_IOSurfaceRoot_lookupSurface(root, surface, g_call_task);
    if (!s) return surface_refused(surface, "unknown to the client's task");
    IOMemoryDescriptor *md = kpi_IOSurface_getMemoryDescriptor(s);
    /* wiring it and looking up its pages is only valid for this type: for any other the kernel panics */
    const bool general = md && request_memory::is_general(md);
    const uint64_t bytes = general ? kpi_IOMemoryDescriptor_getLength(md) : 0;
    const char *why = !md ? "no memory" : !general ? "memory of another type" : nullptr;
    uint64_t cookie = 0;
    if (!why && (bytes == 0 || bytes > a690vm::kMaxBoBytes)) why = "size";
    if (!why && kpi_IOGeneralMemoryDescriptor_prepare(md, kIODirectionInOut) != kIOReturnSuccess) why = "not wired";
    if (!why) {
        if (IOMemoryMap *map = kpi_IOMemoryDescriptor_map(md, 0u)) {
            if (void *va = reinterpret_cast<void *>(kpi_IOMemoryMap_getVirtualAddress(map))) {
                cpu_cache_clean_inv(va, size_t(bytes));
                kpi_OSObject_retain(reinterpret_cast<const OSObject *>(md));
                cookie = reinterpret_cast<uint64_t>(md);
                *size = bytes;
            }
            kpi_OSObject_release(reinterpret_cast<const OSObject *>(map));
        }
        if (cookie == 0) {
            kpi_IOGeneralMemoryDescriptor_complete(md, kIODirectionInOut);
            why = "not mapped";
        }
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(s));
    return why ? surface_refused(surface, why) : cookie;
}

void *obj_alloc(void *, size_t n) noexcept {
    void *p = kpi_IOMallocData(n);
    if (p) mem_zero(p, n);
    return p;
}
void obj_free(void *, void *p, size_t n) noexcept { kpi_IOFreeData(p, n); }

bool g_reset_failed; /* a GPU reset did not bring the GPU back: it stays stopped until a reboot */
GpuClock g_clock;

void clock_to(bool low) noexcept {
    const int rc = g_h.clock(g_h.ctx, low);
    g_clock.voted(low, rc == 0);
    if (rc != 0) klog("[Q8B-GPU] the GMU did not take the %s clock (err %d): it stays as it is\n", low ? "idle" : "full", rc);
}

/* Every submission comes through here with the lock held: full clock first. */
void q_kick(void *, uint32_t wptr) noexcept {
    if (g_clock.need_full()) clock_to(false);
    g_h.kick(g_h.ctx, wptr);
}

void clock_thread(void *) noexcept {
    for (;;) {
        kpi_IOSleep(GpuClock::kPollMs);
        kpi_IOLockLock(g_lock);
        const bool idle = !g_queue->dead() && !g_reset_failed && g_queue->idle();
        if (g_clock.poll(idle, g_queue->completed())) clock_to(true);
        kpi_IOLockUnlock(g_lock);
    }
}
uint64_t q_now(void *) noexcept { return now_usec(); }
void q_delay(void *, uint32_t us) noexcept { kpi_IODelay(us); }
int q_set_ttbr0(void *, uint64_t table) noexcept { return g_h.set_ttbr0(g_h.ctx, table); }

bool g_cp_switch;    /* the CP switches tables (the SCM aperture was granted) */
/* boot-arg malum_gpu_recover=1. Off by default: on the board (2026-12-23) stopping a hung GPU reset the SoC into its
 * crash-dump mode, so a hung GPU is reported and left alone, submissions stay stopped until a reboot. */
bool g_reset_wanted;
bool g_root_only; /* boot-arg malum_gpu_root=1: only root may open the GPU, for tests without WindowServer */
bool scm_gpu_aperture() noexcept;

/* With the lock held, after a declared hang: the GPU reset (a690svc reset_begin/reset_done around the spike's
 * recover). Everything outstanding is lost (kIo), the fault count tells Turnip its device is lost. The reset
 * holds the lock for its whole (bounded) run: every client call waits, which a stopped GPU makes them do anyway.
 * A reset that fails is final; one more within the revive window is refused (Service::may_reset). */
void try_reset() noexcept {
    if (!g_reset_wanted || g_reset_failed || !g_h.recover || !g_svc->may_reset()) return;
    const uint32_t keep = g_svc->reset_begin();
    klog("[Q8B-GPU] GPU reset: work after fence %u is lost\n", g_queue->completed());
    int rc = g_h.recover(g_h.ctx, keep);
    /* Linux asks TrustZone for the aperture on every hw_init; the CP switch needs it again after a CX collapse */
    if (rc == 0 && g_cp_switch && !scm_gpu_aperture()) rc = -5;
    if (rc != 0) {
        g_reset_failed = true;
        klog("[Q8B-GPU] GPU reset failed (err %d): submissions stay stopped until a reboot\n", rc);
        return;
    }
    g_svc->reset_done();
    g_clock.restarted();
    klog("[Q8B-GPU] GPU reset done: submissions resumed from fence %u\n", keep + 1u);
}

/* With the lock held: lets the service's watchdog look at fence progress, logs a hang it declared, and resets
 * the GPU after one. */
void tick() noexcept {
    const bool was_dead = g_queue->dead();
    g_svc->watchdog(now_usec());
    if (!was_dead && g_queue->dead() && g_svc->culprit())
        for (const SlotOwner &o : g_owner)
            if (o.proc && o.client == g_svc->culprit() && !proc_banned(o.proc))
                g_banned[g_nbanned++ % kBannedTasks] = o.proc;
    if (!was_dead && g_queue->dead()) {
        klog("[Q8B-GPU] no fence progress for %u ms with work queued (client 0x%x): GPU declared hung, submissions "
             "stopped%s\n",
             a690svc::kHangUs / 1000u, g_svc->culprit(), g_reset_wanted ? "" : " until a reboot");
        if (g_h.report) g_h.report(g_h.ctx);
    }
    if (was_dead && !g_queue->dead()) klog("[Q8B-GPU] the hung job finished after all: submissions resumed\n");
    if (g_queue->dead()) try_reset();
}

/* WAIT's sleep with the lock dropped: spins for the first 2 ms (short jobs), then sleeps 1 ms at a time. */
uint32_t sleep_unlocked(void *ctx, uint32_t us) noexcept {
    uint32_t &spun = *static_cast<uint32_t *>(ctx);
    kpi_IOLockUnlock(g_lock);
    uint32_t slept = us;
    if (spun < 2000u) {
        kpi_IODelay(us);
        spun += us;
    } else {
        kpi_IOSleep(1u);
        slept = 1000u;
    }
    kpi_IOLockLock(g_lock);
    tick();
    return slept;
}

/* ---- IOAccelA690UserClient ---- */
CustomMetaClass g_svc_meta{};
CustomMetaClass g_uc_meta{};
uint64_t *g_svc_vptr;
uint64_t *g_uc_vptr;
using DtorFn = void (*)(void *);
DtorFn g_uc_base_dtor;

const OSMetaClass *uc_getMetaClass(const void *) noexcept { return g_uc_meta.as_meta(); }
OSObject *no_alloc(const OSMetaClass *) noexcept { return nullptr; }

void uc_close_client(void *self) noexcept {
    kpi_IOLockLock(g_lock);
    UcState &st = uc_state(self);
    task_t task = nullptr;
    if (st.open) {
        const int rc = g_svc->close(st.client); /* the client is gone either way (a zombie until idle) */
        if (rc != a690svc::kOk) klog("[Q8B-GPU] client %u closed with %d (retired later)\n", st.client, rc);
        st.open = 0;
        task = st.task;
        st.task = nullptr;
    }
    kpi_IOLockUnlock(g_lock);
    if (task) kpi_task_deallocate(task); /* may be the last one, which tears the task down: not under the lock */
}

void uc_dtor_d1(void *self) noexcept {
    uc_close_client(self);
    if (g_uc_base_dtor) g_uc_base_dtor(self);
}
void uc_dtor_d0(void *self) noexcept {
    uc_dtor_d1(self);
    kpi_IOFreeData(self, kUcInstanceSize);
}

IOReturn uc_clientClose(void *self) noexcept {
    uc_close_client(self);
    kpi_IOService_terminate(static_cast<IOService *>(self), 0u);
    return kIOReturnSuccess;
}

IOReturn uc_clientMemoryForType(void *self, uint32_t type, IOOptionBits *options,
                                IOMemoryDescriptor **memory) noexcept {
    if (!memory) return kIOReturnBadArgument;
    kpi_IOLockLock(g_lock);
    const UcState &st = uc_state(self);
    a690vm::BoInfo bi{};
    const int rc = st.open ? g_svc->gem_info(st.client, type, bi) : a690svc::kNoEnt;
    if (rc == a690svc::kOk) {
        IOMemoryDescriptor *md = md_of(bi.cookie);
        kpi_OSObject_retain(reinterpret_cast<const OSObject *>(md));
        *memory = md;
        if (options) *options = (bi.flags & a690vm::kBoCpuCached) ? 0u : kIOMapWriteCombineCache;
    }
    kpi_IOLockUnlock(g_lock);
    return IOReturn(a690uc::to_ioreturn(rc));
}

a690uc::LogLimit g_log_limit;

/* One line, rate-limited, for a refused submission or a failed wait. With the lock held. */
void log_refusal(uint32_t selector, uint32_t client, int rc, uint64_t timeout_us) noexcept {
    uint32_t dropped = 0;
    if (!a690uc::worth_logging(selector, rc, timeout_us) || !g_log_limit.allow(now_usec(), dropped)) return;
    char name[32] = {};
    kpi_proc_selfname(name, static_cast<int>(sizeof(name)));
    const a690svc::State st = g_svc->state(client);
    klog("[Q8B-GPU] %s refused: client 0x%x (%s) rc %d; fence done %u of %u, ring %u words free, client has %u "
         "out, %u in line%s (%u lines dropped)\n",
         selector == a690uc::kSubmit ? "submit" : "wait", client, name, rc, st.completed, st.issued, st.space,
         st.outstanding, st.waiting, st.dead ? ", queue stopped" : "", dropped);
}

inline constexpr uint32_t kThermalDelayMs = 8;

IOReturn uc_externalMethod(void *self, uint32_t selector, IOExternalMethodArguments *args,
                           IOExternalMethodDispatch *, OSObject *, void *) noexcept {
    if (!args || args->structureInputDescriptor) return kIOReturnBadArgument; /* submits fit inline */
    /* GPU zones hot (thermal guard): each submission waits first, lock not held, so the GPU gets idle time */
    if (selector == a690uc::kSubmit && q8b_thermal_kext::gpu_hot()) kpi_IOSleep(kThermalDelayMs);
    uint32_t spun = 0;
    a690uc::Call c{selector,        args->scalarInput,         args->scalarInputCount,
                   args->scalarOutput, args->scalarOutputCount, args->structureInput,
                   args->structureInputSize, &spun,             sleep_unlocked};
    kpi_IOLockLock(g_lock);
    tick();
    const UcState &st = uc_state(self);
    /* an import does not sleep, so no other call replaces it before its use */
    const uint64_t proc = selector == a690uc::kGemImport && st.open ? caller_proc() : 0;
    const SlotOwner &owner = owner_of(st.client);
    g_call_task = proc && owner.client == st.client && owner.proc == proc ? st.task : nullptr;
    const int rc = st.open ? a690uc::dispatch(*g_svc, st.client, c) : a690svc::kNoEnt;
    g_call_task = nullptr;
    const bool timed = selector == a690uc::kWait && c.nin == 2 && c.in;
    log_refusal(selector, st.client, rc, timed ? c.in[1] : 0);
    kpi_IOLockUnlock(g_lock);
    args->scalarOutputCount = c.nout;
    return IOReturn(a690uc::to_ioreturn(rc));
}

/* ---- MalumA690Accelerator ---- */
bool g_ready = false; /* clients can be opened */
const OSMetaClass *svc_getMetaClass(const void *) noexcept { return g_svc_meta.as_meta(); }
void dtor_noop(void *) noexcept {}

IOReturn svc_newUserClient5(void *self, task_t task, void *security, uint32_t type, OSDictionary *props,
                            IOUserClient **handler) noexcept {
    if (!handler) return kIOReturnBadArgument;
    const uint32_t uid = kpi_kauth_getuid();
    if (g_root_only && uid != 0) return kIOReturnNotPrivileged;
    void *mem = kpi_IOMallocData(kUcInstanceSize);
    if (!mem) return kIOReturnNoMemory;
    mem_zero(mem, kUcInstanceSize);
    kpi_IOUserClient_ctor(mem, g_uc_meta.as_meta());
    install_vptr(mem, g_uc_vptr);
    kpi_OSMetaClass_instanceConstructed(g_uc_meta.as_meta());
    auto *uc = static_cast<IOService *>(mem);
    IOReturn rc = kIOReturnError;
    if (kpi_IOUserClient_initWithTask4(mem, task, security, type, props)) {
        kpi_IOLockLock(g_lock);
        uint32_t client = 0;
        const uint64_t proc = caller_proc();
        /* no new client on a GPU whose reset failed (it stays stopped until a reboot) */
        const int orc = proc_banned(proc) || g_reset_failed ? a690svc::kIo : g_svc->open(client, proc);
        if (orc == a690svc::kOk) {
            kpi_task_reference(task);
            uc_state(mem) = UcState{client, 1u, task};
            owner_of(client) = SlotOwner{client, proc};
        }
        kpi_IOLockUnlock(g_lock);
        char name[33] = {};
        kpi_proc_selfname(name, sizeof(name));
        klog("[Q8B-GPU] client 0x%x opened by %s (uid %u, rc %d)\n", client, name, uid, orc);
        rc = IOReturn(a690uc::to_ioreturn(orc));
    }
    if (rc == kIOReturnSuccess && kpi_IOService_attach(uc, static_cast<IOService *>(self)) &&
        kpi_IOService_start(uc, static_cast<IOService *>(self))) {
        *handler = static_cast<IOUserClient *>(mem);
        return kIOReturnSuccess;
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(mem)); /* the dtor closes an opened client */
    return rc == kIOReturnSuccess ? kIOReturnError : rc;
}

IOReturn svc_newUserClient4(void *self, task_t task, void *security, uint32_t type,
                            IOUserClient **handler) noexcept {
    return svc_newUserClient5(self, task, security, type, nullptr, handler);
}

/* ---- the SCM GPU SMMU aperture (Linux adreno_hw_init: qcom_scm_set_gpu_smmu_aperture(0)); the Q8B EL2 stub
 * passes exactly these two SMCs on to TrustZone (malum-xlate/q8b/q8b_scm.h has the encoding and its source) */
inline constexpr uint64_t kScmIsAvail = 0x42000601ull, kScmGpuAperture = 0x42000c1bull,
                          kScmApertureQuery = 0x02000c1bull;

uint64_t smc6(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t *r1) noexcept {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    register uint64_t x4 __asm__("x4") = a4;
    register uint64_t x5 __asm__("x5") = a5;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5) : : "memory");
    if (r1) *r1 = x1;
    return x0;
}

/* True once TrustZone took the aperture for context bank 0: then the CP may switch tables on the ring. */
bool scm_gpu_aperture() noexcept {
    uint64_t avail = 0;
    const uint64_t q = smc6(kScmIsAvail, 1, kScmApertureQuery, 0, 0, 0, &avail);
    if (q != 0 || avail == 0) {
        klog("[Q8B-GPU] SCM aperture call not available (rc 0x%llx, answer %llu)\n",
             static_cast<unsigned long long>(q), static_cast<unsigned long long>(avail));
        return false;
    }
    const uint64_t rc = smc6(kScmGpuAperture, 4, 0xffff0000ull, 0xffffffffull, 0xffffffffull, 0xffffffffull, nullptr);
    klog("[Q8B-GPU] SCM GPU SMMU aperture (context bank 0): rc 0x%llx\n", static_cast<unsigned long long>(rc));
    return rc == 0;
}

bool build_service(bool cp_switch) noexcept {
    g_lock = kpi_IOLockAlloc();
    g_chunks = static_cast<Chunk *>(obj_alloc(nullptr, sizeof(Chunk) * kMaxChunks));
    void *qmem = obj_alloc(nullptr, sizeof(a690queue::Queue));
    void *smem = obj_alloc(nullptr, sizeof(a690svc::Service));
    if (!g_lock || !g_chunks || !qmem || !smem) return false;
    for (uint32_t i = 0; i < kMaxChunks; ++i) new (&g_chunks[i]) Chunk{};
    g_queue = new (qmem) a690queue::Queue(*g_h.ring, g_h.fence, g_h.fence_iova, g_h.info_iova, g_h.user_table,
                                          a690queue::Env{nullptr, q_kick, q_now, q_delay,
                                                         cp_switch ? nullptr : q_set_ttbr0});
    g_svc = new (smem) a690svc::Service(*g_queue,
                                        gpu_smmu::Env{nullptr, table_alloc, table_free, table_va, smmu_flush, barrier},
                                        a690vm::MemEnv{nullptr, mem_alloc, mem_free, mem_phys, open_surface, g_coherent},
                                        a690svc::ObjEnv{nullptr, obj_alloc, obj_free});
    return true;
}

} // namespace

IOReturn open_client(IOService *provider, task_t task, void *security, OSDictionary *props,
                     IOUserClient **handler) noexcept {
    if (!__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE)) return kIOReturnUnsupported;
    return svc_newUserClient5(provider, task, security, 0u, props, handler);
}

bool start(const gpu_spike::Handoff &h) noexcept {
    if (g_svc || !h.ring || !h.fence || !h.flush || !h.set_ttbr0 || !h.kick) return false;
    g_h = h;
    int want_cp = 0;
    (void)kpi_PE_parse_boot_argn("malum_gpu_cp_switch", &want_cp, sizeof(want_cp));
    int want_reset = 0, root_only = 0;
    (void)kpi_PE_parse_boot_argn("malum_gpu_recover", &want_reset, sizeof(want_reset));
    (void)kpi_PE_parse_boot_argn("malum_gpu_root", &root_only, sizeof(root_only));
    int screen = 0;
    (void)kpi_PE_parse_boot_argn("malum_gpu_screen", &screen, sizeof(screen));
    g_screen_wanted = screen == 1;
    int coherent = 1;
    (void)kpi_PE_parse_boot_argn("malum_gpu_coherent", &coherent, sizeof(coherent));
    g_coherent = coherent != 0;
    g_reset_wanted = want_reset == 1;
    g_root_only = root_only == 1;
    const bool cp_switch = want_cp == 1 && scm_gpu_aperture();
    g_cp_switch = cp_switch;
    klog("[Q8B-GPU] client table switches by the %s\n", cp_switch ? "CP on the ring" : "CPU with the GPU idle");
    if (!build_service(cp_switch)) {
        klog("[Q8B-GPU] accelerator: out of memory\n");
        return false;
    }
    void *mod = mod_load_begin("com.apple.driver.FairPlayIOKit");
    /* Named as the Pi 5's (IOAccelV3DUserClient). Sandboxes go by the provider's class instead: open_client */
    const bool metas = g_uc_meta.init("IOAccelA690UserClient", &kpi_gMetaClass_IOUserClient, kUcInstanceSize,
                                      no_alloc) &&
                       g_svc_meta.init("MalumA690Accelerator", &kpi_gMetaClass_IOService, kSvcInstanceSize,
                                       no_alloc);
    mod_load_end(mod);
    g_uc_vptr = metas ? clone_vtable(kpi_vtable_IOUserClient, kpi::kVtableSlotsIOUserClient) : nullptr;
    g_svc_vptr = metas ? clone_vtable(kpi_vtable_IOService, kpi::kVtableSlotsIOService) : nullptr;
    void *inst = kpi_IOMallocData(kSvcInstanceSize);
    if (!g_uc_vptr || !g_svc_vptr || !inst) {
        klog("[Q8B-GPU] accelerator: class setup failed\n");
        return false;
    }
    g_uc_base_dtor = reinterpret_cast<DtorFn>(g_uc_vptr[kpi::kSlotDtorD1]);
    set_vslot(g_uc_vptr, kpi::kSlotDtorD1, uc_dtor_d1);
    set_vslot(g_uc_vptr, kpi::kSlotDtorD0, uc_dtor_d0);
    set_vslot(g_uc_vptr, kpi::kSlotGetMetaClass, uc_getMetaClass);
    set_vslot(g_uc_vptr, kpi::kSlotUCClientClose, uc_clientClose);
    set_vslot(g_uc_vptr, kpi::kSlotUCClientMemoryForType, uc_clientMemoryForType);
    set_vslot(g_uc_vptr, kpi::kSlotUCExternalMethod, uc_externalMethod);
    set_vslot(g_svc_vptr, kpi::kSlotDtorD1, dtor_noop);
    set_vslot(g_svc_vptr, kpi::kSlotDtorD0, dtor_noop);
    set_vslot(g_svc_vptr, kpi::kSlotGetMetaClass, svc_getMetaClass);
    set_vslot(g_svc_vptr, kpi::kSlotNewUserClient5, svc_newUserClient5);
    set_vslot(g_svc_vptr, kpi::kSlotNewUserClient4, svc_newUserClient4);

    mem_zero(inst, kSvcInstanceSize);
    auto *svc = static_cast<IOService *>(inst);
    kpi_IOService_ctor(svc, g_svc_meta.as_meta());
    install_vptr(svc, g_svc_vptr);
    kpi_OSMetaClass_instanceConstructed(g_svc_meta.as_meta());
    if (!kpi_IOService_init(svc, nullptr)) return false;
    kpi_IORegistryEntry_setName(svc, "MalumA690Accelerator", nullptr);
    kpi_IORegistryEntry_setPropStr(svc, "IOClass", "MalumA690Accelerator");
    kpi_IORegistryEntry_setPropStr(svc, "IOUserClientClass", "IOAccelA690UserClient");
    kpi_IORegistryEntry_setPropStr(svc, "model", "Qualcomm Adreno 690");
    kpi_IORegistryEntry_setPropU64(svc, "malum-gpu-abi", 1ULL, 32u);
    kpi_IORegistryEntry_setPropU64(svc, "gpu-id", a690svc::kGpuId, 32u);
    kpi_IORegistryEntry_setPropU64(svc, "chip-id", a690svc::kChipId, 32u);
    IOService *resources = kpi_IOService_getResourceService();
    if (!resources || !kpi_IOService_attach(svc, resources)) return false;
    kpi_IOService_start(svc, resources);
    __atomic_store_n(&g_ready, true, __ATOMIC_RELEASE);
    kpi_IOService_registerService(svc, 0u);
    klog("[Q8B-GPU] MalumA690Accelerator registered (P3 service, ABI 1)\n");
    int idle_clock = 1;
    (void)kpi_PE_parse_boot_argn("malum_gpu_idle", &idle_clock, sizeof(idle_clock));
    if (idle_clock != 0 && g_h.clock && kpi_IOCreateThread(clock_thread, nullptr) != nullptr)
        klog("[Q8B-GPU] 270 MHz after %u ms without work\n", GpuClock::kPollMs * GpuClock::kIdlePolls);
    return true;
}

} // namespace malum::gpu_a690_accel
