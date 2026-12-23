/* CPU rasteriser: whole rows of an upright picture at once.
 * Part of MalumV3DMetal.m, which is compiled as a whole. Only with MALUM_CPU_COMPOSITOR.
 *
 * Most pixels of a frame come from windows and pictures without rotation, or from one colour. rv_raster_tri() works on
 * them pixel by pixel through every format and effect it knows. Here a row goes through in steps - coordinates, texels
 * as BGRA, filter, colour, blend, write - with the same arithmetic in vectors, so the result is the same to the bit. */
#include "slow_copy.h"
#include <arm_neon.h>

/* Scratch of one band. Without it (R->lines NULL) rows are drawn pixel by pixel. */
typedef struct RvLines {
    size_t room;   /* pixels in each of these */
    float *u;      /* texture coordinate of each pixel */
    uint32_t *src; /* its colour */
    uint32_t *dst; /* the target's */
    uint8_t *raw;  /* a row as stored, 8 bytes a pixel, for room or texels */
    size_t raws;
    size_t texels; /* capacity of line[] */
    uint32_t *line[2];
    const uint8_t *base[2]; /* what is in line[]: row y of the texture at base, columns [x0, x1) */
    int y[2], x0[2], x1[2];
} RvLines;

static void rv_lines_free(RvLines *l) {
    free(l->u), free(l->src), free(l->dst), free(l->raw), free(l->line[0]), free(l->line[1]);
    memset(l, 0, sizeof *l);
}

static void rv_lines_forget(RvLines *l) {
    l->base[0] = l->base[1] = NULL;
}

static int rv_lines_room(RvLines *l, size_t pixels, size_t texels) {
    if (l->room < pixels) {
        free(l->u), free(l->src), free(l->dst);
        l->u = (float *)malloc(4 * pixels);
        l->src = (uint32_t *)malloc(4 * pixels);
        l->dst = (uint32_t *)malloc(4 * pixels);
        l->room = l->u && l->src && l->dst ? pixels : 0;
    }
    if (l->texels < texels) {
        free(l->line[0]), free(l->line[1]);
        l->line[0] = (uint32_t *)malloc(4 * texels);
        l->line[1] = (uint32_t *)malloc(4 * texels);
        l->texels = l->line[0] && l->line[1] ? texels : 0;
        rv_lines_forget(l);
    }
    const size_t most = pixels > texels ? pixels : texels;
    if (l->raws < most) {
        free(l->raw);
        l->raw = (uint8_t *)malloc(8 * most);
        l->raws = l->raw ? most : 0;
    }
    return l->room >= pixels && l->texels >= texels && l->raws >= most;
}

/* malum_read_alpha() and malum_write() for a row; a constant format in each call lets the compiler make vectors */
static inline __attribute__((always_inline)) void
rv_read_format(uint32_t *out, const uint8_t *row, const uint8_t *alpha, size_t x, size_t n, size_t format) {
    for (size_t i = 0; i < n; ++i)
        out[i] = malum_read_alpha(row, alpha, x + i, format);
}
static void rv_read_row(uint32_t *out, uint8_t *raw, const uint8_t *row, const uint8_t *alpha, size_t x,
                        size_t n, size_t format) {
    const size_t bpp = malum_bpp(format);
    if (format == 80 || format == 81) return malum_copy_from_slow(out, row + 4 * x, 4 * n);
    malum_copy_from_slow(raw, row + bpp * x, bpp * n);
    if (alpha) alpha += x;
    switch (format) {
    case 70:
    case 71:
        rv_read_format(out, raw, NULL, 0, n, 70);
        return;
    case 554:
    case 555:
        rv_read_format(out, raw, NULL, 0, n, 554);
        return;
    case 552:
    case 553:
        rv_read_format(out, raw, NULL, 0, n, 552);
        return;
    case 115:
        rv_read_format(out, raw, NULL, 0, n, 115);
        return;
    default:
        rv_read_format(out, raw, alpha, 0, n, format);
        return;
    }
}
static inline __attribute__((always_inline)) void rv_write_format(uint8_t *row, const uint32_t *in, size_t x,
                                                                  size_t n, size_t format) {
    for (size_t i = 0; i < n; ++i)
        malum_write(row, x + i, format, in[i]);
}
static void rv_write_row(uint8_t *row, uint8_t *raw, const uint32_t *in, size_t x, size_t n, size_t format) {
    const size_t bpp = malum_bpp(format);
    if (format == 80 || format == 81) return malum_copy_to_slow(row + 4 * x, in, 4 * n);
    switch (format) {
    case 70:
    case 71:
        rv_write_format(raw, in, 0, n, 70);
        break;
    case 554:
    case 555:
        rv_write_format(raw, in, 0, n, 554);
        break;
    default:
        rv_write_format(raw, in, 0, n, format);
        break;
    }
    malum_copy_to_slow(row + bpp * x, raw, bpp * n);
}

