/* The Vulkan device, buffers, memory for a pass's uploads, command buffers */
#include "mvk.h"
#include <stdarg.h>

struct mvk_functions vk;
struct mvk_gpu gpu = {.lock = PTHREAD_MUTEX_INITIALIZER};
static VkPhysicalDevice pd;
static PFN_vkGetPhysicalDeviceFormatProperties2 format_properties;
/* The driver is linked in; this is its only entry point. */
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance, const char *);

int mvk_fail(char *err, size_t err_size, const char *format, ...) {
    va_list a;
    va_start(a, format);
    if (err && err_size) vsnprintf(err, err_size, format, a);
    va_end(a);
    return 0;
}
const struct nir_shader_compiler_options *mf_nir_options(struct mf_device *d) {
    (void)d;
    return air_vk_nir_options(gpu.dev);
}
static bool open_locked(char *err, size_t err_size) {
    static VkInstance inst; /* kept after a failure: the next try goes on with it */
#define INSTANCE(n) const PFN_vk##n n = (PFN_vk##n)vk_icdGetInstanceProcAddr(inst, "vk" #n)
    if (!inst) {
        INSTANCE(CreateInstance);
        const VkApplicationInfo a = {VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
        MVK_TRY(CreateInstance(
                    &(VkInstanceCreateInfo){VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &a},
                    NULL, &inst),
                err, err_size);
    }
    INSTANCE(EnumeratePhysicalDevices);
    INSTANCE(GetPhysicalDeviceFeatures2);
    INSTANCE(GetPhysicalDeviceProperties);
    INSTANCE(GetPhysicalDeviceMemoryProperties);
    INSTANCE(GetDeviceProcAddr);
    INSTANCE(CreateDevice);
    format_properties = (PFN_vkGetPhysicalDeviceFormatProperties2)vk_icdGetInstanceProcAddr(
        inst, "vkGetPhysicalDeviceFormatProperties2");
#undef INSTANCE
    uint32_t n = 1;
    const VkResult found = EnumeratePhysicalDevices(inst, &n, &pd);
    if ((found != VK_SUCCESS && found != VK_INCOMPLETE) || !n) return mvk_fail(err, err_size, "no GPU");
    VkPhysicalDeviceProperties p;
    GetPhysicalDeviceProperties(pd, &p);
    gpu.uniform_align = p.limits.minUniformBufferOffsetAlignment;
    gpu.uniform_range = p.limits.maxUniformBufferRange;
    gpu.tick_ns = p.limits.timestampPeriod;
    gpu.threads =
        p.limits.maxComputeWorkGroupInvocations < 1024 ? p.limits.maxComputeWorkGroupInvocations : 1024;
    gpu.shared_size = p.limits.maxComputeSharedMemorySize;
    memcpy(gpu.group, p.limits.maxComputeWorkGroupSize, sizeof gpu.group);
    memcpy(gpu.groups, p.limits.maxComputeWorkGroupCount, sizeof gpu.groups);
    VkPhysicalDeviceMemoryProperties m;
    GetPhysicalDeviceMemoryProperties(pd, &m);
    /* The plug-in writes and reads buffers directly; memory the CPU caches is the better choice for that. */
    const VkMemoryPropertyFlags seen =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    int best = -1, cached = -1;
    for (uint32_t i = 0; i < m.memoryTypeCount; i++) {
        const VkMemoryPropertyFlags f = m.memoryTypes[i].propertyFlags;
        if ((f & seen) == seen && (best < 0 || f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) best = (int)i;
        if ((f & (seen | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT))
            cached = (int)i;
    }
    if (best < 0) return mvk_fail(err, err_size, "no memory both the CPU and the GPU see");
    gpu.memory_type = (uint32_t)best;
    gpu.surface_type = (uint32_t)(cached < 0 ? best : cached);

    /* everything the driver has: what the back end needs is checked below */
    VkPhysicalDeviceRobustness2FeaturesEXT ro2 = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceMaintenance5FeaturesKHR m5 = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, &ro2};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT dv = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, &m5};
    VkPhysicalDeviceRasterizationOrderAttachmentAccessFeaturesEXT order = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RASTERIZATION_ORDER_ATTACHMENT_ACCESS_FEATURES_EXT, &dv};
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR read = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR, &order};
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &read};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 f = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
    GetPhysicalDeviceFeatures2(pd, &f);
    const struct {
        VkBool32 has;
        const char *name;
    } needs[] = {{ro2.nullDescriptor, "nullDescriptor"},
                 {m5.maintenance5, "maintenance5"},
                 {dv.vertexAttributeInstanceRateDivisor, "vertexAttributeInstanceRateDivisor"},
                 {order.rasterizationOrderColorAttachmentAccess, "rasterizationOrderColorAttachmentAccess"},
                 {read.dynamicRenderingLocalRead, "dynamicRenderingLocalRead"},
                 {f13.dynamicRendering, "dynamicRendering"},
                 {f13.synchronization2, "synchronization2"},
                 {f12.samplerMirrorClampToEdge, "samplerMirrorClampToEdge"},
                 {f.features.dualSrcBlend, "dualSrcBlend"},
                 {f.features.independentBlend, "independentBlend"}};
    for (unsigned i = 0; i < sizeof needs / sizeof *needs; i++)
        if (!needs[i].has) return mvk_fail(err, err_size, "the GPU driver lacks %s", needs[i].name);
    ro2.robustBufferAccess2 = ro2.robustImageAccess2 = VK_FALSE;
    const char *ext[16] = {"VK_EXT_robustness2", "VK_KHR_maintenance5", "VK_EXT_vertex_attribute_divisor",
                           "VK_EXT_rasterization_order_attachment_access",
                           "VK_KHR_dynamic_rendering_local_read"};
    uint32_t exts = 5;
    for (unsigned i = 0; i < mvk_surface_extension_count; i++)
        ext[exts++] = mvk_surface_extensions[i];
    const float priority = 1;
    const VkDeviceQueueCreateInfo q = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
                                       .pQueuePriorities = &priority};
    VkDevice dev;
    MVK_TRY(CreateDevice(pd,
                         &(VkDeviceCreateInfo){VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f, 0, 1, &q, 0, NULL,
                                               exts, ext, NULL},
                         NULL, &dev),
            err, err_size);
