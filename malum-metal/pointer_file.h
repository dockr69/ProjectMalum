#pragma once
/* The pointer for a screen whose compositor draws none (the Q8B): a helper in the user's session
 * (pointer/malum_pointer_feed.m) writes where the pointer is and what it looks like into MALUM_POINTER_PATH, the back
 * end reads it (malum-vk/backend/mvk_pointer.c), and the plug-in draws it over the presented picture (pointer.h).
 * A movement costs no desktop frame.
 *
 * The file is a MalumPointer followed by width * height premultiplied BGRA pixels. 'seq' is odd while the writer is at
 * it, and grows at least once a second while the helper lives. */
#include <stdbool.h>
#include <stdint.h>

#define MALUM_POINTER_PATH "/private/tmp/malum_pointer"
#define MALUM_POINTER_MAGIC 0x3152504du /* "MPR1" */
enum { MALUM_POINTER_SIDE = 128, MALUM_POINTER_SHOWN = 256 };

typedef struct {
    uint32_t magic, seq, visible;
    int32_t x, y;           /* the hot spot, in pixels of the desktop picture from its top left corner */
    uint32_t width, height; /* of the image */
    uint32_t scale;         /* image pixels per desktop picture pixel: 1 or 2 */
    int32_t hot_x, hot_y;   /* the hot spot in the image */
} MalumPointer;

/* Anything can be written into the file. */
static inline bool malum_pointer_valid(const MalumPointer *p) {
    const int32_t far = 1 << 20;
    return p->magic == MALUM_POINTER_MAGIC && !(p->seq & 1) && p->width && p->height &&
           p->width <= MALUM_POINTER_SIDE && p->height <= MALUM_POINTER_SIDE &&
           (p->scale == 1 || p->scale == 2) && p->x > -far && p->x < far && p->y > -far && p->y < far &&
           p->hot_x >= -MALUM_POINTER_SIDE && p->hot_x <= MALUM_POINTER_SIDE &&
           p->hot_y >= -MALUM_POINTER_SIDE && p->hot_y <= MALUM_POINTER_SIDE;
}
