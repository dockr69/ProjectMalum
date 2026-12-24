/* A made-up block world for mc_bench: chunk columns of sections, meshed once, deterministic. */
#ifndef MC_WORLD_H
#define MC_WORLD_H
#include <stddef.h>
#include <stdint.h>

/* 32 bytes, as Minecraft's block vertex */
typedef struct {
    float position[3];
    uint8_t color[4];
    float uv[2];
    uint16_t light[2];
    int8_t normal[4];
} mc_vertex;

enum { MC_SOLID, MC_CUTOUT, MC_TRANSLUCENT, MC_LAYERS };
enum { MC_TILES = 32, MC_TILE = 16, MC_ATLAS = MC_TILES * MC_TILE, MC_MIPS = 5 };
enum { MC_GRASS, MC_SIDE, MC_STONE, MC_SAND, MC_LOG, MC_LEAVES, MC_WATER, MC_PLANT, MC_WHITE, MC_HALF, MC_PALE };
enum { MC_CHUNK_VERTICES = 1 << 21 }; /* one vertex buffer: 64 MB */

typedef struct {
    float low[3], high[3]; /* the section's box in the world */
    float origin[3];
    uint32_t buffer, first_vertex, quads, layer;
} mc_section;

typedef struct {
    mc_vertex **vertices; /* 'buffers' blocks of at most MC_CHUNK_VERTICES */
    uint32_t *used;
    uint32_t buffers;
    mc_section *sections;
    uint32_t count, columns, largest;
    uint64_t quads;
    float top; /* highest block */
} mc_world;

/* columns within 'distance' chunks around the origin, with 'caves' hidden quads under each */
mc_world mc_world_build(int distance, int caves);
/* the atlas with its mip levels, RGBA8; level 'i' is (MC_ATLAS >> i) wide */
void mc_atlas(uint32_t *level[MC_MIPS]);
void mc_uv(int tile, float *u0, float *v0, float *u1, float *v1);
#endif
