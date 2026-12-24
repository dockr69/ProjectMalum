#include "mc_world.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { SEA = 30 };

static uint32_t mix32(uint32_t x) {
    x ^= x >> 16, x *= 0x7feb352du, x ^= x >> 15, x *= 0x846ca68bu;
    return x ^ x >> 16;
}
static uint32_t at(int x, int y, int z) {
    return mix32((uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u);
}
static float noise(float x, float z, int seed) {
    const int ix = (int)floorf(x), iz = (int)floorf(z);
    float fx = x - (float)ix, fz = z - (float)iz;
    fx = fx * fx * (3 - 2 * fx), fz = fz * fz * (3 - 2 * fz);
    const float a = (float)(at(ix, seed, iz) & 1023), b = (float)(at(ix + 1, seed, iz) & 1023);
    const float c = (float)(at(ix, seed, iz + 1) & 1023), d = (float)(at(ix + 1, seed, iz + 1) & 1023);
    return ((a + (b - a) * fx) * (1 - fz) + (c + (d - c) * fx) * fz) / 1023.f;
}
static int height(int x, int z) {
    return 16 + (int)(noise((float)x / 48, (float)z / 48, 1) * 34 + noise((float)x / 11, (float)z / 11, 2) * 7);
}

void mc_uv(int tile, float *u0, float *v0, float *u1, float *v1) {
    const float step = 1.f / MC_TILES;
    *u0 = (float)(tile % MC_TILES) * step, *v0 = (float)(tile / MC_TILES) * step;
    *u1 = *u0 + step, *v1 = *v0 + step;
}

typedef struct {
    mc_vertex *v;
    uint32_t n, room;
} mesh;

/* a quad from a corner and two edges, in the section's own coordinates */
static void quad(mesh *m, const float corner[3], const float right[3], const float up[3], int tile, int light) {
    if (m->n + 4 > m->room) {
        m->room = m->room ? m->room * 2 : 1024;
        m->v = realloc(m->v, m->room * sizeof *m->v);
        if (!m->v) abort();
    }
    float u0, v0, u1, v1, n[3] = {right[1] * up[2] - right[2] * up[1], right[2] * up[0] - right[0] * up[2],
                                  right[0] * up[1] - right[1] * up[0]};
    mc_uv(tile, &u0, &v0, &u1, &v1);
    const float length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    for (int i = 0; i < 4; i++) {
        const int r = i == 1 || i == 2, t = i >= 2;
        mc_vertex *out = &m->v[m->n++];
        memset(out, 0, sizeof *out);
        for (int a = 0; a < 3; a++) {
            out->position[a] = corner[a] + (float)r * right[a] + (float)t * up[a];
            out->normal[a] = (int8_t)(127 * n[a] / length);
        }
        memset(out->color, 255, 4);
        out->uv[0] = r ? u1 : u0, out->uv[1] = t ? v0 : v1;
        out->light[0] = out->light[1] = (uint16_t)light;
    }
}

/* side 0 to 3 (+x, -x, +z, -z) or 4 (top) of the unit cube at x, y, z */
static void face(mesh *m, int side, float x, float y, float z, int tile, int light) {
    static const float corner[5][3] = {{1, 0, 1}, {0, 0, 0}, {0, 0, 1}, {1, 0, 0}, {0, 1, 1}};
    static const float right[5][3] = {{0, 0, -1}, {0, 0, 1}, {1, 0, 0}, {-1, 0, 0}, {1, 0, 0}};
    static const float up[5][3] = {{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 0, -1}};
    const float c[3] = {x + corner[side][0], y + corner[side][1], z + corner[side][2]};
    quad(m, c, right[side], up[side], tile, light);
}

static void add_section(mc_world *w, mesh *m, int cx, int sy, int cz, int layer) {
    const uint32_t n = m->n;
    if (!n) return;
    if (!w->buffers || w->used[w->buffers - 1] + n > MC_CHUNK_VERTICES) {
        w->vertices = realloc(w->vertices, (w->buffers + 1) * sizeof *w->vertices);
        w->used = realloc(w->used, (w->buffers + 1) * sizeof *w->used);
        if (!w->vertices || !w->used || !(w->vertices[w->buffers] = malloc(MC_CHUNK_VERTICES * sizeof *m->v))) abort();
        w->used[w->buffers++] = 0;
    }
    if (!(w->count & 1023) && !(w->sections = realloc(w->sections, (w->count + 1024) * sizeof *w->sections))) abort();
    mc_section *s = &w->sections[w->count++];
    *s = (mc_section){.origin = {(float)cx * 16, (float)sy * 16, (float)cz * 16}, .buffer = w->buffers - 1,
                      .first_vertex = w->used[w->buffers - 1], .quads = n / 4, .layer = (uint32_t)layer};
    memcpy(w->vertices[s->buffer] + s->first_vertex, m->v, n * sizeof *m->v);
    w->used[s->buffer] += n;
    for (int a = 0; a < 3; a++) s->low[a] = s->origin[a], s->high[a] = s->origin[a] + 16;
    s->high[1] += 7; /* crowns reach over */
    if (n / 4 > w->largest) w->largest = n / 4;
    w->quads += n / 4;
    m->n = 0;
}

/* one 16x16x16 section of the column at cx, cz */
static void section(int cx, int sy, int cz, int caves, mesh layer[MC_LAYERS]) {
    static const int nx[4] = {1, -1, 0, 0}, nz[4] = {0, 0, 1, -1};
    const int low = sy * 16;
    for (int z = 0; z < 16; z++)
        for (int x = 0; x < 16; x++) {
            const int wx = cx * 16 + x, wz = cz * 16 + z, h = height(wx, wz);
            const uint32_t r = at(wx, 7, wz);
            const int light = 58000 + (int)(r >> 20 & 4095), ground = h < SEA + 2 ? MC_SAND : MC_GRASS;
            if (h >= low && h < low + 16) {
                face(&layer[MC_SOLID], 4, (float)x, (float)(h - low), (float)z, ground, light);
                if (h >= SEA && r % 7 == 0) { /* a plant: two crossed quads, seen from both sides */
                    const float y = (float)(h + 1 - low);
                    const float a[3] = {(float)x, y, (float)z}, b[3] = {(float)x, y, (float)z + 1};
                    const float d[3] = {1, 0, 1}, e[3] = {1, 0, -1}, up[3] = {0, 1, 0};
                    quad(&layer[MC_CUTOUT], a, d, up, MC_PLANT, light);
                    quad(&layer[MC_CUTOUT], b, e, up, MC_PLANT, light);
                }
            }
            for (int side = 0; side < 4; side++)
                for (int y = height(wx + nx[side], wz + nz[side]) + 1; y <= h; y++)
                    if (y >= low && y < low + 16)
                        face(&layer[MC_SOLID], side, (float)x, (float)(y - low), (float)z,
                             y > h - 3 ? MC_SIDE : MC_STONE, light);
            if (h < SEA && SEA >= low && SEA < low + 16)
                face(&layer[MC_TRANSLUCENT], 4, (float)x, (float)(SEA - low) - 0.125f, (float)z, MC_WATER, light);
            /* a tree: trunk and the shell of a crown, away from the section's rim */
            if (h >= SEA + 1 && r % 61 == 1 && x >= 2 && x < 14 && z >= 2 && z < 14 && h + 1 >= low && h + 1 < low + 16) {
                const float y = (float)(h + 1 - low);
                for (int t = 0; t < 4; t++)
                    for (int side = 0; side < 4; side++)
                        face(&layer[MC_SOLID], side, (float)x, y + (float)t, (float)z, MC_LOG, light);
                for (int t = 3; t < 6; t++)
                    for (int dz = -2; dz <= 2; dz++)
                        for (int dx = -2; dx <= 2; dx++) {
                            const float px = (float)(x + dx), py = y + (float)t, pz = (float)(z + dz);
                            if (t == 5) face(&layer[MC_CUTOUT], 4, px, py, pz, MC_LEAVES, light);
                            if (dx == 2) face(&layer[MC_CUTOUT], 0, px, py, pz, MC_LEAVES, light);
                            if (dx == -2) face(&layer[MC_CUTOUT], 1, px, py, pz, MC_LEAVES, light);
                            if (dz == 2) face(&layer[MC_CUTOUT], 2, px, py, pz, MC_LEAVES, light);
                            if (dz == -2) face(&layer[MC_CUTOUT], 3, px, py, pz, MC_LEAVES, light);
                        }
            }
        }
    /* caves: walls under the ground, drawn like the rest and hidden by the depth test */
    if (sy == 0)
        for (int i = 0; i < caves; i++) {
            const uint32_t r = at(cx, 100 + i, cz);
            face(&layer[MC_SOLID], (int)(r % 5), (float)(r >> 4 & 15), (float)(r >> 8 & 7), (float)(r >> 12 & 15),
                 MC_STONE, 20000);
        }
}

mc_world mc_world_build(int distance, int caves) {
    mc_world w = {0};
    mesh layer[MC_LAYERS] = {0};
    for (int cz = -distance; cz <= distance; cz++)
        for (int cx = -distance; cx <= distance; cx++, w.columns++)
            for (int sy = 0; sy < 4; sy++) {
                section(cx, sy, cz, caves, layer);
                for (int l = 0; l < MC_LAYERS; l++) add_section(&w, &layer[l], cx, sy, cz, l);
            }
    for (int l = 0; l < MC_LAYERS; l++) free(layer[l].v);
    w.top = 57 + 7;
    return w;
}

/* tiles with grain; leaves and plants have holes, water lets half through */
static uint32_t texel(int tile, int x, int y) {
    static const uint8_t base[][4] = {{100, 170, 60, 255}, {130, 100, 65, 255}, {128, 128, 128, 255},
                                      {215, 200, 150, 255}, {105, 80, 45, 255}, {55, 125, 40, 255},
                                      {45, 90, 200, 160}, {90, 160, 50, 255}};
    if (tile == MC_WHITE) return 0xffffffffu;
    if (tile == MC_HALF) return x < MC_TILE / 2 ? 0x00ffffffu : 0xffffffffu;
    if (tile == MC_PALE) return 0x80ffffffu;
    if (tile > MC_PLANT) return 0xff808080u;
    const uint32_t r = at(x, tile + 200, y);
    int a = base[tile][3];
    if (tile == MC_LEAVES && r % 4 == 0) a = 0;
    if (tile == MC_PLANT && (x % 3 != 1 || (int)(r % 5) > y / 3)) a = 0;
    const int grain = (int)(r >> 8 & 31) - 16;
    uint32_t c = (uint32_t)a << 24;
    for (int i = 0; i < 3; i++) {
        const int v = base[tile][i] + grain;
        c |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << 8 * i;
    }
    return c;
}

void mc_atlas(uint32_t *level[MC_MIPS]) {
    for (int m = 0; m < MC_MIPS; m++) {
        const int width = MC_ATLAS >> m;
        if (!(level[m] = malloc((size_t)width * width * 4))) abort();
        for (int y = 0; y < width; y++)
            for (int x = 0; x < width; x++) {
                if (!m) {
                    level[0][y * width + x] = texel(y / MC_TILE * MC_TILES + x / MC_TILE, x % MC_TILE, y % MC_TILE);
                    continue;
                }
                uint32_t sum[4] = {0};
                for (int i = 0; i < 4; i++) {
                    const uint32_t p = level[m - 1][(y * 2 + i / 2) * width * 2 + x * 2 + i % 2];
                    for (int c = 0; c < 4; c++) sum[c] += p >> 8 * c & 255;
                }
                level[m][y * width + x] = sum[0] / 4 | sum[1] / 4 << 8 | sum[2] / 4 << 16 | sum[3] / 4 << 24;
            }
    }
}
