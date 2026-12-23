/* Host driver for malum-xlate/q8b/q8b_fbcon.c, used by tests/test_q8b_fbcon.py.
 *
 *   render WIDTH HEIGHT STRIDE TEXT   init on a buffer pre-filled with 0xdeadbeef, print TEXT (C escapes
 *                                     \n and \r are decoded, \o calls mq8b_fbcon_off), then print "on|off scale cols rows col row"
 *                                     and the screen as one line per scanline: '#' foreground, '.'
 *                                     background, 'x' untouched (stride padding must stay 'x')
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q8b_fbcon.h"

unsigned long g_stores; /* framebuffer stores by q8b_fbcon.c */

int main(int argc, char **argv) {
    if (argc != 6 || (strcmp(argv[1], "render") && strcmp(argv[1], "stores"))) {
        fprintf(stderr, "usage: see the header comment\n");
        return 2;
    }
    uint32_t w = (uint32_t)strtoul(argv[2], NULL, 0), h = (uint32_t)strtoul(argv[3], NULL, 0);
    uint32_t stride = (uint32_t)strtoul(argv[4], NULL, 0);
    size_t words = (size_t)stride / 4 * h;
    uint32_t *fb = malloc(words * 4 + 4);
    if (!fb) return 2;
    for (size_t i = 0; i < words; ++i)
        fb[i] = 0xdeadbeefU;
    struct mq8b_fbcon c;
    mq8b_fbcon_init(&c, (uint64_t)(uintptr_t)fb, stride, w, h);
    if (c.base) /* the loader hands over a cleared screen */
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
                fb[(size_t)y * (stride / 4) + x] = MQ8B_FBCON_BG;
    for (const char *s = argv[5]; *s; ++s) {
        char ch = *s;
        if (ch == '\\' && s[1] == 'o') {
            ++s;
            mq8b_fbcon_off(&c);
            continue;
        }
        if (ch == '\\' && (s[1] == 'n' || s[1] == 'r')) ch = *++s == 'n' ? '\n' : '\r';
        mq8b_fbcon_putc(&c, ch);
    }
    printf("%s %u %u %u %u %u\n", c.base ? "on" : "off", c.scale, c.cols, c.rows, c.col, c.row);
    if (!strcmp(argv[1], "stores")) {
        printf("%lu\n", g_stores);
        free(fb);
        return 0;
    }
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < stride / 4; ++x) {
            uint32_t px = fb[(size_t)y * (stride / 4) + x];
            putchar(px == MQ8B_FBCON_FG ? '#' : px == MQ8B_FBCON_BG ? '.' : 'x');
        }
        putchar('\n');
    }
    free(fb);
    return 0;
}
