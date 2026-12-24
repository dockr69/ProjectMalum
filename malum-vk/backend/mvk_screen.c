/* The screen: the display's memory as a buffer (mvk_surface_screen), written by the GPU in one submission. A picture of
 * the screen's size is copied buffer to buffer; another size is scaled by a blit between linear images. The batch is
 * run first, so that the picture is in memory. */
#include "mvk.h"
#include "mvk_plugin.h"

static struct {
    pthread_mutex_t lock;
    uint32_t handle;
    uint64_t size;
    uint32_t cleared[4]; /* the rect whose surroundings are black */
} screen = {.lock = PTHREAD_MUTEX_INITIALIZER};

bool mvk_plugin_screen_on(void) {
    return !mvk_switched("nogpuscreen");
}

/* A linear image on the screen's memory; VK_NULL_HANDLE when its rows would not be the display's. */
static VkImage screen_image(struct mvk_use *u, const struct mvk_bo *bo, const struct mvk_screen_picture *p) {
    struct mvk_object *o = mvk_use_object(u);
    if (!o || !mvk_format_linear(VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_FEATURE_2_BLIT_DST_BIT)) return VK_NULL_HANDLE;
    const VkExternalMemoryImageCreateInfo from = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL,
                                                  mvk_surface_handle};
    const VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                  .pNext = &from,
                                  .imageType = VK_IMAGE_TYPE_2D,
                                  .format = VK_FORMAT_B8G8R8A8_UNORM,
                                  .extent = {p->width, p->height, 1},
                                  .mipLevels = 1,
                                  .arrayLayers = 1,
                                  .samples = VK_SAMPLE_COUNT_1_BIT,
                                  .tiling = VK_IMAGE_TILING_LINEAR,
                                  .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    if (vk.CreateImage(gpu.dev, &ci, NULL, &o->image) != VK_SUCCESS) return VK_NULL_HANDLE;
    VkSubresourceLayout l;
    vk.GetImageSubresourceLayout(gpu.dev, o->image, &(VkImageSubresource){VK_IMAGE_ASPECT_COLOR_BIT, 0, 0}, &l);
    VkMemoryRequirements r;
    vk.GetImageMemoryRequirements(gpu.dev, o->image, &r);
    if (l.rowPitch != p->pitch || l.offset || r.size > bo->size || !(r.memoryTypeBits >> gpu.surface_type & 1) ||
        vk.BindImageMemory(gpu.dev, o->image, bo->memory, 0) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    return o->image;
}

/* Where the picture is written: its rectangle on the screen without the patch's, in up to four pieces (x0, y0, x1, y1).
 * The display reads this memory all the time. Written under the patch first, the pointer was gone until the patch
 * followed, and flickered. A scaled picture is one piece: its pieces would not begin at whole pixels. */
unsigned mvk_screen_around(const struct mvk_screen_picture *p, uint32_t out[4][4]) {
    const int64_t x0 = p->rect[0], y0 = p->rect[1], x1 = x0 + p->rect[2], y1 = y0 + p->rect[3];
    int64_t l = p->patch.x, t = p->patch.y, r = l + p->patch.w, b = t + p->patch.h;
    l = l > x0 ? l : x0, t = t > y0 ? t : y0, r = r < x1 ? r : x1, b = b < y1 ? b : y1;
    const bool one = !p->patch.w || !p->patch.pixels || l >= r || t >= b || p->rect[2] != p->source_width ||
                     p->rect[3] != p->source_height;
    if (one) l = r = x1, t = b = y1;
    const int64_t piece[4][4] = {{x0, y0, x1, t}, {x0, t, l, b}, {r, t, x1, b}, {x0, b, x1, y1}};
    unsigned n = 0;
    for (unsigned i = 0; i < 4; i++) {
        if (piece[i][0] >= piece[i][2] || piece[i][1] >= piece[i][3]) continue;
        for (unsigned k = 0; k < 4; k++)
            out[n][k] = (uint32_t)piece[i][k];
        n++;
    }
    return n;
}

