/* GOP framebuffer text console; see q8b_fbcon.h. */
#include "q8b_fbcon.h"

#include "q8b_font8x8.h"

#define GLYPH 8U

static void fill(const struct mq8b_fbcon *c, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t px) {
    for (uint32_t j = 0; j < h; ++j) {
        volatile uint32_t *line =
            (volatile uint32_t *)(uintptr_t)(c->base + (uint64_t)(y + j) * c->stride) + x;
        for (uint32_t i = 0; i < w; ++i)
            line[i] = px;
    }
}

static void clear_row(const struct mq8b_fbcon *c, uint32_t row) {
    uint32_t cell = GLYPH * c->scale;
    fill(c, 0, row * cell, c->cols * cell, cell, MQ8B_FBCON_BG);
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
    c->col = 0;
    c->row = 0;
    c->base = base;
    fill(c, 0, 0, width, height, MQ8B_FBCON_BG);
}

static void new_row(struct mq8b_fbcon *c) {
    c->col = 0;
    c->row = (c->row + 1U) % c->rows;
    clear_row(c, c->row);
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
    for (uint32_t gy = 0; gy < GLYPH; ++gy)
        for (uint32_t gx = 0; gx < GLYPH; ++gx)
            fill(c, x0 + gx * s, y0 + gy * s, s, s, (glyph[gy] >> gx) & 1U ? MQ8B_FBCON_FG : MQ8B_FBCON_BG);
    ++c->col;
}

void mq8b_fbcon_off(struct mq8b_fbcon *c) {
    c->base = 0;
}
