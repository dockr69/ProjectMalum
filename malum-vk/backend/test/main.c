/* backend_test: scenes through the Vulkan back end (here on Lavapipe) and through Apple's Metal on this Mac.
 * backend_test SHADERS [-v] [-p PART/PARTS] [SCENE...]: with names, the scenes that begin with one of them */
#include <math.h>
#include "../mvk.h"
#include "scene.h"
#include "util/half_float.h"

struct scene s;
static struct {
    bool verbose;
    unsigned part, parts, number, same, different, failed, still;
    char **only;
} run = {.parts = 1};

static bool in_batch; /* -b: the scenes that can be split, as queued passes of one submission */
static bool splits(void) {
    if (!s.draws || s.counts || s.pass.depth.handle || s.pass.stencil.handle) return false;
    for (unsigned k = 0; k < MFRP_MAX_RTS; k++)
        if (s.pass.color[k].handle && (!s.pass.color[k].store || s.pass.color[k].load == 0)) return false;
    for (unsigned i = 0; i < s.draws; i++)
        if (s.draw[i].barrier) return false;
    return true;
}
bool backend_run(struct memory *out, char *why, size_t why_size) {
    struct mfrp_pipeline *p[PIPELINES] = {NULL};
    struct mfrp_pass *pass = NULL;
    bool ok = false;
    struct mvk_bo bo;
    for (unsigned i = 1; i <= s.memories; i++) {
        /* the table is empty between scenes, so handles count from 1 */
        if (mvk_bo_create(s.memory[i].size) != i || !mvk_bo_get(i, &bo)) {
            snprintf(why, why_size, "no buffer %u", i);
            goto out;
        }
        memcpy(bo.map, s.memory[i].data, s.memory[i].size);
    }
    for (unsigned i = 0; i < PIPELINES; i++) {
        struct mfrp_pipeline_desc d = s.pipeline[i];
        if (!d.vs_name) continue;
        d.vs_bitcode = metal_bitcode(d.vs_name, &d.vs_size);
        if (d.fs_name) d.fs_bitcode = metal_bitcode(d.fs_name, &d.fs_size);
        if (!(p[i] = mfrp_pipeline_create(&d, why, why_size))) goto out;
    }
    if (s.kernel) {
        size_t size;
        const void *air = metal_bitcode(s.kernel, &size);
        struct mfcs_pipeline *k = mfcs_pipeline_create(air, size, s.kernel, NULL, why, why_size);
        ok = k && mfcs_dispatch(k, &s.bind, s.groups, s.local, s.grid[0] ? s.grid : NULL, why, why_size);
        mfcs_pipeline_destroy(k);
        goto read;
    }
    if (in_batch && splits()) { /* a queued pass for each draw: together what the one pass draws */
        struct mfrp_ticket ticket = {0};
        struct mfrp_pass_desc d = s.pass;
        for (unsigned i = 0; i < s.draws; i++) {
            if (!(pass = mfrp_pass_begin(&d, why, why_size))) goto out;
            s.draw[i].st.pipeline = p[s.draw[i].pipeline];
            if (!mfrp_draw(pass, &s.draw[i].st, &s.draw[i].d, why, why_size)) goto out;
            mfrp_enqueue(pass, &ticket);
            ok = mfrp_pass_end(pass, NULL, why, why_size);
            pass = NULL;
            if (!ok) goto out;
            for (unsigned k = 0; k < MFRP_MAX_RTS; k++)
                d.color[k].load = 1;
        }
        ok = mfrp_finish(&ticket);
        goto read;
    }
    if (!(pass = mfrp_pass_begin(&s.pass, why, why_size))) goto out;
    for (unsigned i = 0; i < s.draws; i++) {
        s.draw[i].st.pipeline = p[s.draw[i].pipeline];
        if (s.draw[i].barrier && !mfrp_pass_barrier(pass, why, why_size)) goto out;
        if (s.counts && !mfrp_pass_count(pass, s.count[i] - 1)) goto out; /* 0: MFRP_NOT_COUNTED */
        if (!mfrp_draw(pass, &s.draw[i].st, &s.draw[i].d, why, why_size)) goto out;
    }
    if (s.counts && mvk_bo_get(s.counts, &bo)) mfrp_pass_counts(pass, bo.map, 8);
    ok = mfrp_pass_end(pass, NULL, why, why_size);
    pass = NULL;
read:
    for (unsigned i = 1; ok && i <= s.memories; i++)
        if (mvk_bo_get(i, &bo)) memcpy(out[i].data, bo.map, s.memory[i].size);
out:
    mfrp_pass_abort(pass);
    for (unsigned i = 0; i < PIPELINES; i++)
        mfrp_pipeline_destroy(p[i]);
    for (unsigned i = 1; i <= s.memories; i++)
        mvk_bo_release(i);
    return ok;
}

