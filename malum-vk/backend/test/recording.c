/* Metal's side of the scenes on a machine without Metal, such as the Q8B itself. Built with RECORD it stands between
 * the scenes and metal.m, and writes every shader and every result to a file; without, it answers from that file. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "scene.h"

struct entry {
    char kind; /* 'b' bitcode, 'r' result */
    char name[128];
    uint32_t parts;
};
static FILE *f;

static void put(const void *data, uint32_t size) {
    if (fwrite(&size, 4, 1, f) != 1 || (size && fwrite(data, size, 1, f) != 1)) abort();
}
static void *get(uint32_t *size) {
    if (fread(size, 4, 1, f) != 1) return NULL;
    void *d = malloc(*size + 1);
    if (*size && fread(d, *size, 1, f) != 1) abort();
    return d;
}
#ifdef RECORD
bool real_open(const char *shaders);
const void *real_bitcode(const char *function, size_t *size);
bool real_run(struct memory *out, char *why, size_t why_size);

bool metal_open(const char *shaders) {
    f = fopen(getenv("MALUM_RECORDING"), "wb");
    return f && real_open(shaders);
}
const void *metal_bitcode(const char *function, size_t *size) {
    const void *d = real_bitcode(function, size);
    struct entry e = {'b', "", 1};
    snprintf(e.name, sizeof e.name, "%s", function);
    put(&e, sizeof e);
    put(d, (uint32_t)*size);
    return d;
}
bool metal_run(struct memory *out, char *why, size_t why_size) {
    const bool ok = real_run(out, why, why_size);
    struct entry e = {'r', "", ok ? s.memories : 0};
    snprintf(e.name, sizeof e.name, "%s", s.name);
    put(&e, sizeof e);
    for (unsigned i = 1; i <= e.parts; i++)
        put(out[i].data, out[i].size);
    fflush(f);
    return ok;
}
#else
static struct item {
    struct entry e;
    struct memory part[MEMORIES + 1];
    bool used;
    struct item *next;
} *items, **last = &items;

bool metal_open(const char *recording) {
    f = fopen(recording, "rb");
    if (!f) return false;
    uint32_t size;
    for (void *d; (d = get(&size));) {
        struct item *i = calloc(1, sizeof *i);
        memcpy(&i->e, d, sizeof i->e);
        free(d);
        for (unsigned k = 1; k <= i->e.parts; k++)
            i->part[k].data = get(&i->part[k].size);
        *last = i;
        last = &i->next;
    }
    fclose(f);
    return items != NULL;
}
static struct item *find(char kind, const char *name) {
    struct item *i = items;
    while (i && (i->used || i->e.kind != kind || strncmp(i->e.name, name, sizeof i->e.name - 1)))
        i = i->next;
    return i;
}
const void *metal_bitcode(const char *function, size_t *size) {
    const struct item *i = find('b', function);
    *size = i ? i->part[1].size : 0;
    return i ? i->part[1].data : NULL;
}
bool metal_run(struct memory *out, char *why, size_t why_size) {
    struct item *i = find('r', s.name);
    if (!i || i->e.parts != s.memories) return snprintf(why, why_size, "not in the recording"), false;
    i->used = true;
    for (unsigned k = 1; k <= s.memories; k++) {
        if (i->part[k].size != out[k].size) return snprintf(why, why_size, "another size recorded"), false;
        memcpy(out[k].data, i->part[k].data, out[k].size);
    }
    return true;
}
#endif