#define F(n)                                                                                                 \
    vk.n = (PFN_vk##n)GetDeviceProcAddr(dev, "vk" #n);                                                       \
    if (!vk.n) return mvk_fail(err, err_size, "the GPU driver lacks vk" #n);
    MVK_FUNCTIONS(F)
#undef F
    vk.GetDeviceQueue(dev, 0, 0, &gpu.queue);
    gpu.dev = dev;
    return true;
}
bool mvk_open(char *err, size_t err_size) {
    static char
        refused[160]; /* asked for every buffer: the answer stays, also for a GPU that comes up later */
    pthread_mutex_lock(&gpu.lock);
    const bool ok = gpu.dev || (!refused[0] && open_locked(refused, sizeof refused));
    if (!ok) mvk_fail(err, err_size, "%s", refused);
    pthread_mutex_unlock(&gpu.lock);
    return ok;
}
bool mvk_format_supported(VkFormat f, VkFormatFeatureFlags2 needs) {
    VkFormatProperties3 p3 = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
    VkFormatProperties2 p = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &p3};
    format_properties(pd, f, &p);
    return (p3.optimalTilingFeatures & needs) == needs;
}

bool mvk_format_linear(VkFormat f, VkFormatFeatureFlags2 needs) {
    VkFormatProperties3 p3 = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
    VkFormatProperties2 p = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, &p3};
    format_properties(pd, f, &p);
    return (p3.linearTilingFeatures & needs) == needs;
}

