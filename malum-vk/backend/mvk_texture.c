/* Textures and samplers.
 *
 * A Metal texture is rows of pixels in a buffer; the GPU gets a copy of it as an image. A Depth32Float_Stencil8
 * texture is ours to lay out: its rows are 5 bytes per pixel, all depth rows (4 bytes per pixel) first and the
 * stencil rows (1 byte) after them, so that each plane is an ordinary texture as well. */
#include "mvk.h"
#include "util/half_float.h"

#define ALIGN4(x) (((x) + 3u) & ~3u)

uint32_t mfrp_zs_pitch(uint32_t width, uint32_t height) {
    (void)height;
    return ALIGN4(width) * 5;
}
uint32_t mfrp_s8_pitch(uint32_t width, uint32_t height) {
    (void)height;
    return ALIGN4(width);
}
void mfrp_s8_move(void *image, uint32_t width, uint32_t height, uint32_t x, uint32_t y, uint32_t w,
                  uint32_t h, void *rows, uint32_t pitch, int load) {
    const size_t row = mfrp_s8_pitch(width, height);
    for (uint32_t i = 0; i < h; i++) {
        uint8_t *a = (uint8_t *)image + (y + i) * row + x, *b = (uint8_t *)rows + (size_t)i * pitch;
        memcpy(load ? b : a, load ? a : b, w);
    }
}
void mfcs_bind_depth_plane(struct mfcs_texture *tex) {
    if (tex->pixel_format != 260) return;
    tex->pixel_format = 252;
    tex->pitch = tex->pitch / 5 * 4;
}
int mfcs_bind_stencil_plane(struct mfcs_texture *tex) {
    if ((tex->pixel_format != 260 && tex->pixel_format != 253) || tex->layers > 1 || tex->levels > 1)
        return 0;
    if (tex->pixel_format == 260) {
        tex->offset += tex->pitch / 5 * 4 * tex->height;
        tex->pitch /= 5;
    }
    tex->pixel_format = 261;
    return 1;
}

