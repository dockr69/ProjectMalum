/* A scene: passes and draws in the terms of mfcs.h, run once by Apple's Metal and once by the back end, each on its
 * own copy of the same memory. Afterwards both memories must be the same. */
#ifndef SCENE_H
#define SCENE_H
#include <stdbool.h>
#include <stdint.h>
#include "mfcs.h"

enum { MEMORIES = 24, DRAWS = 24, PIPELINES = 3 };
struct memory {
    uint8_t *data;
    uint32_t size;
};
struct scene {
    char name[96];
    struct memory memory[MEMORIES + 1]; /* by handle, from 1 on */
    unsigned memories;
    struct mfrp_pipeline_desc pipeline[PIPELINES]; /* vs_name, fs_name: functions of shaders.metal */
    struct mfrp_pass_desc pass;
    struct {
        struct mfrp_draw_state st; /* pipeline: unused */
        struct mfrp_draw d;
        unsigned pipeline;
        bool barrier; /* before the draw */
    } draw[DRAWS];
    unsigned draws;
    unsigned count[DRAWS]; /* 1 + the entry the draw's samples are counted for, 0: none */
    uint32_t counts;       /* a memory of 8 uint64_t for the counts */
    const char *kernel;    /* instead of passes */
    struct mfcs_bindings bind;
    uint32_t groups[3], local[3], grid[3];         /* grid: dispatchThreads */
    struct mfcs_texture written[MFRP_MAX_RTS + 4]; /* compared as pixels, not as bytes */
    unsigned textures;
    float slack;   /* how far floats may be apart, 0: 0.002 */
    unsigned edge; /* pixels that may differ: the rasterisers disagree at edges */
};
extern struct scene s;
bool metal_open(const char *shaders);
const void *metal_bitcode(const char *function, size_t *size);
bool metal_run(struct memory *out, char *why, size_t why_size);
bool backend_run(struct memory *out, char *why, size_t why_size);
uint32_t test_surface(uint32_t width, uint32_t height); /* a new BGRA8 IOSurface's id, 0: failed */
void *test_surface_memory(void);                       /* the newest one's */
/* scenes.c calls it for each scene it has filled in */
void scene_check(void);
unsigned checks(void); /* what has no counterpart in Metal; the number that failed */
void scenes(void);
#endif
