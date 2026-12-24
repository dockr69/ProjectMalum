/* One vertex or fragment function with everything it reads, drawn twice: by this Mac's Metal and through air2nir, air_vk and a
 * Vulkan device that executes shaders on the CPU (Lavapipe). */
#ifndef MALUM_AIR_COMPARE_H
#define MALUM_AIR_COMPARE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
enum {
    CMP_SIZE = 32,
    CMP_TEX = 16,
    CMP_BUF = 65536,
    CMP_SLOTS = 31,
    CMP_VARYINGS = 16,
    CMP_TARGETS = 4,
    CMP_VERTICES = 6,
    CMP_VERTEX_SLOT = 30,
    CMP_ATTRIBUTES = 16,
    CMP_LOCAL = 8,                     /* kernels: threads per threadgroup in x and y */
    CMP_TILE = 32,                     /* the same with an imageblock */
    CMP_OUT = 64,                      /* a texture a kernel writes */
    CMP_LEVELS = 7,                    /* its mip levels */
    CMP_PIXELS = (4 * 64 * 64 - 1) / 3 /* in all of them */
};
struct cmp_case {
    const char *name;
    bool uneven;
    uint32_t local[2]; /* a kernel's threads per threadgroup in x and y */
    uint32_t tile[2];  /* imageblock size, 0: no imageblock */
    uint32_t writes;   /* textures a kernel writes */
    uint32_t threadgroup_length[31];
    bool vertex;     /* the function is a vertex function; a fixed fragment stage shows its outputs */
    float *vertices; /* CMP_VERTICES x CMP_ATTRIBUTES x 4 floats */
    /* What the translated function reads */
    unsigned varyings;
    char varying[CMP_VARYINGS][128]; /* "generated(3texDv2_f)" */
    uint32_t value;                  /* 0: all constants zero; n: a fixed pattern of small values */
    uint32_t textures, samplers, targets;
    uint8_t texture_dim[16];         /* MF_AIR_TEX_* */
    uint8_t components[CMP_TARGETS]; /* of each target the function writes; 0: not written */
    /* Filled by cmp_metal_constants: the constants as set. By cmp_metal: the buffers by the types that reflection reports, the pixels */
    uint8_t constant[128][16];
    uint8_t constant_size[128];
    uint8_t *buffer[CMP_SLOTS];
    char why[256];
};
/* The varying component (var, comp) at (u, v), both 0 to 1 over the target. The same in both renderers. */
static inline void cmp_varying(unsigned var, unsigned comp, float *base, float *du, float *dv) {
    *base = 0.10f + 0.05f * (float)((var * 3 + comp) % 4);
    *du = comp & 1 ? 0.10f : 0.60f;
    *dv = comp & 1 ? 0.60f : 0.05f;
}
/* The number of components of a varying, from its name's type: "...Dv2_f)" has 2, "...f)" 1 */
static inline unsigned cmp_components(const char *varying) {
    unsigned n = 1;
    for (const char *p = varying; *p; p++)
        if (p[0] == 'D' && p[1] == 'v' && p[2] >= '2' && p[2] <= '4' && p[3] == '_')
            n = (unsigned)(p[2] - '0');
    return n;
}
/* Where component 'comp' of varying 'var' of a vertex function shows: four times the target plus the channel. The
 * last target shows depth and 1/w. */
static inline int cmp_place(const struct cmp_case *c, const unsigned *n, unsigned var, unsigned comp) {
    unsigned at = comp;
    (void)c;
    for (unsigned i = 0; i < var; i++)
        at += n[i];
    return at < 4 * (CMP_TARGETS - 1) ? (int)at : -1;
}
/* A smooth texture, so that small differences in filtering stay small. (x, y) of layer z, component c. */
float cmp_texel(unsigned slot, unsigned x, unsigned y, unsigned z, unsigned c);
/* What the target holds before the draw */
static inline float cmp_target(unsigned rt, unsigned x, unsigned y, unsigned c) {
    return c == 3 ? 0.75f : (float)((x * (c + 1) + y * 2 + rt * 5) % 32) / 20.0f;
}
/* The channels of a target's 32-bit float format: Metal wants no more than the function writes. */
static inline unsigned target_components(const struct cmp_case *c, unsigned rt) {
    return c->components[rt] == 1 || c->components[rt] == 2 ? c->components[rt] : 4;
}
/* Both return false with c->why set. 'out': for each target CMP_SIZE x CMP_SIZE x 4 floats, of
 * which the first target_components() per pixel, packed, are used. */
bool cmp_metal_open(const char *library);
/* First: chooses the function constants, which decide what the function reads. */
bool cmp_metal_constants(struct cmp_case *c);
bool cmp_metal(struct cmp_case *c, float *out);
/* A kernel: 2 x 2 threadgroups, with 'uneven' a grid of 2 x - 4 by y + 3 threads (even: an odd width is a data race in variable_blur_downsample). Textures it writes start as cmp_texel in level
 * 0 and 0.25 below; c->writes gets their slots, 'image' the pixels (16 x CMP_PIXELS x 4), 'data' all buffers. */
bool cmp_metal_kernel(struct cmp_case *c, float *image, uint8_t (*data)[CMP_BUF]);
#endif