static uint32_t level_size(uint32_t v, unsigned level) {
    return v >> level ? v >> level : 1;
}
static uint32_t at_least_one(uint32_t v) {
    return v ? v : 1;
}
static bool is_3d(const struct mfcs_texture *t) {
    return t->kind == MFCS_TEX_3D;
}
/* The copies between the image and the buffer, a region per level (and plane). */
static uint32_t regions(const struct mvk_image *i, VkBufferImageCopy *r, const uint32_t *box, uint64_t *bytes) {
    const struct mfcs_texture *t = &i->t;
    const struct mvk_format *f = i->f;
    uint32_t n = 0;
    *bytes = 0;
    if (box && (box[0] >= box[2] || box[1] >= box[3])) return 0;
    for (unsigned l = 0; l < at_least_one(t->levels); l++) {
        uint32_t w = level_size(t->width, l), h = level_size(t->height, l), x = 0, y = 0;
        uint64_t offset = i->base + (l ? t->level_offset[l] : t->offset);
        const uint32_t pitch = l ? t->level_pitch[l] : t->pitch;
        const uint32_t rows = (h + f->block - 1) / f->block * f->block, whole = h;
        if (box) { /* targets: blocks are single pixels */
            x = box[0], y = box[1];
            w = box[2] - x, h = box[3] - y;
        }
        const VkImageSubresourceLayers all = {f->aspect, l, 0, is_3d(t) ? 1 : at_least_one(t->layers)};
        const VkExtent3D size = {w, h, is_3d(t) ? level_size(at_least_one(t->layers), l) : 1};
        const VkOffset3D at = {(int32_t)x, (int32_t)y, 0};
        *bytes += (uint64_t)(w + f->block - 1) / f->block * ((h + f->block - 1) / f->block) * size.depth *
                  all.layerCount * (t->pixel_format == 260 ? 5 : f->bytes);
        if (t->pixel_format == 260) {
            r[n++] = (VkBufferImageCopy){offset + (uint64_t)(pitch / 5 * 4) * y + 4ull * x, pitch / 5,
                                         box ? 0 : rows, all, at, size};
            r[n - 1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
            r[n++] = (VkBufferImageCopy){offset + (uint64_t)(pitch / 5 * 4) * whole + (uint64_t)(pitch / 5) * y + x,
                                         pitch / 5, box ? 0 : rows, all, at, size};
            r[n - 1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        } else
            r[n++] = (VkBufferImageCopy){offset + (box ? (uint64_t)pitch * y + (uint64_t)f->bytes * x : 0),
                                         pitch / f->bytes * f->block, box ? 0 : rows, all, at, size};
    }
    return n;
}
/* What the copies reach must be in the buffer, and rows must be whole pixels: nobody has checked before. */
static bool fits(const struct mfcs_texture *t, const struct mvk_format *f, uint64_t base, uint64_t size,
                 char *err, size_t err_size) {
    const uint32_t bytes = t->pixel_format == 260 ? 5 : f->bytes;
    if (t->levels > MFCS_MAX_LEVELS || !t->width || !t->height || t->width > 16384 || t->height > 16384 ||
        t->layers > 2048)
        return mvk_fail(err, err_size, "texture of %u x %u, %u levels, %u layers", t->width, t->height,
                        t->levels, t->layers);
    if (t->pixel_format == 260 && at_least_one(t->layers) > 1)
        return mvk_fail(err, err_size, "arrays of depth and stencil are not supported");
    uint32_t largest = t->width > t->height ? t->width : t->height;
    if (is_3d(t) && t->layers > largest) largest = t->layers;
    if (at_least_one(t->levels) > 32u - (unsigned)__builtin_clz(largest))
        return mvk_fail(err, err_size, "%u levels of %u x %u pixels", t->levels, t->width, t->height);
    for (unsigned l = 0; l < at_least_one(t->levels); l++) {
        const uint64_t offset = base + (l ? t->level_offset[l] : t->offset),
                       pitch = l ? t->level_pitch[l] : t->pitch;
        const uint64_t row = (uint64_t)(level_size(t->width, l) + f->block - 1) / f->block * bytes;
        const uint64_t rows = (level_size(t->height, l) + f->block - 1) / f->block,
                       layers = is_3d(t) ? level_size(at_least_one(t->layers), l) : at_least_one(t->layers);
        if (pitch < row || pitch % bytes)
            return mvk_fail(err, err_size, "rows of %llu bytes for %u pixels of format %u",
                            (unsigned long long)pitch, level_size(t->width, l), t->pixel_format);
        uint64_t end = offset + (rows * layers - 1) * pitch + row;
        /* the last thing is a row of stencil, after all rows of depth with their padding */
        if (t->pixel_format == 260) end = offset + pitch * rows - pitch / 5 + row / 5;
        if (end > size)
            return mvk_fail(err, err_size, "a texture of %u x %u, format %u, reaches past its buffer",
                            t->width, t->height, t->pixel_format);
    }
    return true;
}
bool mvk_image_range(const struct mfcs_texture *t, const struct mvk_bo *bo, uint64_t *lo, uint64_t *hi) {
    const struct mvk_format *f = mvk_format(t->pixel_format);
    uint64_t base;
    if (!f || !mvk_bo_at(bo, t->va, &base) || !fits(t, f, base, bo->size, NULL, 0)) return false;
    *lo = UINT64_MAX, *hi = 0;
    for (unsigned l = 0; l < at_least_one(t->levels); l++) {
        const uint64_t offset = base + (l ? t->level_offset[l] : t->offset),
                       pitch = l ? t->level_pitch[l] : t->pitch,
                       rows = (level_size(t->height, l) + f->block - 1) / f->block,
                       layers = is_3d(t) ? level_size(at_least_one(t->layers), l) : at_least_one(t->layers);
        /* a stencil plane ends with its rows, after all of the depth plane */
        const uint64_t end = offset + pitch * rows * layers;
        if (offset < *lo) *lo = offset;
        if (end > *hi) *hi = end;
    }
    if (*hi > bo->size) *hi = bo->size;
    return true;
}
uint64_t mvk_box_bytes(const struct mvk_image *i, const uint32_t *box) {
    if (box[0] >= box[2] || box[1] >= box[3]) return 0;
    return (uint64_t)(box[2] - box[0]) * (box[3] - box[1]) * i->f->bytes;
}
void mvk_use_rows(struct mvk_use *u, const struct mvk_image *i, const uint32_t *box, bool written) {
    const uint64_t first = i->base + i->t.offset, pitch = i->t.pitch;
    const uint32_t y0 = box ? box[1] : 0, y1 = box ? box[3] : i->t.height;
    if (y0 < y1 && (!box || box[0] < box[2])) mvk_use_range(u, i->buffer, first + pitch * y0, first + pitch * y1, written);
}
static bool same_memory(const struct mfcs_texture *a, const struct mfcs_texture *b) {
    return a->handle == b->handle && a->va == b->va && a->offset == b->offset &&
           a->pixel_format == b->pixel_format && a->width == b->width && a->height == b->height &&
           a->pitch == b->pitch && a->kind == b->kind && at_least_one(a->layers) == at_least_one(b->layers) &&
           at_least_one(a->levels) == at_least_one(b->levels) &&
           (a->levels < 2 || (!memcmp(a->level_offset + 1, b->level_offset + 1, (a->levels - 1) * 4) &&
                              !memcmp(a->level_pitch + 1, b->level_pitch + 1, (a->levels - 1) * 4)));
}
bool mvk_same_texture(const struct mfcs_texture *a, const struct mfcs_texture *b) {
    return same_memory(a, b) && a->swizzle == b->swizzle;
}
static int direct_forced = -1;
void mvk_direct_force(int on) {
    direct_forced = on;
}
static void transition(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect) {
    const VkImageMemoryBarrier2 b = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .image = image,
        .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS}};
    vk.CmdPipelineBarrier2(cb, &(VkDependencyInfo){VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                                   .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b});
}
static bool bind_rows(const struct mfcs_texture *t, const VkImageCreateInfo *ci, VkImageAspectFlags aspect,
                      const struct mvk_bo *bo, uint64_t at, struct mvk_object *o) {
    if (vk.CreateImage(gpu.dev, ci, NULL, &o->image) != VK_SUCCESS) {
        o->image = VK_NULL_HANDLE;
        return false;
    }
    VkSubresourceLayout l;
    vk.GetImageSubresourceLayout(gpu.dev, o->image, &(VkImageSubresource){aspect, 0, 0}, &l);
    VkMemoryRequirements r;
    vk.GetImageMemoryRequirements(gpu.dev, o->image, &r);
    /* the last page is the surface's to its end, and is mapped to it */
    const uint64_t mapped = (bo->size + 4095) & ~4095ull;
    const bool fits_here = l.rowPitch == t->pitch && !l.offset && !(at % r.alignment) && at + r.size <= mapped &&
                           r.memoryTypeBits >> gpu.surface_type & 1;
    if (fits_here && vk.BindImageMemory(gpu.dev, o->image, bo->memory, at) == VK_SUCCESS) return true;
    if (mvk_passlog()) {
        char line[200];
        snprintf(line, sizeof line,
                 "surface %ux%u: rows of %u bytes, the GPU's image has %llu, needs %llu of %llu at %llu", t->width,
                 t->height, t->pitch, (unsigned long long)l.rowPitch, (unsigned long long)r.size,
                 (unsigned long long)bo->size, (unsigned long long)at);
        mvk_log(line);
    }
    vk.DestroyImage(gpu.dev, o->image, NULL);
    o->image = VK_NULL_HANDLE;
    return false;
}
bool mvk_image_make(const VkImageCreateInfo *ci, VkImageAspectFlags aspect, VkCommandBuffer cb, struct mvk_object *o) {
    if (vk.CreateImage(gpu.dev, ci, NULL, &o->image) != VK_SUCCESS) return false;
    VkMemoryRequirements r;
    vk.GetImageMemoryRequirements(gpu.dev, o->image, &r);
    o->size = r.size;
    o->type =
        r.memoryTypeBits >> gpu.memory_type & 1 ? gpu.memory_type : (uint32_t)__builtin_ctz(r.memoryTypeBits);
    o->memory = mvk_memory_get(&o->size, o->type);
    if (!o->memory || vk.BindImageMemory(gpu.dev, o->image, o->memory, 0) != VK_SUCCESS) return false;
    transition(cb, o->image, aspect);
    return true;
}
/* A linear image on the surface's memory, when it can be one that has the texture's rows. false: copy. A linear image
 * keeps its bytes through the change from UNDEFINED in Lavapipe and Turnip, the two drivers this runs on. */