/* Columns [x0, x1) of texture row y as BGRA, in the line that is returned. -1: not all there. A line that has to be
 * read is not put in line `keep`, which the caller still uses, and otherwise rather not over row `next`. */
static int rv_texel_row(RvLines *l, const RvTex *t, int y, int x0, int x1, int keep, int next) {
    for (int i = 0; i < 2; ++i)
        if (l->base[i] == t->base && l->y[i] == y && l->x0[i] <= x0 && l->x1[i] >= x1) return i;
    const size_t offset = (size_t)y * t->pitch;
    if (offset + (size_t)x1 * malum_bpp(t->pf) > t->len || !rv_holds(t, x0, y, x1, y + 1)) return -1;
    const uint8_t *alpha = NULL;
    if (t->alpha) {
        const size_t cover = (size_t)y * t->alphaPitch;
        if (cover + (size_t)x1 > t->alphaLen) return -1;
        alpha = t->alpha + cover;
    }
    const int i = keep >= 0 ? !keep : l->base[0] == t->base && l->y[0] == next;
    rv_read_row(l->line[i], l->raw, t->base + offset, alpha, (size_t)x0, (size_t)(x1 - x0), t->pf);
    l->base[i] = t->base;
    l->y[i] = y, l->x0[i] = x0, l->x1[i] = x1;
    return i;
}

/* One pixel between four texels: malum_bilerp(), or rv_bilerp_swar() for `twice` (it rounds down after each axis). */
static inline uint8x8_t rv_filter(uint32x2_t top, uint32x2_t bottom, uint32_t fx, uint32_t fy, int twice) {
    const uint16x8_t a = vmovl_u8(vreinterpret_u8_u32(top)), b = vmovl_u8(vreinterpret_u8_u32(bottom));
    uint16x4_t c;
    if (twice) {
        const uint16x4_t w0 = vdup_n_u16((uint16_t)(256 - fx)), w1 = vdup_n_u16((uint16_t)fx);
        const uint16x4_t p = vshr_n_u16(vmla_u16(vmul_u16(vget_low_u16(a), w0), vget_high_u16(a), w1), 8);
        const uint16x4_t q = vshr_n_u16(vmla_u16(vmul_u16(vget_low_u16(b), w0), vget_high_u16(b), w1), 8);
        c = vshr_n_u16(vmla_n_u16(vmul_n_u16(p, (uint16_t)(256 - fy)), q, (uint16_t)fy), 8);
    } else {
        uint16x4_t sum = vdup_n_u16(128);
        sum = vmla_n_u16(sum, vget_low_u16(a), (uint16_t)(((256 - fx) * (256 - fy)) >> 8));
        sum = vmla_n_u16(sum, vget_high_u16(a), (uint16_t)((fx * (256 - fy)) >> 8));
        sum = vmla_n_u16(sum, vget_low_u16(b), (uint16_t)(((256 - fx) * fy) >> 8));
        sum = vmla_n_u16(sum, vget_high_u16(b), (uint16_t)((fx * fy) >> 8));
        c = vshr_n_u16(sum, 8);
    }
    return vmovn_u16(vcombine_u16(c, c));
}

