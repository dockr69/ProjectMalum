/* Text console on the UEFI GOP framebuffer, for the Q8B EL2 stub (gate G6 fallback).
 *
 * The stub runs with its MMU off, so every framebuffer access is a Device-nGnRnE store: only aligned
 * 32- and 64-bit volatile writes, no reads, no memset, and as few as possible (about 0.5 us each on the board, and
 * XNU waits for every character of its boot log). Pixels are grey on black (R = G = B), so RGBX and BGRX
 * GOP formats look the same. At the bottom the cursor wraps to the top instead of scrolling (a scroll
 * would read the framebuffer back); the row being written is cleared first, as is the row after it,
 * so the newest line is always followed by a blank one.
 *
 * Single writer: the stub only runs one CPU until PSCI CPU_ON exists (Stage 2 needs a lock here).
 * Host-testable: tests/q8b_fbcon_harness.c renders into a malloc'ed buffer.
 */
#ifndef MALUM_Q8B_FBCON_H
#define MALUM_Q8B_FBCON_H

#include <stdint.h>

#define MQ8B_FBCON_FG 0x00c0c0c0U
#define MQ8B_FBCON_BG 0x00000000U

#define MQ8B_FBCON_MAX_ROWS 512U

struct mq8b_fbcon {
    uint64_t base;   /* 0: console off */
    uint32_t stride; /* bytes per scanline */
    uint32_t width, height;
    uint32_t scale; /* each font pixel becomes scale x scale screen pixels */
    uint32_t cols, rows;
    uint32_t col, row;
    uint16_t used[MQ8B_FBCON_MAX_ROWS]; /* columns with text, from the left; the rest of a row is background */
};

/* Starts at the top left of a screen the loader has cleared (gop_clear, efi_gop.c). Leaves the console off (base 0) if the geometry
 * cannot hold one 8x8 character or the stride is not a multiple of 4 that covers the width. */
void mq8b_fbcon_init(struct mq8b_fbcon *c, uint64_t base, uint32_t stride, uint32_t width, uint32_t height);
/* '\n' starts a new row, '\r' returns to column 0, other bytes outside U+0020..U+007E print as '?'. */
void mq8b_fbcon_putc(struct mq8b_fbcon *c, char ch);
/* Stops drawing for good and leaves the screen as it is: the desktop owns the framebuffer now. */
void mq8b_fbcon_off(struct mq8b_fbcon *c);

#endif