static bool direct(const struct mvk_images *list, const struct mfcs_texture *t, const struct mvk_format *f,
                   VkImageUsageFlags usage, const struct mvk_bo *bo, uint64_t base, struct mvk_object *o) {
    const VkImageUsageFlags target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                            served = target | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (direct_forced == 0 || (direct_forced < 0 && mvk_switched("nodirect"))) return false;
    if (!bo->surface || (usage & ~served) || t->kind != MFCS_TEX_2D || t->levels > 1 || t->layers > 1 ||
        f->block != 1 || f->aspect != VK_IMAGE_ASPECT_COLOR_BIT)
        return false;
    const uint64_t at = base + t->offset, end = at + (uint64_t)t->pitch * t->height;
    if (!(usage & target))
        for (unsigned i = 0; i < list->ndrawn; i++)
            if (list->drawn[i].buffer == bo->buffer && at < list->drawn[i].hi && list->drawn[i].lo < end)
                return false;
    VkFormatFeatureFlags2 needs = 0;
    if (usage & VK_IMAGE_USAGE_SAMPLED_BIT)
        needs |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (usage & target) needs |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
    if (f->type != MVK_FLOAT) needs &= ~VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (!mvk_format_linear(f->vk, needs)) return false;
    const VkExternalMemoryImageCreateInfo from = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL,
                                                  mvk_surface_handle};
    const VkImageCreateInfo ci = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &from,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = f->vk,
        .extent = {t->width, t->height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_LINEAR,
        .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    /* the bytes of the surface's rows are not always those the driver would choose */
    const VkSubresourceLayout rows = {.rowPitch = t->pitch};
    const VkImageDrmFormatModifierExplicitCreateInfoEXT given = {
        VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, &from, 0 /* linear */, 1, &rows};
    VkImageCreateInfo longer = ci;
    longer.pNext = &given;
    longer.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
    if (bind_rows(t, &ci, f->aspect, bo, at, o)) return true;
    return mvk_surface_pitch && bind_rows(t, &longer, VK_IMAGE_ASPECT_MEMORY_PLANE_0_BIT_EXT, bo, at, o);
}
struct mvk_image *mvk_image_get(struct mvk_images *list, struct mvk_use *u, VkCommandBuffer copy,
                                const struct mfcs_texture *t, VkImageUsageFlags usage, bool fill, char *err,
                                size_t err_size) {
#define FAIL(...) return mvk_fail(err, err_size, __VA_ARGS__), NULL
    struct mvk_bo bo;
    if (!mvk_use_memory(u, t->handle, &bo)) FAIL("texture without a buffer (%u)", t->handle);
    for (struct mvk_image *i = list->first; i; i = i->next)
        if (i->buffer == bo.buffer && same_memory(&i->t, t) && (i->usage & usage) == usage) return i;
    if (mvk_ycc(t)) return mvk_ycc_image(list, u, copy, t, &bo, usage, err, err_size);
    const struct mvk_format *f = mvk_format(t->pixel_format);
    if (!f) FAIL("pixel format %u is not supported", t->pixel_format);
    if (t->kind == MFCS_TEX_2D_MS) FAIL("multisample textures are not supported yet");
    VkFormatFeatureFlags2 needs = 0;
    if (usage & VK_IMAGE_USAGE_SAMPLED_BIT) needs |= VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT;

    if (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) needs |= VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT;
    if (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
        needs |= VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT;
    /* written through a view of the linear format */
    const bool storage = usage & VK_IMAGE_USAGE_STORAGE_BIT, linear = storage && mvk_linear(f->vk) != f->vk;
    if (!mvk_format_supported(f->vk, needs) ||
        (storage && !mvk_format_supported(mvk_linear(f->vk), VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT)))
        FAIL("the GPU driver cannot use pixel format %u as asked (features 0x%llx)", t->pixel_format,
             (unsigned long long)needs);
    uint64_t base;
    if (!mvk_bo_at(&bo, t->va, &base)) FAIL("texture of %u x %u: not at its address", t->width, t->height);
    if (!fits(t, f, base, bo.size, err, err_size)) return NULL;
    /* a target's pass says what of it it uses */
    const bool sampled = !(usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT));
    uint64_t lo = 0, hi = bo.size;
    mvk_image_range(t, &bo, &lo, &hi);
    if (sampled) mvk_use_range(u, bo.buffer, lo, hi, storage);
    if (list->batched && storage) mvk_batch_overwritten(&bo, lo, hi);
    if (list->batched && usage == VK_IMAGE_USAGE_SAMPLED_BIT) {
        struct mvk_image *kept = mvk_batch_sampled(copy, t, &bo, lo, hi, usage);
        if (kept) {
            MVK_COUNT(kept_textures, (uint64_t)kept->t.pitch * kept->t.height);
            return kept;
        }
        kept = mvk_lasting_find(t, &bo);
        if (kept) {
            MVK_COUNT(kept_textures, hi - lo);
            return kept;
        }
    }
    const uint32_t layers = is_3d(t) ? 1 : at_least_one(t->layers);
    const bool cube = t->kind == MFCS_TEX_CUBE || t->kind == MFCS_TEX_CUBE_ARRAY;
    const bool one = t->kind == MFCS_TEX_1D || t->kind == MFCS_TEX_1D_ARRAY;
    if (cube && layers % 6) FAIL("a cube of %u faces", layers);
    struct mvk_object *o = mvk_use_object(u);
    struct mvk_image *i = calloc(1, sizeof *i);
    if (!o || !i) goto memory;
    if (!storage && !list->tiled && direct(list, t, f, usage, &bo, base, o)) {
        *i = (struct mvk_image){list->first, *t, f, usage, o->image, bo.buffer, base, false, true};
        list->first = i;
        transition(copy, o->image, f->aspect);
        return i;
    }
    const VkImageCreateInfo ci = {
        VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .flags = (cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0u) |
                 (linear ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : 0u),
        .imageType = is_3d(t) ? VK_IMAGE_TYPE_3D
                     : one    ? VK_IMAGE_TYPE_1D
                              : VK_IMAGE_TYPE_2D,
        .format = f->vk,
        .extent = {t->width, t->height, is_3d(t) ? at_least_one(t->layers) : 1},
        .mipLevels = at_least_one(t->levels),
        .arrayLayers = layers,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    if (!mvk_image_make(&ci, f->aspect, copy, o)) goto memory;
    *i = (struct mvk_image){list->first, *t, f, usage, o->image, bo.buffer, base, false};
    list->first = i;
    if (fill) {
        const uint64_t n = mvk_image_load(copy, i, NULL);
        if (usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
            MVK_COUNT(target_in, n);
        else
            MVK_COUNT(texture_in, n);
    }
    if (list->batched && usage == VK_IMAGE_USAGE_SAMPLED_BIT) {
        if (hi - lo >= 1u << 20 && mvk_passlog()) {
            char line[160];
            snprintf(line, sizeof line, "texture %ux%u fmt %u read: %.1f MB of %s memory", t->width, t->height,
                     t->pixel_format, (double)(hi - lo) / 1e6, bo.surface ? "a surface's" : bo.texture ? "its own" : "other");
            mvk_log(line);
        }
        if (!mvk_lasting_keep(i, o, &bo, lo, hi)) mvk_batch_keep_texture(i, &bo, lo, hi);
    }
    return i;
memory:
    free(i);
    FAIL("no memory for a texture of %u x %u", t->width, t->height);
#undef FAIL
}
uint64_t mvk_image_load(VkCommandBuffer cb, const struct mvk_image *i, const uint32_t *box) {
    VkBufferImageCopy c[2 * MFCS_MAX_LEVELS];
    uint64_t bytes;
    if (i->direct) return 0;
    const uint32_t n = regions(i, c, box, &bytes);
    if (n) vk.CmdCopyBufferToImage(cb, i->buffer, i->image, VK_IMAGE_LAYOUT_GENERAL, n, c);
    return bytes;
}
uint64_t mvk_image_store(VkCommandBuffer cb, const struct mvk_image *i, const uint32_t *box) {
    VkBufferImageCopy c[2 * MFCS_MAX_LEVELS];
    uint64_t bytes;
    if (i->direct) return 0;
    const uint32_t n = regions(i, c, box, &bytes);
    if (n) vk.CmdCopyImageToBuffer(cb, i->image, VK_IMAGE_LAYOUT_GENERAL, i->buffer, n, c);
    return bytes;
}
void mvk_images_drop(struct mvk_images *l) {
    for (struct mvk_image *i = l->first, *n; i; i = n) {
        n = i->next;
        free(i);
    }
    l->first = NULL;
}
VkImageView mvk_image_view(struct mvk_use *u, const struct mvk_image *i, unsigned dim, int level) {
    static const VkImageViewType types[] = {[MF_AIR_TEX_2D] = VK_IMAGE_VIEW_TYPE_2D,
                                            [MF_AIR_TEX_1D] = VK_IMAGE_VIEW_TYPE_1D,
                                            [MF_AIR_TEX_1D_ARRAY] = VK_IMAGE_VIEW_TYPE_1D_ARRAY,
                                            [MF_AIR_TEX_CUBE] = VK_IMAGE_VIEW_TYPE_CUBE,
                                            [MF_AIR_TEX_2D_ARRAY] = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                            [MF_AIR_TEX_3D] = VK_IMAGE_VIEW_TYPE_3D,
                                            [MF_AIR_TEX_CUBE_ARRAY] = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
                                            [MF_AIR_TEX_2D_DEPTH] = VK_IMAGE_VIEW_TYPE_2D,
                                            [MF_AIR_TEX_2D_ARRAY_DEPTH] = VK_IMAGE_VIEW_TYPE_2D_ARRAY,
                                            [MF_AIR_TEX_CUBE_DEPTH] = VK_IMAGE_VIEW_TYPE_CUBE,
                                            [MF_AIR_TEX_2D_MS] = VK_IMAGE_VIEW_TYPE_2D,
                                            [MF_AIR_TEX_2D_MS_DEPTH] = VK_IMAGE_VIEW_TYPE_2D,
                                            [MF_AIR_TEX_CUBE_ARRAY_DEPTH] = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY,
                                            [MF_AIR_TEX_BUFFER] = VK_IMAGE_VIEW_TYPE_2D};
    if (dim >= sizeof types / sizeof *types) return VK_NULL_HANDLE;
    const VkImageViewType type = types[dim];
    const bool array = type >= VK_IMAGE_VIEW_TYPE_1D_ARRAY, cube = type == VK_IMAGE_VIEW_TYPE_CUBE;
    if (is_3d(&i->t) != (type == VK_IMAGE_VIEW_TYPE_3D)) return VK_NULL_HANDLE;
    if (cube && at_least_one(i->t.layers) < 6) return VK_NULL_HANDLE;
    const bool storage = level >= 0 && i->usage & VK_IMAGE_USAGE_STORAGE_BIT;
    const VkImageViewUsageCreateInfo use = {
        VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, NULL,
        storage ? VK_IMAGE_USAGE_STORAGE_BIT : i->usage & ~(VkImageUsageFlags)VK_IMAGE_USAGE_STORAGE_BIT};
    VkImageViewCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .pNext = &use,
                                .image = i->image,
                                .viewType = type,
                                .format = storage ? mvk_linear(i->f->vk) : i->f->vk,
                                .subresourceRange = {i->f->aspect, level < 0 ? 0 : (uint32_t)level,
                                                     level < 0 ? VK_REMAINING_MIP_LEVELS : 1, 0,
                                                     array  ? VK_REMAINING_ARRAY_LAYERS
                                                     : cube ? 6
                                                            : 1}};
    if (level < 0) {
        /* depth reads as (d, d, d, 1) */
        const bool depth = i->f->aspect & VK_IMAGE_ASPECT_DEPTH_BIT;
        const VkComponentSwizzle r = VK_COMPONENT_SWIZZLE_R;
        const VkComponentSwizzle own[4] = {r, depth ? r : VK_COMPONENT_SWIZZLE_G,
                                           depth ? r : VK_COMPONENT_SWIZZLE_B,
                                           depth ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_A};
        const uint32_t s = i->t.swizzle ? i->t.swizzle : MFCS_SWIZZLE_IDENTITY;
        VkComponentSwizzle *c = &ci.components.r;
        for (unsigned k = 0; k < 4; k++) {
            const uint32_t v = s >> 8 * k & 0xff;
            c[k] = v >= 2 && v < 6 ? own[v - 2]
                   : v == 1        ? VK_COMPONENT_SWIZZLE_ONE
                                   : VK_COMPONENT_SWIZZLE_ZERO;
        }
        /* a view to sample from is of one plane */
        if (depth) ci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    }
    struct mvk_object *o = mvk_use_object(u);
    if (!o || vk.CreateImageView(gpu.dev, &ci, NULL, &o->view) != VK_SUCCESS) return VK_NULL_HANDLE;
    return o->view;
}

/* --- samplers ------------------------------------------------------------ */
/* As decode_inline_sampler (malum-air2v3d/runtime/mfcs/compute_dispatch.inc), which says where the bits are from */
struct mfcs_sampler mvk_inline_sampler(uint64_t bits) {
    static const uint8_t addr[8] = {
        MFCS_ADDR_CLAMP_ZERO,   MFCS_ADDR_CLAMP_EDGE,        MFCS_ADDR_REPEAT,     MFCS_ADDR_MIRROR_REPEAT,
        MFCS_ADDR_CLAMP_BORDER, MFCS_ADDR_MIRROR_CLAMP_EDGE, MFCS_ADDR_CLAMP_EDGE, MFCS_ADDR_CLAMP_EDGE};
    static const uint8_t compare[16] = {0, 1, 3, 4, 6, 2, 5, 7, 0};
    return (struct mfcs_sampler){.valid = 1,
                                 .min_linear = bits >> 11 & 1,
                                 .mag_linear = bits >> 9 & 1,
                                 .addr_s = addr[bits & 7],
                                 .addr_t = addr[bits >> 3 & 7],
                                 .addr_r = addr[bits >> 6 & 7],
                                 .normalized = !(bits >> 15 & 1),
                                 .border = bits >> 56 & 3,
                                 .mip = bits >> 13 & 3,
                                 .compare = compare[bits >> 16 & 15],
                                 .lod_clamp = 1,
                                 .max_aniso = (uint8_t)((bits >> 20 & 15) + 1),
                                 .lod_min = _mesa_half_to_float((uint16_t)(bits >> 24)),
                                 .lod_max = _mesa_half_to_float((uint16_t)(bits >> 40))};
}
/* Samplers are few and live as long as the process. */
static struct cached {
    struct cached *next;
    struct mfcs_sampler s;
    bool shadow;
    VkSampler sampler;
} *samplers;
static bool same_sampler(const struct mfcs_sampler *a, const struct mfcs_sampler *b) {
    return a->min_linear == b->min_linear && a->mag_linear == b->mag_linear && a->addr_s == b->addr_s &&
           a->addr_t == b->addr_t && a->addr_r == b->addr_r && a->normalized == b->normalized &&
           a->border == b->border && a->mip == b->mip && a->compare == b->compare &&
           a->lod_clamp == b->lod_clamp && a->max_aniso == b->max_aniso && a->lod_min == b->lod_min &&
           a->lod_max == b->lod_max;
}
VkSampler mvk_sampler(const struct mfcs_sampler *given, bool compare) {
    static const VkSamplerAddressMode address[] = {
        [MFCS_ADDR_CLAMP_EDGE] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
        [MFCS_ADDR_MIRROR_CLAMP_EDGE] = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
        [MFCS_ADDR_REPEAT] = VK_SAMPLER_ADDRESS_MODE_REPEAT,
        [MFCS_ADDR_MIRROR_REPEAT] = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
        [MFCS_ADDR_CLAMP_ZERO] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
        [MFCS_ADDR_CLAMP_BORDER] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    static const VkBorderColor border[] = {
        VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
        VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK};
    /* an unbound sampler is Metal's default one */
    const struct mfcs_sampler s = given->valid ? *given : (struct mfcs_sampler){.valid = 1, .normalized = 1};

    if (s.addr_s > MFCS_ADDR_CLAMP_BORDER || s.addr_t > MFCS_ADDR_CLAMP_BORDER ||
        s.addr_r > MFCS_ADDR_CLAMP_BORDER)
        return VK_NULL_HANDLE;
    VkSamplerCreateInfo ci = {
        VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = s.mag_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .minFilter = s.min_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
        .mipmapMode = s.mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
        .addressModeU = address[s.addr_s], .addressModeV = address[s.addr_t],
        .addressModeW = address[s.addr_r], .anisotropyEnable = s.max_aniso > 1,
        .maxAnisotropy = s.max_aniso > 1 ? s.max_aniso : 1, .compareEnable = compare,
        .compareOp = (VkCompareOp)s.compare, /* the same numbers */
        .minLod = s.lod_clamp ? s.lod_min : 0, .maxLod = s.lod_clamp ? s.lod_max : VK_LOD_CLAMP_NONE,
        /* also for clamp to zero, as Apple's GPUs do it: the default is transparent black */
        .borderColor = border[s.border & 3]};
    /* Not mipmapped is level 0, but the choice between the two filters stays: Vulkan's way to say it */
    if (!s.mip) ci.minLod = 0, ci.maxLod = 0.25f;
    if (!s.normalized) {
        ci.unnormalizedCoordinates = VK_TRUE;
        ci.minFilter = ci.magFilter;
        ci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.minLod = ci.maxLod = 0;
        ci.anisotropyEnable = ci.compareEnable = VK_FALSE;
    }
    pthread_mutex_lock(&gpu.lock);
    struct cached *c = samplers;
    while (c && (c->shadow != compare || !same_sampler(&c->s, &s)))
        c = c->next;
    if (!c && (c = calloc(1, sizeof *c))) {
        c->s = s;
        c->shadow = compare;
        if (vk.CreateSampler(gpu.dev, &ci, NULL, &c->sampler) == VK_SUCCESS) {
            c->next = samplers;
            samplers = c;
        } else {
            free(c);
            c = NULL;
        }
    }
    const VkSampler r = c ? c->sampler : VK_NULL_HANDLE;
    pthread_mutex_unlock(&gpu.lock);
    return r;
}
