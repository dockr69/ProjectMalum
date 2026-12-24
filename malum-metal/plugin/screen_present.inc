/* screen_present.inc - the finished picture put on the screen by the GPU (the switch 'gpuscreen'; mvk_screen.c), and
 * the pointer over it. Part of MalumV3DMetal.m, included by texture_table.inc; with gPresentLock held. */

/* What the screen shows when the GPU wrote it: there is no copy of the picture, the texture is kept instead. */
static struct {
    bool valid;
    MalumV3DTexture *texture;
    MalumLayer layer;
    uint8_t *cpu;
    size_t width, height, pitch;
    uint64_t generation;
    MalumClip drawn; /* where the pointer is */
} gScreen;
static uint32_t gScreenPatch[MALUM_POINTER_SHOWN * MALUM_POINTER_SHOWN];

static void malum_screen_forget(void) {
    gScreen.valid = false;
    [gScreen.texture release];
    gScreen.texture = nil;
}

static inline void rv_tex_sync_for_cpu(MalumV3DTexture *t);
/* The texture's memory as the back end names it (app_encoder.inc). */
static bool malum_screen_source(MalumV3DTexture *texture, struct mfcs_texture *mt);

/* The CPU is about to read what of the picture is under this rectangle of the screen: memory may lack it. */
static void malum_screen_under(MalumV3DTexture *texture, MalumLayer layer, MalumClip r) {
    struct mfcs_texture mt;
    if (!layer.width || !layer.height || !malum_screen_source(texture, &mt)) return;
    const size_t from[2] = {layer.x, layer.y}, size[2] = {layer.width, layer.height},
                 pixels[2] = {mt.width, mt.height}, lo[2] = {r.left, r.top}, hi[2] = {r.right, r.bottom};
    struct mvk_screen_part part = {.handle = mt.handle, .source = mt.va + mt.offset, .width = mt.width,
                                   .height = mt.height, .pitch = mt.pitch, .format = (uint32_t)texture->_pixelFormat};
    uint32_t *box = part.box;
    for (unsigned i = 0; i < 2; ++i) {
        const size_t a = lo[i] > from[i] ? (lo[i] - from[i]) * pixels[i] / size[i] : 0;
        const size_t z = hi[i] > from[i] ? (hi[i] - from[i]) * pixels[i] / size[i] + 2 : 0; /* its neighbours, scaled */
        box[i] = (uint32_t)(a ? a - 1 : 0);
        box[i + 2] = (uint32_t)(z < pixels[i] ? z : pixels[i]);
    }
    if (box[0] < box[2] && box[1] < box[3]) mvk_plugin_screen_read(&part);
}

static MalumOverlay malum_screen_pointer(const MalumV3DTexture *texture, MalumLayer layer) {
    const MalumPresentKey key = {.src = {.width = texture->_width, .height = texture->_height}, .layer = layer};
    return malum_pointer_overlay(&gPointer, gPointerImage, &key, gPointerScaled);
}

/* The pointer moved and the picture did not: the CPU writes the rectangle it left and the one it is in. */
static void malum_screen_move(void) {
    if (!gScreen.valid || gScreen.cpu != gDisplay.cpu[0] || gScreen.generation != gDisplay.mode.generation) return;
    const MalumOverlay over = malum_screen_pointer(gScreen.texture, gScreen.layer);
    const MalumClip now = malum_screen_overlay_rect(&over, gScreen.width, gScreen.height);
    const MalumBitmap source = texture_bitmap(gScreen.texture);
    const MalumClip rects[2] = {gScreen.drawn, now};
    for (unsigned i = 0; i < 2; ++i) {
        const MalumClip r = rects[i];
        if (r.right <= r.left || r.bottom <= r.top) continue;
        const size_t width = r.right - r.left;
        malum_screen_under(gScreen.texture, gScreen.layer, r);
        malum_screen_compose(gScreenPatch, r, source, gScreen.layer, over);
        for (size_t row = r.top; row < r.bottom; ++row)
            malum_copy_to_slow(gScreen.cpu + gScreen.pitch * row + 4 * r.left, gScreenPatch + (row - r.top) * width,
                               4 * width);
    }
    gScreen.drawn = now;
}

/* false: not done, the CPU presents */
static bool malum_screen_present(MalumBitmap target, MalumV3DTexture *texture, MalumLayer layer, uint64_t generation) {
    const NSUInteger format = texture->_pixelFormat;
    if (!mvk_plugin_screen_on() || (format != 80 && format != 81 && format != 115) || !texture->_contents ||
        target.base != gDisplay.cpu[0])
        return false;
    struct mfcs_texture mt;
    if (!malum_screen_source(texture, &mt)) return false;
    struct mvk_screen_picture p = {.width = (uint32_t)target.width,
                                   .height = (uint32_t)target.height,
                                   .pitch = (uint32_t)target.pitch,
                                   .handle = mt.handle,
                                   .source = mt.va + mt.offset,
                                   .source_width = mt.width,
                                   .source_height = mt.height,
                                   .source_pitch = mt.pitch,
                                   .format = (uint32_t)format,
                                   .rect = {(uint32_t)layer.x, (uint32_t)layer.y, (uint32_t)layer.width,
                                            (uint32_t)layer.height}};
    const MalumOverlay over = malum_screen_pointer(texture, layer);
    const MalumClip rect = malum_screen_overlay_rect(&over, target.width, target.height);
    if (rect.right > rect.left && rect.bottom > rect.top) {
        /* in the same job as the picture, so that the pointer is never missing */
        malum_screen_under(texture, layer, rect);
        malum_screen_compose(gScreenPatch, rect, texture_bitmap(texture), layer, over);
        p.patch.x = (int32_t)rect.left, p.patch.y = (int32_t)rect.top;
        p.patch.w = (uint32_t)(rect.right - rect.left), p.patch.h = (uint32_t)(rect.bottom - rect.top);
        p.patch.pixels = gScreenPatch;
    }
    if (!mvk_plugin_screen_present(&p)) return false;
    [texture retain];
    [gScreen.texture release];
    gScreen.texture = texture;
    gScreen.layer = layer;
    gScreen.cpu = target.base;
    gScreen.width = target.width, gScreen.height = target.height, gScreen.pitch = target.pitch;
    gScreen.generation = generation;
    gScreen.drawn = rect;
    gScreen.valid = true;
    return true;
}
