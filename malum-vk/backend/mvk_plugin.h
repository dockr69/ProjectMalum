/* What the plug-in's device layer (malum-vk/plugin/gpu_device.h) asks of the back end. No Vulkan and no system header
 * besides these two: the plug-in is compiled without them. */
#ifndef MVK_PLUGIN_H
#define MVK_PLUGIN_H
#include <stdbool.h>
#include <stdint.h>

/* Is there a GPU? Asked once; the answer does not change while the process runs. */
bool mvk_plugin_open(void);
/* Whether an application gets the GPU: not one that cannot open it, nor any with the switch 'noappgpu' */
bool mvk_plugin_apps(void);
/* Whether queued passes share submissions (in WindowServer; off: 'nobatch') */
bool mvk_plugin_batching(void);
/* The queued passes, a finished picture, are handed over: mvk_plugin_run_picture on another thread runs them and waits
 * for the GPU, while the next picture is encoded here. false: not done ('nooverlap'), wait as for any other work. */
bool mvk_plugin_hand_over(void);
void mvk_plugin_run_picture(void);
/* A buffer, or an IOSurface's memory as one. false: refused */
bool mvk_plugin_create(uint64_t size, uint32_t *handle, uint64_t *address);
bool mvk_plugin_import(uint32_t surface, uint32_t *handle, uint64_t *address, uint64_t *size);
void mvk_plugin_release(uint32_t handle);
void mvk_plugin_texture(uint32_t handle); /* made for a texture alone; the CPU waits before it writes there */
/* Where the CPU sees it, for as long as the buffer lives; NULL: no such buffer */
void *mvk_plugin_map(uint32_t handle, uint64_t *size);
void mvk_plugin_sync(uint32_t handle);
/* A rectangle of 32-bit pixels between two addresses. Rows, width and height are in pixels. It has been copied when
 * this returns true; false: nothing has. */
struct mvk_plugin_copy {
    uint64_t src, dst;
    uint32_t src_row, dst_row, width, height;
};
bool mvk_plugin_copy(const struct mvk_plugin_copy *copy);

/* The screen (off with the switch 'nogpuscreen'): the finished picture is put there by the GPU, which needs the display's memory
 * from the kernel (boot-arg malum_gpu_screen). */
struct mvk_screen_picture {
    uint32_t width, height, pitch; /* the screen's, BGRX */
    uint32_t handle;               /* the picture's buffer */
    uint64_t source;               /* the address of its first pixel */
    uint32_t source_width, source_height, source_pitch;
    uint32_t format;  /* MTLPixelFormatBGRA8Unorm or its sRGB twin, whose bytes are shown as they are */
    uint32_t rect[4]; /* x, y, width, height on the screen: scaled when it is not the picture's size */
    /* pixels put over that, w * h of them: the pointer, composed by the caller. w 0: none */
    struct {
        int32_t x, y;
        uint32_t w, h;
        const uint32_t *pixels;
    } patch;
};
bool mvk_plugin_screen_on(void);
/* false: nothing was written; the caller shows the picture itself */
bool mvk_plugin_screen_present(const struct mvk_screen_picture *picture);

/* The CPU is about to read these pixels of a picture that is, or was, on the screen: its memory has them then. The rest
 * of it may be older (mvk_batch.c, "What stays"). */
struct mvk_screen_part {
    uint32_t handle;
    uint64_t source; /* the address of the picture's first pixel */
    uint32_t width, height, pitch, format; /* the picture's */
    uint32_t box[4]; /* x0, y0, x1, y1 */
};
void mvk_plugin_screen_read(const struct mvk_screen_part *part);

/* What the plug-in does on the CPU, counted with the back end's work (mvk_stats.c). The time in ns, or 0 while the
 * counters are off: then there is nothing to measure. */
uint64_t mvk_plugin_clock(void);
enum { MVK_STAGE_CLEAR, MVK_STAGE_READ, MVK_STAGE_WRITE, MVK_STAGE_PRESENT };
void mvk_plugin_count(unsigned stage, uint64_t ns, uint64_t bytes);
#endif
