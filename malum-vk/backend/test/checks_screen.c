/* The screen as the GPU writes it (mvk_screen.c): the same size is copied, another size is scaled, what the picture
 * leaves of the screen is black, and the patch (the pointer) lies over both. */
#include "checks.h"
#include "mvk_plugin.h"

enum { W = 64, H = 48 };

static uint32_t picture(uint32_t x, uint32_t y) {
    return 0xff000000u | (x * 3) << 16 | (y * 5) << 8 | ((x ^ y) & 255);
}
/* a source surface of this size; 0: none */
static uint32_t source(uint32_t w, uint32_t h, struct mvk_screen_picture *p) {
    const uint32_t handle = mvk_bo_import(test_surface(w, h));
    struct mvk_bo bo;
    if (!mvk_bo_get(handle, &bo)) return 0;
    *p = (struct mvk_screen_picture){.width = W,
                                     .height = H,
                                     .pitch = 4 * W,
                                     .handle = handle,
                                     .source = bo.address,
                                     .source_width = w,
                                     .source_height = h,
                                     .source_pitch = 4 * w,
                                     .format = 80,
                                     .rect = {0, 0, W, H}};
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            ((uint32_t *)bo.map)[y * w + x] = picture(x * (W / w), y * (H / h));
    return handle;
}

void checks_screen(void) {
    if (!test_has_screen) return; /* on the board it is the one somebody looks at */
    struct mvk_screen_picture p;
    for (unsigned direct = 0; direct < 2; direct++) {
        mvk_direct_force((int)direct);
        uint32_t handle = source(W, H, &p);
        const bool shown = handle && mvk_plugin_screen_present(&p);
        expect(shown, "a picture of the screen's size on the screen");
        const uint32_t *screen = test_screen_memory();
        if (!shown || !screen) break;
        bool same = true;
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++)
                same &= screen[y * W + x] == picture(x, y);
        expect(same, "the screen has the picture's pixels");

        /* a patch that reaches past the screen's corner */
        static uint32_t patch[8 * 8];
        for (unsigned i = 0; i < 64; i++)
            patch[i] = 0xff000000u + i;
        p.patch.x = W - 4, p.patch.y = H - 3, p.patch.w = 8, p.patch.h = 8, p.patch.pixels = patch;
        expect(mvk_plugin_screen_present(&p), "a picture with a patch");
        same = true;
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++) {
                const bool under = x >= W - 4 && y >= H - 3;
                same &= screen[y * W + x] == (under ? patch[(y - (H - 3)) * 8 + x - (W - 4)] : picture(x, y));
            }
        expect(same, "the patch lies over the picture, as far as the screen reaches");
        /* in the middle: the display never sees the picture where the patch is */
        p.patch.x = 20, p.patch.y = 10;
        expect(mvk_plugin_screen_present(&p), "a picture with a patch in the middle");
        uint32_t piece[4][4];
        const unsigned n = mvk_screen_around(&p, piece);
        bool once = n == 4;
        same = true;
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++) {
                const bool under = x >= 20 && x < 28 && y >= 10 && y < 18;
                unsigned written = 0;
                for (unsigned i = 0; i < n; i++)
                    written += x >= piece[i][0] && y >= piece[i][1] && x < piece[i][2] && y < piece[i][3];
                once &= written == !under;
                same &= screen[y * W + x] == (under ? patch[(y - 10) * 8 + x - 20] : picture(x, y));
            }
        expect(same, "both are there");
        expect(once, "the picture is written once everywhere but under the patch");
        mvk_bo_release(handle);

        /* half the size, into a part of the screen */
        handle = source(W / 2, H / 2, &p);
        struct mvk_bo bo;
        if (mvk_bo_get(handle, &bo))
            for (uint32_t i = 0; i < W / 2 * H / 2; i++)
                ((uint32_t *)bo.map)[i] = 0xff336699u;
        p.rect[0] = 8, p.rect[1] = 4, p.rect[2] = 48, p.rect[3] = 40;
        expect(handle && mvk_plugin_screen_present(&p), "a picture that is scaled");
        same = true;
        for (uint32_t y = 0; y < H; y++)
            for (uint32_t x = 0; x < W; x++) {
                const bool in = x >= 8 && x < 56 && y >= 4 && y < 44;
                same &= screen[y * W + x] == (in ? 0xff336699u : 0u);
            }
        expect(same, "scaled into its place, the rest black");
        mvk_bo_release(handle);
    }
    /* half float: 0, a half, 1 and more than 1 */
    for (unsigned direct = 0; direct < 2; direct++) {
        mvk_direct_force((int)direct);
        uint32_t wide = source(W * 2, H, &p); /* W pixels of eight bytes */
        struct mvk_bo bo;
        static const uint16_t values[4] = {0, 0x3800, 0x3c00, 0x4000};
        static const uint8_t bytes[4] = {0, 128, 255, 255};
        if (mvk_bo_get(wide, &bo))
            for (uint32_t i = 0; i < W * H; i++) {
                const uint16_t px[4] = {values[i % 4], values[i / 4 % 4], values[i / W % 4], 0x3c00};
                memcpy((uint8_t *)bo.map + 8 * i, px, 8);
            }
        p.source_width = W, p.format = 115;
        expect(wide && mvk_plugin_screen_present(&p), "a half-float picture on the screen");
        const uint8_t *screen = test_screen_memory();
        bool near = screen != NULL;
        for (uint32_t i = 0; near && i < W * H; i++)
            near = abs(screen[4 * i] - bytes[i / W % 4]) <= 1 && abs(screen[4 * i + 1] - bytes[i / 4 % 4]) <= 1 &&
                   abs(screen[4 * i + 2] - bytes[i % 4]) <= 1;
        expect(near, "its values as bytes, blue first");
        mvk_bo_release(wide);
    }
    mvk_direct_force(-1);
    uint32_t handle = source(W, H, &p);
    p.format = 70;
    expect(!mvk_plugin_screen_present(&p), "a picture of another format is the CPU's");
    p.format = 80, p.rect[2] = W + 1;
    expect(!mvk_plugin_screen_present(&p), "a picture that is larger than the screen is the CPU's");
    mvk_bo_release(handle);
    mvk_screen_close();
}
