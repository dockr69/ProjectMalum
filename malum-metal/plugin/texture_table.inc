/* Texture resource IDs, and small helpers to read descriptors and fill textures.
 * Part of MalumV3DMetal.m, which is compiled as a whole. */
/* =========================================================================
 * Metal 3 Texture ResourceID Table + Multi-Format Pixel Helpers
 * ========================================================================= */
static MalumTextureTable textures;
static rv_lock_t gTexLock;

static inline void malum_tex_lock(void) {
    os_unfair_lock_lock(&gTexLock);
}
static inline void malum_tex_unlock(void) {
    os_unfair_lock_unlock(&gTexLock);
}

static inline BOOL malum_is_cls(id obj, const char *clsName) {
    if (!obj) return NO;
    const char *cn = object_getClassName(obj);
    return cn && strcmp(cn, clsName) == 0;
}
static int rv_off_word(const char *word);
/* surfuse: WindowServer's commit can return while the GPU still has to read a window's or video's surface.
 * Such a surface counts as in use until the command buffer has completed, or its pool could give it back to the
 * producer, and the picture would show a later frame. "surfuse" in malum_off: not held. */
static void rv_cb_use(MalumV3DCommandBuffer *cb, id o) {
    if (!gIsWindowServer || !cb || !o) return;
    void *surface = NULL;
    if (malum_is_cls(o, "MalumV3DTexture")) {
        MalumV3DTexture *root = rv_tex_root((MalumV3DTexture *)o);
        surface = root->_parentBuf ? root->_parentBuf->_iosurface : root->_iosurface;
    } else if (malum_is_cls(o, "MalumV3DBuffer")) {
        surface = ((MalumV3DBuffer *)o)->_iosurface;
    }
    if (!surface) return;
    for (unsigned i = cb->_rvInUseCount; i-- > 0;)
        if (cb->_rvInUse[i] == surface) return;
    if (rv_off_word("surfuse")) return;
    if (cb->_rvInUseCount == cb->_rvInUseCap) {
        const unsigned cap = cb->_rvInUseCap ? 2 * cb->_rvInUseCap : 16;
        void **list = realloc(cb->_rvInUse, cap * sizeof(*list));
        if (!list) return;
        cb->_rvInUse = list;
        cb->_rvInUseCap = cap;
    }
    CFRetain(surface);
    IOSurfaceIncrementUseCount(surface);
    cb->_rvInUse[cb->_rvInUseCount++] = surface;
}
/* Its GPU work is done: before the completed handlers, as on other GPUs. */
static void rv_cb_unuse(MalumV3DCommandBuffer *cb) {
    for (unsigned i = 0; i < cb->_rvInUseCount; ++i) {
        IOSurfaceDecrementUseCount(cb->_rvInUse[i]);
        CFRelease(cb->_rvInUse[i]);
    }
    cb->_rvInUseCount = 0;
}

/* Typed messages to Metal descriptor objects (duck-typed: the selector may be missing) */
extern void objc_msgSend(void);
static NSUInteger rv_msg_u(id o, SEL sel, NSUInteger dflt) {
    if (!o || ![o respondsToSelector:sel]) return dflt;
    return ((NSUInteger(*)(id, SEL))objc_msgSend)(o, sel);
}
static id rv_msg_o(id o, SEL sel) {
    if (!o || ![o respondsToSelector:sel]) return nil;
    return ((id(*)(id, SEL))objc_msgSend)(o, sel);
}
static double rv_msg_d(id o, SEL sel, double dflt) {
    if (!o || ![o respondsToSelector:sel]) return dflt;
    return ((double (*)(id, SEL))objc_msgSend)(o, sel);
}
static float rv_msg_fl(id o, SEL sel, float dflt) {
    if (!o || ![o respondsToSelector:sel]) return dflt;
    return ((float (*)(id, SEL))objc_msgSend)(o, sel);
}
#define RV_FLT_MAX 3.40282347e38f                /* lodMaxClamp's default */
#define RV_NSU_MAX ((NSUInteger) ~(NSUInteger)0) /* MTLBufferLayoutStrideDynamic, MTLAttributeStrideStatic */
static MTLClearColor rv_msg_cc(id o, SEL sel) {
    MTLClearColor z = {0, 0, 0, 0};
    if (!o || ![o respondsToSelector:sel]) return z;
    return ((MTLClearColor(*)(id, SEL))objc_msgSend)(o, sel);
}

/* host time in seconds on the mach_absolute_time clock (what CACurrentMediaTime and
 * MTLCommandBuffer GPUStartTime/GPUEndTime use) */