/* rv_sample() for n pixels at l->u[], all at height v. 0: not possible here. */
static int rv_sample_row(RvLines *l, const RvTex *t, float v, int n) {
    const float wide = t->normalized ? (float)t->w : 1.0f;
    float s0 = l->u[0] * wide, s1 = l->u[n - 1] * wide, tt = t->normalized ? v * (float)t->h : v;
    if (!(s0 > -1e6f && s0 < 1e6f && s1 > -1e6f && s1 < 1e6f && tt > -1e6f && tt < 1e6f)) return 0;
    if (s0 > s1) {
        const float swap = s0;
        s0 = s1, s1 = swap;
    }
    /* the texels in reach, and one more */
    int x0 = (int)rv_floorf(s0) - 2, x1 = (int)rv_floorf(s1) + 3;
    x0 = x0 < 0 ? 0 : x0 > t->w - 1 ? t->w - 1 : x0;
    x1 = x1 < 1 ? 1 : x1 > t->w ? t->w : x1;
    if (x1 <= x0) x1 = x0 + 1;
    /* a picture made much smaller: most of the row would be read for nothing */
    if (x1 - x0 > 8 * n + 64 || !rv_lines_room(l, (size_t)n, (size_t)(x1 - x0))) return 0;
    if (!t->linear) {
        int y = (int)rv_floorf(tt);
        y = y < 0 ? 0 : y >= t->h ? t->h - 1 : y;
        const int k = rv_texel_row(l, t, y, x0, x1, -1, -1);
        if (k < 0) return 0;
        const uint32_t *line = l->line[k] - l->x0[k];
        for (int i = 0; i < n; ++i) {
            const int x = (int)rv_floorf(l->u[i] * wide);
            l->src[i] = line[x < 0 ? 0 : x >= t->w ? t->w - 1 : x];
        }
    } else {
        tt -= 0.5f;
        const float fy0 = rv_floorf(tt);
        const int y = (int)fy0;
        uint32_t fy = (uint32_t)((tt - fy0) * 256.0f + 0.5f);
        if (fy > 256u) fy = 256u;
        const int ya = y < 0       ? 0
                       : y >= t->h ? t->h - 1
                                   : y,
                  yb = y + 1 < 0       ? 0
                       : y + 1 >= t->h ? t->h - 1
                                       : y + 1;
        const int k0 = rv_texel_row(l, t, ya, x0, x1, -1, yb),
                  k1 = k0 < 0 ? -1 : rv_texel_row(l, t, yb, x0, x1, k0, -1);
        if (k1 < 0) return 0;
        const uint32_t *a = l->line[k0] - l->x0[k0], *b = l->line[k1] - l->x0[k1];
        const int bgra = t->pf == 80u || t->pf == 81u, inside = y >= 0 && y + 1 < t->h;
        for (int i = 0; i < n; ++i) {
            float s = l->u[i] * wide;
            s -= 0.5f; /* on its own: not a fused multiply-subtract, as in rv_sample() */
            const float fx0 = rv_floorf(s);
            const int x = (int)fx0;
            uint32_t fx = (uint32_t)((s - fx0) * 256.0f + 0.5f);
            if (fx > 256u) fx = 256u;
            uint8x8_t c;
            if (x >= 0 && x + 1 < t->w) {
                c = rv_filter(vld1_u32(a + x), vld1_u32(b + x), fx, fy, bgra && inside);
            } else {
                const int xa = x < 0 ? 0 : t->w - 1, xb = x + 1 < 0 ? 0 : x + 1 >= t->w ? t->w - 1 : x + 1;
                const uint32_t top[2] = {a[xa], a[xb]}, bottom[2] = {b[xa], b[xb]};
                c = rv_filter(vld1_u32(top), vld1_u32(bottom), fx, fy, 0);
            }
            vst1_lane_u32(&l->src[i], vreinterpret_u32_u8(c), 0);
        }
    }
    if (t->alphaOnly)
        for (int i = 0; i < n; ++i)
            l->src[i] = (l->src[i] >> 24) * 0x01010101u;
    return 1;
}

