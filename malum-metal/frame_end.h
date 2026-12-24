// frame_end.h - which of WindowServer's command buffers finishes a picture.
#ifndef MALUM_FRAME_END_H
#define MALUM_FRAME_END_H
#include <stdbool.h>

/* SkyLight commits the command buffer that finishes a frame (MetalContext::EndUpdate). QuartzCore also commits, in the
 * middle of drawing one: CA::OGL::MetalContext::set_surface flushes before a blur, and what follows (the digits of the
 * AirPlay code, seen on the Q8B) goes into a second command buffer up to 0.1 s later. Shown at that point, the picture
 * lacks what the second one draws, and the screen flickers.
 *
 * If only QuartzCore ever commits, its commits are the finished frames: after this many in a row they are shown. */
enum { MALUM_FRAME_PARTS = 16 };

typedef struct {
    unsigned parts; /* commits by QuartzCore since the last one by SkyLight */
} MalumFrameEnd;

/* For each commit; true: the picture is finished. */
static inline bool malum_frame_finished(MalumFrameEnd *s, bool by_quartzcore) {
    if (!by_quartzcore) {
        s->parts = 0;
        return true;
    }
    if (s->parts >= MALUM_FRAME_PARTS) return true;
    ++s->parts;
    return false;
}
#endif