struct MalumTimebase {
    uint32_t numer, denom;
};
extern int mach_timebase_info(struct MalumTimebase *info);
static double rv_host_seconds(void) {
    static double scale = 0.0;
    if (scale == 0.0) {
        struct MalumTimebase tb = {0, 0};
        mach_timebase_info(&tb);
        scale = (tb.numer && tb.denom) ? (double)tb.numer / (double)tb.denom * 1e-9 : 1e-9;
    }
    return (double)mach_absolute_time() * scale;
}
static inline void malum_assign_retained(id *slot, id obj, const char *clsName) {
    id valid = (obj && (!clsName || malum_is_cls(obj, clsName))) ? [obj retain] : nil;
    id old = *slot;
    *slot = valid;
    if (old) [old release];
}

static uint64_t texture_resource_id(MalumV3DTexture *texture) {
    if (!texture) return 0;
    malum_tex_lock();
    if (!texture->_resId) {
        texture->_resId = malum_publish_texture(&textures, texture);
        texture->_resSlot = malum_texture_slot(texture->_resId);
    }
    const uint64_t result = texture->_resId;
    malum_tex_unlock();
    return result;
}

static void retire_texture(MalumV3DTexture *texture) {
    if (!texture) return;
    malum_tex_lock();
    malum_retire_texture(&textures, texture->_resId, texture);
    texture->_resId = texture->_resSlot = 0;
    malum_tex_unlock();
}

static MalumV3DTexture *retain_texture(uint64_t token) {
    // Most words in an argument buffer are not texture handles.
    if ((token >> 32) != (malum_texture_tag >> 32) || !malum_texture_slot(token)) return nil;
    malum_tex_lock();
    MalumV3DTexture *texture = malum_find_texture(&textures, token);
    MalumV3DTexture *result = texture && texture->_contents ? [texture retain] : nil;
    malum_tex_unlock();
    return result;
}

static MalumBitmap texture_bitmap(MalumV3DTexture *tex) {
    return (MalumBitmap){tex->_contents, tex->_pitch,  tex->_bytesLen,
                         tex->_width,    tex->_height, tex->_pixelFormat};
}

static MalumCoverage texture_coverage(MalumV3DTexture *tex) {
    return (MalumCoverage){tex->_alphaContents, tex->_alphaPitch, tex->_alphaLen};
}

static NSUInteger malum_sample_nz(MalumV3DTexture *tex) {
    return tex ? malum_sample_content(texture_bitmap(tex), texture_coverage(tex)) : 0;
}

static void composite_texture(MalumBitmap target, MalumV3DTexture *texture, MalumLayer layer,
                              MalumClip bounds, bool blend) {
    malum_blit(target, texture_bitmap(texture), texture_coverage(texture), layer, bounds, blend);
}

#if MALUM_CPU_COMPOSITOR
#include "present.h"
/* The finished picture goes to the display without a GPU: spread over the cores, and only what changed (present.h).
 * One present at a time (the WindowServer's main thread). */
extern void dispatch_apply_f(size_t iterations, void *queue, void *context, void (*work)(void *, size_t));

static void malum_apply(size_t count, void *context, void (*work)(void *, size_t)) {
    dispatch_apply_f(count, NULL /* DISPATCH_APPLY_AUTO */, context, work);
}

static uint64_t gPresentPixels, gPresentTicks; /* the last present, for the log */

#ifdef MALUM_GPU_VULKAN
/* The pointer is drawn from a queue of its own, over the picture presented last (pointer.h). */
#include "../pointer.h"
#include "../screen_pointer.h"
#include "../slow_copy.h"
#include "../../malum-vk/backend/mvk_pointer.h"
extern void os_unfair_lock_lock(void *lock);
extern void os_unfair_lock_unlock(void *lock);
static MalumPresented gShown;
static uint32_t gPresentLock; /* gShown, the pointer and the display's pixels */
static MalumPointer gPointer;
static uint32_t gPointerImage[MALUM_POINTER_SIDE * MALUM_POINTER_SIDE];
static uint32_t gPointerScaled[MALUM_POINTER_SHOWN * MALUM_POINTER_SHOWN];

#include "screen_present.inc"