bool mvk_format_fetched(VkFormat f) {
    VkFormatProperties2 p = {VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    format_properties(pd, f, &p);
    return p.formatProperties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT;
}

/* --- buffers ------------------------------------------------------------- */
struct mvk_shared {
    struct mvk_bo bo;
    uint32_t refs; /* the table's and one per mvk_use */
};
struct mvk_hold {
    struct mvk_hold *next;
    struct mvk_shared *s;
    uint64_t lo, hi, wlo, whi; /* the bytes used, and written; empty: lo >= hi */
};
static struct mvk_shared **table; /* handle - 1 */
static uint32_t table_size;

static const VkBufferUsageFlags usage =
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;

static bool allocate(uint64_t size, struct mvk_bo *bo) {
    *bo = (struct mvk_bo){.size = size};
    const VkBufferCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    if (vk.CreateBuffer(gpu.dev, &ci, NULL, &bo->buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements r;
    vk.GetBufferMemoryRequirements(gpu.dev, bo->buffer, &r);
    const VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, r.size, gpu.memory_type};
    if (r.memoryTypeBits >> gpu.memory_type & 1 &&
        vk.AllocateMemory(gpu.dev, &ai, NULL, &bo->memory) == VK_SUCCESS &&
        vk.BindBufferMemory(gpu.dev, bo->buffer, bo->memory, 0) == VK_SUCCESS &&
        vk.MapMemory(gpu.dev, bo->memory, 0, VK_WHOLE_SIZE, 0, &bo->map) == VK_SUCCESS)
        return true;
    vk.DestroyBuffer(gpu.dev, bo->buffer, NULL);
    vk.FreeMemory(gpu.dev, bo->memory, NULL);
    return false;
}
static void destroy(struct mvk_shared *s) {
    vk.DestroyBuffer(gpu.dev, s->bo.buffer, NULL);
    vk.FreeMemory(gpu.dev, s->bo.memory, NULL);
    if (s->bo.surface) mvk_surface_close(s->bo.surface);
    free(s);
}
/* WindowServer makes a texture of a window's surface for every picture, and mapping one takes the kernel about as long
 * as drawing with it. So its imports outlive their last user for a while. The reference to the surface keeps its id
 * from being given to another. */
enum { IMPORTS = 32 };
static const uint64_t import_bytes = 256ull << 20, import_ns = 2000000000ull;
static struct {
    struct mvk_shared *s;
    uint64_t since;
} idle[IMPORTS]; /* gpu.lock; the oldest first */
static uint32_t nidle;

/* With gpu.lock: takes entry i out. */
static struct mvk_shared *idle_take(uint32_t i) {
    struct mvk_shared *s = idle[i].s;
    memmove(&idle[i], &idle[i + 1], (--nidle - i) * sizeof *idle);
    return s;
}
/* Keeps 's', if it is given, and lets go of what is too old or too much. */
static void idle_keep(struct mvk_shared *s) {
    struct mvk_shared *gone[IMPORTS + 1];
    uint32_t n = 0;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    pthread_mutex_lock(&gpu.lock);
    if (s) {
        if (nidle == IMPORTS) gone[n++] = idle_take(0);
        idle[nidle].s = s;
        idle[nidle++].since = now;
    }
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < nidle; i++)
        bytes += idle[i].s->bo.size;
    while (nidle && (bytes > import_bytes || now - idle[0].since > import_ns)) {
        bytes -= idle[0].s->bo.size;
        gone[n++] = idle_take(0);
    }
    pthread_mutex_unlock(&gpu.lock);
    while (n)
        destroy(gone[--n]);
}
static void unref(struct mvk_shared *s) {
    pthread_mutex_lock(&gpu.lock);
    const bool last = !--s->refs;
    pthread_mutex_unlock(&gpu.lock);
    if (!last) return;
    if (s->bo.id && s->bo.map && mvk_batch_on())
        idle_keep(s);
    else
        destroy(s);
}
/* A handle and an address for the buffer, which the table owns from here on; 0: none, and it is freed */
static uint32_t enter(struct mvk_shared *s) {
    s->refs = 1;
    static uint64_t next = 1ull << 32; /* never used again, so an old one is found out */
    s->bo.address = __atomic_fetch_add(&next, (s->bo.size + 0x1ffff) & ~0xffffull, __ATOMIC_RELAXED);
    pthread_mutex_lock(&gpu.lock);
    uint32_t i = 0;
    while (i < table_size && table[i])
        i++;
    if (i == table_size) {
        const uint32_t more = table_size ? table_size * 2 : 256;
        struct mvk_shared **t = realloc(table, more * sizeof *t);
        if (!t) {
            pthread_mutex_unlock(&gpu.lock);
            unref(s);
            return 0;
        }
        memset(t + table_size, 0, (more - table_size) * sizeof *t);
        table = t;
        table_size = more;
    }
    table[i] = s;
    pthread_mutex_unlock(&gpu.lock);
    return i + 1;
}
uint32_t mvk_bo_create(uint64_t size) {
    if (!size || !mvk_open(NULL, 0)) return 0;
    struct mvk_shared *s = calloc(1, sizeof *s);
    if (!s || !allocate(size, &s->bo)) {
        free(s);
        return 0;
    }
    memset(s->bo.map, 0, size); /* another process's data must not be seen, as from the V3D's kernel driver */
    return enter(s);
}
uint32_t mvk_bo_screen(uint64_t size) {
    if (!size || !mvk_open(NULL, 0)) return 0;
    struct mvk_shared *s = calloc(1, sizeof *s);
    if (!s || !mvk_surface_screen(size, usage, &s->bo)) {
        free(s);
        return 0;
    }
    return enter(s);
}
uint32_t mvk_bo_import(uint32_t surface) {
    if (!surface || !mvk_open(NULL, 0)) return 0;
    struct mvk_shared *s = NULL;
    idle_keep(NULL);
    pthread_mutex_lock(&gpu.lock);
    for (uint32_t i = nidle; !s && i-- > 0;)
        if (idle[i].s->bo.id == surface) s = idle_take(i);
    pthread_mutex_unlock(&gpu.lock);
    if (s) return enter(s);
    (void)mvk_coherent(); /* tried before there is a job that depends on it */
    MVK_COUNT(imports, 1);
    s = calloc(1, sizeof *s);
    if (!s || !mvk_surface_open(surface, usage, &s->bo)) {
        free(s);
        return 0;
    }
    if (vk.MapMemory(gpu.dev, s->bo.memory, 0, VK_WHOLE_SIZE, 0, &s->bo.map) != VK_SUCCESS) {
        s->refs = 1;
        unref(s);
        return 0;
    }
    return enter(s);
}
/* Not sys_dcache_flush: since macOS 27 it is only a barrier, as Apple's GPUs see the CPU's caches. The A690
 * does only where the kernel driver maps it so (mvk_coherent). */
void mvk_flush(const void *memory, uint64_t size) {
#ifdef __aarch64__
    enum { LINE = 64 }; /* the smallest line of the machines this runs on */
    for (uintptr_t p = (uintptr_t)memory & ~(uintptr_t)(LINE - 1); p < (uintptr_t)memory + size; p += LINE)
        __asm__ volatile("dc civac, %0" ::"r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
#endif
}
void mvk_bo_sync(const struct mvk_bo *bo) {
    if (bo->surface && !mvk_coherent()) mvk_flush(bo->map, bo->size);
}
bool mvk_bo_get(uint32_t handle, struct mvk_bo *bo) {
    pthread_mutex_lock(&gpu.lock);
    const bool ok = handle && handle <= table_size && table[handle - 1];
    if (ok) *bo = table[handle - 1]->bo;
    pthread_mutex_unlock(&gpu.lock);
    return ok;
}
void mvk_bo_texture(uint32_t handle) {
    pthread_mutex_lock(&gpu.lock);
    if (handle && handle <= table_size && table[handle - 1]) table[handle - 1]->bo.texture = true;
    pthread_mutex_unlock(&gpu.lock);
}
void mvk_bo_release(uint32_t handle) {
    struct mvk_shared *s = NULL;
    pthread_mutex_lock(&gpu.lock);
    if (handle && handle <= table_size) {
        s = table[handle - 1];
        table[handle - 1] = NULL;
    }
    pthread_mutex_unlock(&gpu.lock);
    if (s) unref(s);
}

/* --- what a pass uses ---------------------------------------------------- */
bool mvk_use_begin(struct mvk_use *u, char *err, size_t err_size) {
    memset(u, 0, sizeof *u);
    if (!mvk_open(err, err_size)) return false;
    u->commands = mvk_commands_get();
    if (!u->commands) return mvk_fail(err, err_size, "no memory for commands");
    return true;
}
/* The oldest is freed first. */
enum { SPARES = 256, SPARE_BLOCKS = 256, /* a pass has one or more: 60 to 90 passes a picture */ BLOCK = 65536 };
/* WindowServer's half-float pictures of a 4K screen are 66 MB each, and a window that is dragged takes several. */
static uint64_t spare_bytes(void) {
    return (mvk_batch_on() ? 768ull : 256ull) << 20;
}
static struct {
    pthread_mutex_t lock;
    struct spare {
        VkDeviceMemory memory;
        uint64_t size;
        uint32_t type;
    } spare[SPARES];
    uint32_t count, blocks;
    uint64_t bytes;
    struct mvk_block *block; /* of BLOCK bytes */
} kept = {.lock = PTHREAD_MUTEX_INITIALIZER};

static struct spare take(uint32_t i) { /* with the lock */
    const struct spare s = kept.spare[i];
    kept.count--;
    kept.bytes -= s.size;
    memmove(&kept.spare[i], &kept.spare[i + 1], (kept.count - i) * sizeof s);
    return s;
}
VkDeviceMemory mvk_memory_get(uint64_t *size, uint32_t type) {
    /* four sizes per power of two: a window that is being resized finds some too */
    uint64_t step = 4096;
    while (step * 8 < *size)
        step *= 2;
    *size = (*size + step - 1) & ~(step - 1);
    VkDeviceMemory m = VK_NULL_HANDLE;
    pthread_mutex_lock(&kept.lock);
    for (uint32_t i = kept.count; i-- && !m;)
        if (kept.spare[i].size == *size && kept.spare[i].type == type) m = take(i).memory;
    pthread_mutex_unlock(&kept.lock);
    const VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, *size, type};
    if (!m) MVK_COUNT(memories, 1);
    return m || vk.AllocateMemory(gpu.dev, &ai, NULL, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}
void mvk_memory_put(VkDeviceMemory memory, uint64_t size, uint32_t type) {
    if (!memory) return;
    const uint64_t most = spare_bytes();
    if (size > most / 4) {
        vk.FreeMemory(gpu.dev, memory, NULL);
        return;
    }
    VkDeviceMemory old[SPARES];
    uint32_t n = 0;
    pthread_mutex_lock(&kept.lock);
    while (kept.count == SPARES || kept.bytes + size > most)
        old[n++] = take(0).memory;
    kept.spare[kept.count++] = (struct spare){memory, size, type};
    kept.bytes += size;
    pthread_mutex_unlock(&kept.lock);
    while (n)
        vk.FreeMemory(gpu.dev, old[--n], NULL);
}
static struct mvk_block *block_get(uint64_t size) {
    struct mvk_block *b = NULL;
    if (size <= BLOCK) {
        size = BLOCK;
        pthread_mutex_lock(&kept.lock);
        b = kept.block;
        if (b) kept.block = b->next, kept.blocks--;
        pthread_mutex_unlock(&kept.lock);
    }
    if (b) {
        b->used = 0;
        return b;
    }
    b = calloc(1, sizeof *b);
    if (b && allocate(size, &b->bo)) return b;
    free(b);
    return NULL;
}
static void block_put(struct mvk_block *b) {
    pthread_mutex_lock(&kept.lock);
    const bool keep = b->bo.size == BLOCK && kept.blocks < SPARE_BLOCKS;
    if (keep) b->next = kept.block, kept.block = b, kept.blocks++;
    pthread_mutex_unlock(&kept.lock);
    if (keep) return;
    vk.DestroyBuffer(gpu.dev, b->bo.buffer, NULL);
    vk.FreeMemory(gpu.dev, b->bo.memory, NULL);
    free(b);
}
void mvk_use_end(struct mvk_use *u) {
    for (struct mvk_object *o = u->objects, *n; o; o = n) {
        n = o->next;
        vk.DestroyImageView(gpu.dev, o->view, NULL);
        const bool last = !o->shared || !__atomic_sub_fetch(o->shared, 1, __ATOMIC_ACQ_REL);
        if (last) {
            vk.DestroyImage(gpu.dev, o->image, NULL);
            mvk_memory_put(o->memory, o->size, o->type);
            free(o->shared);
        }
        mvk_sets_put(o->pool);
        vk.DestroyQueryPool(gpu.dev, o->queries, NULL);
        free(o);
    }
    for (struct mvk_block *b = u->upload, *n; b; b = n) {
        n = b->next;
        block_put(b);
    }
    mvk_draw_times_free(u);
    mvk_commands_put(u->commands);
    mvk_pipelines_release(u);
    for (struct mvk_hold *h = u->holds, *n; h; h = n) {
        n = h->next;
        unref(h->s);
        free(h);
    }
    for (struct mvk_late *l = u->late, *n; l; l = n) {
        n = l->next;
        free(l);
    }
    memset(u, 0, sizeof *u);
}
void mvk_use_copy_now(struct mvk_use *u) {
    for (struct mvk_late *l = u->late, *n; l; l = n) {
        n = l->next;
        memcpy(l->to, l->from, l->size);
        free(l);
    }
    u->late = NULL;
}
bool mvk_use_copy(struct mvk_use *u, void *to, const void *from, uint64_t size) {
    struct mvk_late *l = malloc(sizeof *l);
    if (!l) return false;
    *l = (struct mvk_late){u->late, from, to, size};
    u->late = l;
    return true;
}
struct mvk_object *mvk_use_object(struct mvk_use *u) {
    struct mvk_object *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    o->next = u->objects;
    return u->objects = o;
}
bool mvk_use_share(struct mvk_use *u, struct mvk_object *o) {
    if (!o->shared) {
        o->shared = malloc(sizeof *o->shared);
        if (!o->shared) return false;
        *o->shared = 1;
    }
    struct mvk_object *mine = mvk_use_object(u);
    if (!mine) return false;
    mine->image = o->image, mine->memory = o->memory, mine->size = o->size, mine->type = o->type;
    mine->shared = o->shared;
    __atomic_add_fetch(o->shared, 1, __ATOMIC_ACQ_REL);
    return true;
}
void mvk_use_merge(struct mvk_use *u, struct mvk_use *from) {
    struct mvk_object **o = &from->objects;
    while (*o)
        o = &(*o)->next;
    *o = u->objects;
    u->objects = from->objects;
    struct mvk_hold **h = &from->holds;
    while (*h)
        h = &(*h)->next;
    *h = u->holds;
    u->holds = from->holds;
    from->objects = NULL, from->holds = NULL;
}
static void widen(uint64_t *lo, uint64_t *hi, uint64_t from, uint64_t to) {
    if (from >= to) return;
    if (from < *lo) *lo = from;
    if (to > *hi) *hi = to;
}
/* by handle, or without one by address. whole: all of it counts as used */
static bool hold(struct mvk_use *u, uint32_t handle, uint64_t address, struct mvk_bo *bo, bool whole) {
    struct mvk_hold *h = calloc(1, sizeof *h);
    if (!h) return false;
    pthread_mutex_lock(&gpu.lock);
    struct mvk_shared *s = handle && handle <= table_size ? table[handle - 1] : NULL;
    for (uint32_t i = 0; !handle && !s && i < table_size; i++)
        if (table[i] && address - table[i]->bo.address < table[i]->bo.size) s = table[i];
    struct mvk_hold *held = u->holds;
    while (held && held->s != s)
        held = held->next;
    if (s) *bo = s->bo;
    if (s && !held) {
        s->refs++;
        *h = (struct mvk_hold){u->holds, s, UINT64_MAX, 0, UINT64_MAX, 0};
        u->holds = held = h;
        h = NULL;
    }
    if (s && whole) {
        widen(&held->lo, &held->hi, 0, s->bo.size);
        widen(&held->wlo, &held->whi, 0, s->bo.size);
    }
    pthread_mutex_unlock(&gpu.lock);
    free(h);
    return s != NULL;
}
bool mvk_use_holding(struct mvk_use *u, const struct mvk_use *from) {
    for (const struct mvk_hold *f = from->holds; f; f = f->next) {
        struct mvk_hold *h = calloc(1, sizeof *h);
        if (!h) return false;
        pthread_mutex_lock(&gpu.lock);
        f->s->refs++;
        pthread_mutex_unlock(&gpu.lock);
        *h = (struct mvk_hold){u->holds, f->s, UINT64_MAX, 0, UINT64_MAX, 0};
        u->holds = h;
    }
    return true;
}
bool mvk_use_bo(struct mvk_use *u, uint32_t handle, struct mvk_bo *bo) {
    return handle && hold(u, handle, 0, bo, true);
}
bool mvk_use_memory(struct mvk_use *u, uint32_t handle, struct mvk_bo *bo) {
    return handle && hold(u, handle, 0, bo, false);
}
void mvk_use_range(struct mvk_use *u, VkBuffer buffer, uint64_t lo, uint64_t hi, bool written) {
    if (written) mvk_lasting_written(buffer, lo, hi);
    for (struct mvk_hold *h = u->holds; h; h = h->next) {
        if (h->s->bo.buffer != buffer) continue;
        if (hi > h->s->bo.size) hi = h->s->bo.size;
        widen(&h->lo, &h->hi, lo, hi);
        if (written) widen(&h->wlo, &h->whi, lo, hi);
    }
}
bool mvk_use_holds(const struct mvk_use *u, uint32_t handle) {
    pthread_mutex_lock(&gpu.lock);
    const struct mvk_shared *s = handle && handle <= table_size ? table[handle - 1] : NULL;
    pthread_mutex_unlock(&gpu.lock);
    const struct mvk_hold *h = u->holds;
    while (h && h->s != s)
        h = h->next;
    return s && h;
}
uint32_t mvk_use_buffers(const struct mvk_use *u, VkBuffer *to) {
    uint32_t n = 0;
    for (const struct mvk_hold *h = u->holds; h; h = h->next, n++)
        if (to) to[n] = h->s->bo.buffer;
    return n;
}
bool mvk_use_address(struct mvk_use *u, uint64_t address, struct mvk_bo *bo) {
    if (!hold(u, 0, address, bo, true)) return false;
    mvk_lasting_touched(bo); /* a texture's memory as a buffer */
    return true;
}
VkCommandBuffer mvk_use_commands(struct mvk_use *u) {
    const VkCommandBuffer cb = mvk_commands_next(u->commands);
    if (!cb || vk.BeginCommandBuffer(cb, &(VkCommandBufferBeginInfo){
                                             VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                             .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return cb;
}
void *mvk_use_upload(struct mvk_use *u, uint64_t size, VkBuffer *buffer, uint64_t *offset) {
    const uint64_t align = 256;
    struct mvk_block *b = u->upload;
    if (!b || b->used + size > b->bo.size) {
        b = block_get(size);
        if (!b) return NULL;
        b->next = u->upload;
        u->upload = b;
    }
    *buffer = b->bo.buffer;
    *offset = b->used;
    b->used = (b->used + size + align - 1) & ~(align - 1);
    return (uint8_t *)b->bo.map + *offset;
}
/* The CPU's caches of the surfaces the job uses: before it, what it reads or writes is written back and dropped;
 * after it, what it wrote is dropped. A buffer that several uses hold is done once. */
static void sync_held(struct mvk_use **u, uint32_t uses, bool after) {
    if (mvk_coherent()) return;
    const uint64_t start = mvk_now();
    const bool whole = mvk_switched("flushwhole");
    for (uint32_t i = 0; i < uses; i++)
        for (const struct mvk_hold *h = u[i]->holds; h; h = h->next) {
            if (!h->s->bo.surface) continue;
            uint64_t lo = UINT64_MAX, hi = 0;
            bool first = true;
            for (uint32_t k = 0; k < uses; k++)
                for (const struct mvk_hold *o = u[k]->holds; o; o = o->next) {
                    if (o->s != h->s) continue;
                    first &= !(k < i);
                    widen(&lo, &hi, after ? o->wlo : o->lo, after ? o->whi : o->hi);
                }
            if (!first) continue; /* an earlier use has it: done there */
            if (whole) lo = 0, hi = h->s->bo.size;
            if (lo >= hi) continue;
            mvk_flush((const uint8_t *)h->s->bo.map + lo, hi - lo);
            MVK_COUNT(flushed, hi - lo);
        }
    MVK_COUNT(flush_ns, mvk_now() - start);
}
bool mvk_run_many(struct mvk_use **u, uint32_t uses, VkCommandBuffer *cb, uint32_t count, char *err,
                  size_t err_size) {
    for (uint32_t i = 0; i < count; i++)
        MVK_TRY(vk.EndCommandBuffer(cb[i]), err, err_size);
    VkFence done;
    MVK_TRY(vk.CreateFence(gpu.dev, &(VkFenceCreateInfo){VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, NULL, &done),
            err, err_size);
    for (uint32_t i = 0; i < uses; i++)
        mvk_use_copy_now(u[i]);
    sync_held(u, uses, false);
    const uint64_t start = mvk_now();
    pthread_mutex_lock(&gpu.lock);
    VkResult r = vk.QueueSubmit(
        gpu.queue, 1,
        &(VkSubmitInfo){VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = count, .pCommandBuffers = cb},
        done);
    pthread_mutex_unlock(&gpu.lock);
    /* The driver ends a job that hangs, so there is an answer in the end. */
    if (r == VK_SUCCESS) r = vk.WaitForFences(gpu.dev, 1, &done, VK_TRUE, UINT64_MAX);
    const uint64_t ran = mvk_now() - start;
    MVK_COUNT(run_ns, ran);
    mvk_stall("GPU job, from submission to its end", ran, false);
    MVK_COUNT(jobs, 1);
    vk.DestroyFence(gpu.dev, done, NULL);
    sync_held(u, uses, true); /* what the CPU read ahead meanwhile is old */
    mvk_stats_report();
    return r == VK_SUCCESS || mvk_fail(err, err_size, "the GPU did not run the job: VkResult %d", r);
}
bool mvk_run(struct mvk_use *u, VkCommandBuffer *cb, uint32_t count, char *err, size_t err_size) {
    return mvk_run_many(&u, 1, cb, count, err, err_size);
}
void mvk_barrier(VkCommandBuffer cb) {
    const VkMemoryBarrier2 all = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                  NULL,
                                  VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                                  VK_ACCESS_2_MEMORY_WRITE_BIT | VK_ACCESS_2_HOST_WRITE_BIT,
                                  VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_2_HOST_BIT,
                                  VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT |
                                      VK_ACCESS_2_HOST_READ_BIT};
    vk.CmdPipelineBarrier2(cb, &(VkDependencyInfo){VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1,
                                                   .pMemoryBarriers = &all});
}
