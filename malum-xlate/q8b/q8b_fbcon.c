/* GOP framebuffer text console; see q8b_fbcon.h. */
#include "q8b_fbcon.h"

#include "q8b_font8x8.h"

#define GLYPH 8U

#ifndef MQ8B_FBCON_COUNT_STORE
#define MQ8B_FBCON_COUNT_STORE() /* the host test counts the stores */
#endif

static void fill(const struct mq8b_fbcon *c, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    for (uint32_t j = 0; j < h; ++j) {
        uint64_t p = c->base + (uint64_t)(y + j) * c->stride + 4ULL * x;
        const uint64_t end = p + 4ULL * w;
        while (p < end) {
            MQ8B_FBCON_COUNT_STORE();
            if ((p & 7U) == 0 && end - p >= 8U) {
                *(volatile uint64_t *)(uintptr_t)p = (uint64_t)px << 32 | px;
                p += 8U;
            } else {
                *(volatile uint32_t *)(uintptr_t)p = px;
                p += 4U;
            }
        }
    }
}

/* Only the columns that carry text: a whole 4K row is 61440 pixels. */
static void clear_row(struct mq8b_fbcon *c, uint32_t row) {
    uint32_t cell = GLYPH * c->scale;
    fill(c, 0, row * cell, c->used[row] * cell, cell, MQ8B_FBCON_BG);
    c->used[row] = 0;
}

void mq8b_fbcon_init(struct mq8b_fbcon *c, uint64_t base, uint32_t stride, uint32_t width, uint32_t height) {
    c->base = 0;
    if (base == 0 || (base & 3U) || (stride & 3U) || width < GLYPH || height < GLYPH || stride / 4U < width)
        return;
    c->stride = stride;
    c->width = width;
    c->height = height;
    c->scale = (width >= 1280U && height >= 720U) ? 2U : 1U;
    c->cols = width / (GLYPH * c->scale);
    c->rows = height / (GLYPH * c->scale);
    if (c->rows > MQ8B_FBCON_MAX_ROWS) c->rows = MQ8B_FBCON_MAX_ROWS;
    if (c->cols > 0xffffU) c->cols = 0xffffU;
    for (uint32_t i = 0; i < c->rows; ++i)
        c->used[i] = 0;
    c->col = 0;
    c->row = 0;
    c->base = base;
}

static void new_row(struct mq8b_fbcon *c) {
    c->col = 0;
    c->row = (c->row + 1U) % c->rows;
    clear_row(c, c->row); /* empty already unless there is only one row */
    if (c->rows > 1U) clear_row(c, (c->row + 1U) % c->rows);
}

void mq8b_fbcon_putc(struct mq8b_fbcon *c, char ch) {
    if (c->base == 0) return;
    if (ch == '\n') {
        new_row(c);
        return;
    }
    if (ch == '\r') {
        c->col = 0;
        return;
    }
    if (c->col >= c->cols) new_row(c);
    unsigned char u = (unsigned char)ch;
    if (u < MQ8B_FONT_FIRST || u > MQ8B_FONT_LAST) u = '?';
    const uint8_t *glyph = mq8b_font8x8[u - MQ8B_FONT_FIRST];
    uint32_t s = c->scale, x0 = c->col * GLYPH * s, y0 = c->row * GLYPH * s;
    const int fresh = c->col >= c->used[c->row]; /* the cell is background: only the glyph's own pixels */
    for (uint32_t gy = 0; gy < GLYPH; ++gy)
        for (uint32_t gx = 0; gx < GLYPH; ++gx) {
            const int on = (glyph[gy] >> gx) & 1U;
            if (on || !fresh) fill(c, x0 + gx * s, y0 + gy * s, s, s, on ? MQ8B_FBCON_FG : MQ8B_FBCON_BG);
        }
    ++c->col;
    if (fresh) c->used[c->row] = (uint16_t)c->col;
}

void mq8b_fbcon_off(struct mq8b_fbcon *c) {
    c->base = 0;
}