/* rv_mod_color() */
static void rv_mod_row(uint32_t *c, int n, uint32_t mr, uint32_t mg, uint32_t mb, uint32_t ma) {
    const uint16_t each[8] = {(uint16_t)mb, (uint16_t)mg, (uint16_t)mr, (uint16_t)ma,
                              (uint16_t)mb, (uint16_t)mg, (uint16_t)mr, (uint16_t)ma};
    const uint16x8_t m = vld1q_u16(each), half = vdupq_n_u16(128);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const uint8x16_t p = vreinterpretq_u8_u32(vld1q_u32(c + i));
        const uint16x8_t low = vmlaq_u16(half, vmovl_u8(vget_low_u8(p)), m);
        const uint16x8_t high = vmlaq_u16(half, vmovl_u8(vget_high_u8(p)), m);
        vst1q_u32(c + i, vreinterpretq_u32_u8(vcombine_u8(vshrn_n_u16(low, 8), vshrn_n_u16(high, 8))));
    }
    for (; i < n; ++i)
        c[i] = rv_mod_color(c[i], mr, mg, mb, ma);
}

/* (x + 127) / 255 for the product x of two bytes */
static inline uint8x8_t rv_div255(uint16x8_t x) {
    x = vaddq_u16(x, vdupq_n_u16(127));
    return vshrn_n_u16(vaddq_u16(vaddq_u16(x, vdupq_n_u16(1)), vshrq_n_u16(x, 8)), 8);
}

/* rv_blend() for source-over: s + d * (255 - s.a) / 255 */
static void rv_over_row(uint32_t *s, const uint32_t *d, int n, const RvRaster *R) {
    static const uint8_t spread[16] = {3, 3, 3, 3, 7, 7, 7, 7, 11, 11, 11, 11, 15, 15, 15, 15};
    const uint8x16_t alpha = vld1q_u8(spread);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        const uint8x16_t p = vreinterpretq_u8_u32(vld1q_u32(s + i)),
                         q = vreinterpretq_u8_u32(vld1q_u32(d + i));
        const uint8x16_t rest = vmvnq_u8(vqtbl1q_u8(p, alpha));
        const uint8x16_t under = vcombine_u8(rv_div255(vmull_u8(vget_low_u8(q), vget_low_u8(rest))),
                                             rv_div255(vmull_u8(vget_high_u8(q), vget_high_u8(rest))));
        vst1q_u32(s + i, vreinterpretq_u32_u8(vqaddq_u8(p, under)));
    }
    for (; i < n; ++i)
        s[i] = rv_blend(R, s[i], d[i]);
}

/* The span [px, px + n) of a target row in one colour (r, g, b, a in 1/256) times texture 0. 0: not drawn, the caller
 * goes through the pixels. */
static int rv_raster_row(const RvRaster *R, uint8_t *row, int px, int n, float u, float v, float du, float dv,
                         uint32_t solid, const uint32_t m[4]) {
    RvLines *l = R->lines;
    if (!l || n < 8) return 0;
    const int over = R->blendOn && rv_source_over(R);
    if (R->wmask != 15u || R->plusD || R->needDst || R->blendFn != RV_BF_NONE || R->dstAlpha ||
        (R->blendOn && !over))
        return 0;
    if (R->fs == RV_FS_COLOR) {
        if (!rv_lines_room(l, (size_t)n, 0)) return 0;
        for (int i = 0; i < n; ++i)
            l->src[i] = solid;
    } else {
        const int plain = R->fs == RV_FS_TEX || R->fs == RV_FS_TEX_ALPHA ||
                          (R->fs == RV_FS_QC && R->qcOp == RV_OP_IMG && R->qcIn0 == RV_IN_SRC && !R->texFn);
        if (!plain || !R->hasT0 || dv != 0.0f || !rv_lines_room(l, (size_t)n, 0)) return 0;
        for (int i = 0; i < n; ++i, u += du) /* added up, as the pixel loop does */
            l->u[i] = u;
        if (!rv_sample_row(l, &R->t0, v, n)) return 0;
        if (!(m[0] == 256u && m[1] == 256u && m[2] == 256u && m[3] == 256u))
            rv_mod_row(l->src, n, m[0], m[1], m[2], m[3]);
    }
    if (over) {
        rv_read_row(l->dst, l->raw, row, NULL, (size_t)px, (size_t)n, R->dstPf);
        rv_over_row(l->src, l->dst, n, R);
    }
    rv_write_row(row, l->raw, l->src, (size_t)px, (size_t)n, R->dstPf);
    return 1;
}