/* The picture, scaled, into its place on the screen. */
static bool blit(struct mvk_use *u, VkCommandBuffer cb, const struct mvk_bo *to, const struct mvk_image *from,
                 const struct mvk_screen_picture *p) {
    const VkImage target = screen_image(u, to, p);
    if (!target) return false;
    const struct mfcs_texture t = {.handle = p->handle,
                                   .va = p->source,
                                   .width = p->source_width,
                                   .height = p->source_height,
                                   .pitch = p->source_pitch,
                                   .pixel_format = p->format == 115 ? 115 : 80};
    struct mvk_images list = {0};
    char err[200];
    if (!from) from = mvk_image_get(&list, u, cb, &t, VK_IMAGE_USAGE_SAMPLED_BIT, true, err, sizeof err);
    if (!from) {
        mvk_log(err);
        return false;
    }
    const VkImageMemoryBarrier2 b = {
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, /* linear: what the screen has around the picture stays */
        .newLayout = VK_IMAGE_LAYOUT_GENERAL,
        .image = target,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vk.CmdPipelineBarrier2(cb, &(VkDependencyInfo){VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                                                   .pImageMemoryBarriers = &b});
    mvk_barrier(cb);
    const VkImageSubresourceLayers all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const bool scaled = p->rect[2] != p->source_width || p->rect[3] != p->source_height;
    uint32_t piece[4][4];
    const unsigned n = mvk_screen_around(p, piece);
    VkImageBlit r[4];
    for (unsigned i = 0; i < n; i++) {
        const int32_t x0 = (int32_t)piece[i][0], y0 = (int32_t)piece[i][1], x1 = (int32_t)piece[i][2],
                      y1 = (int32_t)piece[i][3], x = (int32_t)p->rect[0], y = (int32_t)p->rect[1];
        r[i] = (VkImageBlit){all, {{x0 - x, y0 - y, 0}, {x1 - x, y1 - y, 1}}, all, {{x0, y0, 0}, {x1, y1, 1}}};
        if (scaled) r[i].srcOffsets[1] = (VkOffset3D){(int32_t)p->source_width, (int32_t)p->source_height, 1};
    }
    if (n)
        vk.CmdBlitImage(cb, from->image, VK_IMAGE_LAYOUT_GENERAL, target, VK_IMAGE_LAYOUT_GENERAL, n, r,
                        VK_FILTER_LINEAR);
    mvk_images_drop(&list);
    return true;
}

/* The picture at its own size: rows of the buffer to rows of the screen. */
static bool copy(VkCommandBuffer cb, struct mvk_use *u, const struct mvk_bo *from, uint64_t at,
                 const struct mvk_bo *to, const struct mvk_screen_picture *p) {
    uint32_t piece[4][4], n = 0;
    const unsigned pieces = mvk_screen_around(p, piece);
    VkBufferCopy *rows = malloc(2ull * p->rect[3] * sizeof *rows); /* left and right of the patch */
    if (!rows) return false;
    for (unsigned i = 0; i < pieces; i++) {
        const uint32_t *q = piece[i];
        const bool whole = q[2] - q[0] == p->width && p->source_pitch == p->pitch; /* one run of memory */
        for (uint32_t y = q[1]; y < q[3]; y = whole ? q[3] : y + 1)
            rows[n++] = (VkBufferCopy){at + (uint64_t)p->source_pitch * (y - p->rect[1]) + 4ull * (q[0] - p->rect[0]),
                                       (uint64_t)p->pitch * y + 4ull * q[0],
                                       whole ? (uint64_t)p->pitch * (q[3] - y) : 4ull * (q[2] - q[0])};
    }
    mvk_use_range(u, from->buffer, at, at + (uint64_t)p->source_pitch * p->source_height, false);
    if (n) vk.CmdCopyBuffer(cb, from->buffer, to->buffer, n, rows);
    free(rows);
    return true;
}

/* The patch's rows that are on the screen. */
static bool patch(VkCommandBuffer cb, struct mvk_use *u, const struct mvk_bo *to,
                  const struct mvk_screen_picture *p) {
    const int64_t x0 = p->patch.x > 0 ? p->patch.x : 0, y0 = p->patch.y > 0 ? p->patch.y : 0;
    int64_t x1 = (int64_t)p->patch.x + p->patch.w, y1 = (int64_t)p->patch.y + p->patch.h;
    if (x1 > p->width) x1 = p->width;
    if (y1 > p->height) y1 = p->height;
    if (!p->patch.w || !p->patch.pixels || x0 >= x1 || y0 >= y1) return true;
    VkBuffer buffer;
    uint64_t offset;
    uint32_t *held = mvk_use_upload(u, 4ull * p->patch.w * p->patch.h, &buffer, &offset);
    if (!held) return false;
    memcpy(held, p->patch.pixels, 4ull * p->patch.w * p->patch.h);
    mvk_barrier(cb); /* over the picture */
    for (int64_t y = y0; y < y1; y++) {
        const VkBufferCopy row = {offset + 4ull * ((uint64_t)(y - p->patch.y) * p->patch.w + (uint64_t)(x0 - p->patch.x)),
                                  (uint64_t)p->pitch * (uint64_t)y + 4ull * (uint64_t)x0, 4ull * (uint64_t)(x1 - x0)};
        vk.CmdCopyBuffer(cb, buffer, to->buffer, 1, &row);
    }
    return true;
}

static bool present(const struct mvk_screen_picture *p) {
    const uint32_t *r = p->rect;
    const bool half = p->format == 115; /* RGBA16Float, a real display's desktop: its values are encoded for the screen */
    const uint64_t row = (half ? 8ull : 4ull) * p->source_width;
    if ((p->format != 80 && p->format != 81 && !half) || !p->source_width || !p->source_height || p->pitch < 4ull * p->width ||
        p->pitch % 4 || p->source_pitch % 4 || p->source_pitch < row || !r[2] || !r[3] ||
        r[0] >= p->width || r[1] >= p->height || r[2] > p->width - r[0] || r[3] > p->height - r[1])
        return false;
    const uint64_t size = (uint64_t)p->pitch * p->height;
    if (screen.size != size) {
        mvk_bo_release(screen.handle);
        screen.handle = mvk_bo_screen(size);
        screen.size = screen.handle ? size : 0;
        memset(screen.cleared, 0, sizeof screen.cleared);
        if (!screen.handle) return false;
    }
    struct mvk_use u;
    if (!mvk_use_begin(&u, NULL, 0)) return false;
    /* another thread may be encoding the next picture: that stays pending */
    struct mvk_image image;
    struct mvk_bo source;
    uint64_t first = 0;
    const bool stays = mvk_bo_get(p->handle, &source) && mvk_bo_at(&source, p->source, &first) &&
                       mvk_batch_shown(p->handle, &u, &image) && image.base + image.t.offset == first &&
                       image.t.width == p->source_width && image.t.height == p->source_height &&
                       (image.t.pixel_format == 115) == half;
    if (stays)
        MVK_COUNT(stays_shown, 1);
    else
        mvk_batch_settle(p->handle);
    struct mvk_bo to, from;
    uint64_t at = 0;
    VkCommandBuffer cb = mvk_use_commands(&u);
    bool ok = cb && mvk_use_bo(&u, screen.handle, &to) && mvk_use_memory(&u, p->handle, &from) &&
              mvk_bo_at(&from, p->source, &at) &&
              at + (uint64_t)p->source_pitch * (p->source_height - 1) + row <= from.size;
    if (ok) {
        mvk_barrier(cb);
        const bool all = r[2] == p->width && r[3] == p->height;
        if (!all && memcmp(screen.cleared, r, sizeof screen.cleared)) {
            vk.CmdFillBuffer(cb, to.buffer, 0, VK_WHOLE_SIZE, 0);
            mvk_barrier(cb);
        }
        ok = !stays && !half && r[2] == p->source_width && r[3] == p->source_height ? copy(cb, &u, &from, at, &to, p)
                                                                 : blit(&u, cb, &to, stays ? &image : NULL, p);
        ok = ok && patch(cb, &u, &to, p);
        mvk_barrier(cb);
        ok = ok && mvk_run(&u, &cb, 1, NULL, 0);
    }
    if (ok)
        memcpy(screen.cleared, r, sizeof screen.cleared);
    else
        memset(screen.cleared, 0, sizeof screen.cleared);
    mvk_use_end(&u);
    return ok;
}

void mvk_plugin_screen_read(const struct mvk_screen_part *part) {
    if (!mvk_batch_read(part)) mvk_batch_settle(part->handle);
}

void mvk_screen_close(void) {
    pthread_mutex_lock(&screen.lock);
    mvk_bo_release(screen.handle);
    screen.handle = 0, screen.size = 0;
    pthread_mutex_unlock(&screen.lock);
}

bool mvk_plugin_screen_present(const struct mvk_screen_picture *p) {
    if (!mvk_open(NULL, 0)) return false;
    const uint64_t start = mvk_now();
    pthread_mutex_lock(&screen.lock);
    const bool ok = present(p);
    pthread_mutex_unlock(&screen.lock);
    if (ok && mvk_passlog()) {
        char line[120];
        snprintf(line, sizeof line, "screen: %ux%u %s %ux%u in %.2f ms", p->source_width, p->source_height,
                 p->rect[2] == p->source_width && p->rect[3] == p->source_height ? "copied to" : "scaled to",
                 p->rect[2], p->rect[3], (double)(mvk_now() - start) / 1e6);
        mvk_log(line);
    }
    return ok;
}