/* With gPresentLock. changed: the image may be another one. */
static void malum_pointer_place(bool changed) {
    if (!gShown.valid || gShown.key.dst.base != gDisplay.cpu[0] ||
        gShown.key.generation != gDisplay.mode.generation)
        return;
    const MalumOverlay over = malum_pointer_overlay(&gPointer, gPointerImage, &gShown.key, gPointerScaled);
    if (!changed && over.x == gShown.drawn.x && over.y == gShown.drawn.y &&
        over.width == gShown.drawn.width && over.height == gShown.drawn.height)
        return;
    malum_present_set_pointer(&gShown, over);
    (void)malum_present_pointer(&gShown);
}
static void malum_pointer_changed(const MalumPointer *head, const uint32_t *image) {
    os_unfair_lock_lock(&gPresentLock);
    gPointer = *head;
    if (head->visible) memcpy(gPointerImage, image, 4ull * head->width * head->height);
    if (gScreen.valid)
        malum_screen_move();
    else
        malum_pointer_place(true);
    os_unfair_lock_unlock(&gPresentLock);
}
#endif

/* Returns the pixels written. */
static size_t present_texture(MalumBitmap target, MalumV3DTexture *texture, MalumLayer layer,
                              MalumClip bounds, uint64_t generation) {
    static double last;
#ifndef MALUM_GPU_VULKAN
    static MalumPresented shown;
#else
#define shown gShown
    mvk_plugin_pointer_watch(malum_pointer_changed);
    gShown.clock = mvk_plugin_clock;
    const uint64_t start = mvk_plugin_clock();
#endif
    /* after a pause (display sleep, another owner of the screen) all of it */
    const double now = rv_host_seconds();
    const bool whole = now - last > 1.0;
    last = now;
    const MalumBitmap source = texture_bitmap(texture);
    const MalumCoverage alpha = texture_coverage(texture);
#ifdef MALUM_GPU_VULKAN
    os_unfair_lock_lock(&gPresentLock);
    if (malum_screen_present(target, texture, layer, generation)) {
        gShown.valid = false; /* its copy of the picture is old */
        os_unfair_lock_unlock(&gPresentLock);
        if (start) mvk_plugin_count(MVK_STAGE_PRESENT, mvk_plugin_clock() - start, 0);
        return 0;
    }
    if (gScreen.valid) malum_screen_forget();
    rv_tex_sync_for_cpu(texture);
#endif
    const ptrdiff_t written =
        malum_present(&shown, target, source, alpha, layer, bounds, generation, whole, malum_apply);
#ifdef MALUM_GPU_VULKAN
    malum_pointer_place(false); /* the first picture, or one that sits elsewhere on the display */
    const uint64_t read_ns = gShown.read_ns, write_ns = gShown.write_ns;
    os_unfair_lock_unlock(&gPresentLock);
    if (start) {
        mvk_plugin_count(MVK_STAGE_READ, read_ns, 0);
        mvk_plugin_count(MVK_STAGE_WRITE, write_ns, 0);
        mvk_plugin_count(MVK_STAGE_PRESENT, mvk_plugin_clock() - start,
                         written > 0 ? 4 * (uint64_t)written : 0);
    }
#undef shown
#endif
    if (written >= 0) return (size_t)written;
    malum_blit(target, source, alpha, layer, bounds, false);
    return target.width * target.height;
}
#endif

static void dump_texture_rgb(const char *path, MalumV3DTexture *texture, uint32_t width, uint32_t height) {
    if (!path || !texture || !width || !height) return;
    MalumBitmap source = texture_bitmap(texture);
    if (!malum_bitmap_bounds(&source)) return;
    const MalumCoverage alpha = texture_coverage(texture);
    if (width > 1920) width = 1920;
    if (height > 1080) height = 1080;
    const int fd = open(path, 0x0601, 0644);
    if (fd < 0) return;
    char header[48];
    int bytes = snprintf(header, sizeof header, "P6\n%u %u\n255\n", width, height);
    if (bytes > 0) (void)write(fd, header, (size_t)bytes);
    uint8_t rgb[1920 * 3];
    for (unsigned y = 0; y < height; ++y) {
        malum_rgb_row(rgb, source, alpha, width, height, y);
        (void)write(fd, rgb, 3 * width);
    }
    close(fd);
}

static void fill_texture(MalumV3DTexture *dst, NSUInteger x, NSUInteger y, NSUInteger w, NSUInteger h,
                         uint32_t bgra, BOOL blend) {
    if (!dst || dst->_ioLockOpts == 1) return;
#ifdef MALUM_GPU_VULKAN
    const uint64_t start = mvk_plugin_clock();
#endif
    malum_fill(texture_bitmap(dst), (MalumLayer){x, y, w, h}, bgra, blend);
#ifdef MALUM_GPU_VULKAN
    if (start)
        mvk_plugin_count(MVK_STAGE_CLEAR, mvk_plugin_clock() - start,
                         (uint64_t)w * h * malum_bpp(dst->_pixelFormat));
#endif
}