/* --- comparing ----------------------------------------------------------- */
static bool channels(const uint8_t *a, const uint8_t *b, unsigned n, unsigned bytes, char kind, float slack) {
    for (unsigned i = 0; i < n; i++) {
        float x = 0, y = 0;
        if (kind == 'h') {
            x = _mesa_half_to_float(((const uint16_t *)a)[i]);
            y = _mesa_half_to_float(((const uint16_t *)b)[i]);
        } else if (kind == 'f') {
            x = ((const float *)a)[i];
            y = ((const float *)b)[i];
        } else if (kind == 'u') {
            x = bytes == 1 ? a[i] : ((const uint16_t *)a)[i];
            y = bytes == 1 ? b[i] : ((const uint16_t *)b)[i];
        } else {
            x = bytes == 1 ? (int8_t)a[i] : ((const int16_t *)a)[i];
            y = bytes == 1 ? (int8_t)b[i] : ((const int16_t *)b)[i];
        }
        if (isnan(x) && isnan(y)) continue;
        if (x != y && !(fabsf(x - y) <= slack * (kind == 'h' || kind == 'f' ? fmaxf(1, fabsf(y)) : 1)))
            return false;
    }
    return true;
}
static bool fields(uint32_t a, uint32_t b, const uint8_t bits[4], int slack) {
    for (unsigned i = 0, at = 0; i < 4 && bits[i]; at += bits[i++]) {
        const uint32_t m = bits[i] == 32 ? ~0u : (1u << bits[i]) - 1;
        const int d = (int)(a >> at & m) - (int)(b >> at & m);
        if (d > slack || d < -slack) return false;
    }
    return true;
}
/* The GPUs round differently: one step of the format, or 0.2 % for floats. Integers must be equal. */
static bool pixel_same(float slack, uint32_t format, const uint8_t *a, const uint8_t *b, unsigned bytes) {
    if (!memcmp(a, b, bytes)) return true;
    const int steps = slack > 0.005f ? 3 : 1; /* filtered: the weights have 8 bits, the format 10 */
    switch (format) {
    case 1:
    case 10:
    case 30:
    case 70:
    case 80:
        return channels(a, b, bytes, 1, 'u', 1);
    case 11:
    case 31:
    case 71:
    case 81:
        return channels(a, b, bytes, 1, 'u', 2);
    case 12:
    case 32:
    case 72:
        return channels(a, b, bytes, 1, 's', 1);
    case 20:
    case 60:
    case 110:
        return channels(a, b, bytes / 2, 2, 'u', 64);
    case 22:
    case 62:
    case 112:
        return channels(a, b, bytes / 2, 2, 's', 32);
    case 25:
    case 65:
    case 115:
        return channels(a, b, bytes / 2, 2, 'h', slack);
    case 55:
    case 105:
    case 125:
    case 252:
        return channels(a, b, bytes / 4, 4, 'f', slack);
    case 250:
        return channels(a, b, 1, 2, 'u', 2);
    case 90:
    case 94:
        return fields(*(const uint32_t *)a, *(const uint32_t *)b, (const uint8_t[4]){10, 10, 10, 2}, steps);
    case 554: /* the two unused bits too: they are 0 */
        return fields(*(const uint32_t *)a, *(const uint32_t *)b, (const uint8_t[4]){10, 10, 10}, steps);
    case 92:
        return fields(*(const uint32_t *)a, *(const uint32_t *)b, (const uint8_t[4]){11, 11, 10}, 1);
    case 93:
        return fields(*(const uint32_t *)a, *(const uint32_t *)b, (const uint8_t[4]){9, 9, 9, 5}, 1);
    default:
        return false;
    }
}
/* Compares a plane of a level's image, and makes equal in 'b' what is close enough. */
static void plane(const struct mfcs_texture *t, uint32_t format, unsigned w, unsigned h, uint64_t offset,
                  unsigned pitch, uint8_t *a, uint8_t *b, unsigned *bad, char *first, size_t first_size) {
    const unsigned bytes = mvk_format(format)->bytes;
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            uint8_t *m = a + offset + (uint64_t)y * pitch + x * bytes,
                    *v = b + offset + (uint64_t)y * pitch + x * bytes;
            if (!pixel_same(s.slack ? s.slack : 0.002f, format, m, v, bytes) && !(*bad)++) {
                int n = snprintf(first, first_size, "memory %u format %u pixel (%u, %u) is", t->handle,
                                 format, x, y);
                for (unsigned i = 0; i < bytes; i++)
                    n += snprintf(first + n, first_size - n, " %02x", v[i]);
                n += snprintf(first + n, first_size - n, ", Metal has");
                for (unsigned i = 0; i < bytes; i++)
                    n += snprintf(first + n, first_size - n, " %02x", m[i]);
            }
            memcpy(v, m, bytes);
        }
}
static bool wanted(void) {
    if (run.number++ % run.parts != run.part) return false;
    if (!run.only || !*run.only) return true;
    for (char **o = run.only; *o; o++)
        if (!strncmp(s.name, *o, strlen(*o))) return true;
    return false;
}
void scene_check(void) {
    if (!wanted()) return;
    static struct memory out[2][MEMORIES + 1];
    char why[2][500] = {"", ""}, first[300] = "";
    for (unsigned k = 0; k < 2; k++)
        for (unsigned i = 1; i <= s.memories; i++) {
            free(out[k][i].data);
            out[k][i] = (struct memory){malloc(s.memory[i].size), s.memory[i].size};
        }
#ifdef RECORD
    if (getenv("ONLY_METAL")) { /* this Mac's Lavapipe is not asked: LLVM fails for some shaders */
        size_t size;
        if (metal_run(out[0], why[0], sizeof why[0])) run.same++;
        else run.failed++;
        for (unsigned i = 0; i < PIPELINES; i++) {
            if (s.pipeline[i].vs_name) metal_bitcode(s.pipeline[i].vs_name, &size);
            if (s.pipeline[i].fs_name) metal_bitcode(s.pipeline[i].fs_name, &size);
        }
        if (s.kernel) metal_bitcode(s.kernel, &size);
        return;
    }
#endif
    if (!metal_run(out[0], why[0], sizeof why[0]) || !backend_run(out[1], why[1], sizeof why[1])) {
        run.failed++;
        printf("  FAILED     %-36s %s%s\n", s.name, why[0][0] ? "Metal: " : "", why[0][0] ? why[0] : why[1]);
        return;
    }
    unsigned bad = 0, changed = 0, bytes = 0;
    for (unsigned i = 1; i <= s.memories; i++)
        for (unsigned k = 0; k < s.memory[i].size; k++)
            changed += out[0][i].data[k] != s.memory[i].data[k];
    for (unsigned i = 0; i < s.textures; i++) {
        const struct mfcs_texture *t = &s.written[i];
        const unsigned layers = t->layers ? t->layers : 1;
        uint8_t *a = out[0][t->handle].data, *b = out[1][t->handle].data;
        for (unsigned k = 0; k < layers; k++) {
            const uint64_t at = t->offset + (uint64_t)k * t->pitch * t->height;
            if (t->pixel_format == 260) {
                plane(t, 252, t->width, t->height, at, t->pitch / 5 * 4, a, b, &bad, first, sizeof first);
                plane(t, 253, t->width, t->height, at + t->pitch / 5 * 4 * t->height, t->pitch / 5, a, b,
                      &bad, first, sizeof first);
            } else
                plane(t, t->pixel_format, t->width, t->height, at, t->pitch, a, b, &bad, first, sizeof first);
        }
    }
    /* everything else, to the byte: nothing is written past a texture or into its padding */
    for (unsigned i = 1; i <= s.memories; i++)
        for (unsigned k = 0; k + 4 <= s.memory[i].size; k += 4)
            if (memcmp(out[0][i].data + k, out[1][i].data + k, 4) && !bytes++ && !first[0])
                snprintf(first, sizeof first, "memory %u + %u is %08x, Metal has %08x", i, k,
                         *(uint32_t *)(out[1][i].data + k), *(uint32_t *)(out[0][i].data + k));
    if (bad > s.edge || bytes) {
        run.different++;
        printf("  DIFFERENT  %-36s %u pixels, %u words: %s\n", s.name, bad, bytes, first);
    } else if (!changed) {
        run.still++;
        printf("  NOTHING    %-36s changed\n", s.name);
    } else {
        run.same++;
        if (run.verbose)
            printf("  same       %-36s %u bytes changed, %u pixels at edges\n", s.name, changed, bad);
    }
}
int main(int argc, char **argv) {
    int i = 2;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-v")) run.verbose = true;
        if (!strcmp(argv[i], "-b")) in_batch = true;
        if (!strcmp(argv[i], "-p") && i + 1 < argc) sscanf(argv[++i], "%u/%u", &run.part, &run.parts);
    }
    run.only = argv + i;
    char why[300] = "";
    if (argc < 2 || !metal_open(argv[1])) return 2;
    mvk_cache_use(NULL); /* what is compared here is compiled here */
    if (!mvk_open(why, sizeof why)) return fprintf(stderr, "%s\n", why), 2;
    const unsigned broken = run.part || *run.only ? 0 : checks();
    if (in_batch) mvk_batch_force(1);
    scenes();
    printf("%u same, %u different, %u failed, %u without effect\n", run.same, run.different, run.failed,
           run.still);
    return broken || run.different || run.failed || run.still || !run.same;
}
