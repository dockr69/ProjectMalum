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
        malum_screen_compose(gScreenPatch, r, source, gScreen.layer, over);
        for (size_t row = r.top; row < r.bottom; ++row)
            malum_copy_to_slow(gScreen.cpu + gScreen.pitch * row + 4 * r.left, gScreenPatch + (row - r.top) * width,
                               4 * width);
    }
    gScreen.drawn = now;
}

/* The texture's memory as the back end names it (app_encoder.inc). */
static bool malum_screen_source(MalumV3DTexture *texture, struct mfcs_texture *mt);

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
