/* What each draw of a batched pass takes: the word 'drawtime', with 'passlog', which limits the lines. The GPU writes
 * the time when everything before the first draw is done, and again after each draw. Draws overlap, so a draw's time is
 * how much later the job is done because of it. Jobs are not handed to another thread meanwhile. */
#include "mvk.h"

enum { STAMPS = 128, WHAT = 260 };
struct mvk_draw_times {
    struct mvk_draw_times *next; /* earlier ones of the pass */
    VkQueryPool pool;
    uint32_t first, used; /* the number of its first draw; stamps written */
    char what[STAMPS][WHAT];
};
static void (*forced)(const char *line);

void mvk_draw_times_force(void (*tell)(const char *line)) {
    forced = tell;
}
bool mvk_draw_times_on(void) {
    return forced || (mvk_switched("drawtime") && mvk_switched("passlog"));
}
static void stamp(struct mvk_draw_times *t, VkCommandBuffer cb) {
    vk.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, t->pool, t->used++);
}
void mvk_draw_times_before(struct mvk_use *u, VkCommandBuffer copy, VkCommandBuffer draw, uint32_t number) {
    if (u->times && u->times->used < STAMPS) return;
    struct mvk_object *o = mvk_use_object(u);
    struct mvk_draw_times *t = calloc(1, sizeof *t);
    const VkQueryPoolCreateInfo ci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
                                      .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = STAMPS};
    if (!o || !t || vk.CreateQueryPool(gpu.dev, &ci, NULL, &o->queries) != VK_SUCCESS) {
        free(t);
        return;
    }
    t->pool = o->queries;
    t->first = number;
    t->next = u->times;
    u->times = t;
    vk.CmdResetQueryPool(copy, t->pool, 0, STAMPS); /* runs before the draws */
    stamp(t, draw);
}
void mvk_draw_times_after(struct mvk_use *u, VkCommandBuffer draw, const struct mfrp_pipeline *pl,
                          const struct mfrp_draw_state *st, uint32_t vertices, VkRect2D r, bool reads) {
    struct mvk_draw_times *t = u->times;
    if (!t || t->used >= STAMPS) return;
    char *to = t->what[t->used];
    int n = snprintf(to, WHAT, "%d,%d %ux%u, %u vertices, %.70s%s%s", r.offset.x, r.offset.y, r.extent.width,
                     r.extent.height, vertices, pl->name, pl->d.color[0].blend ? ", blends" : "",
                     reads ? ", reads the target" : "");
    for (uint32_t i = 0; i < MFCS_MAX_TEXTURES && n < WHAT; i++) {
        const struct mfcs_texture *x = &st->fs.textures[i];
        if (i < 32 && (pl->stage[1].info.texture_mask >> i & 1) && x->handle)
            n += snprintf(to + n, WHAT - n, ", t%u %ux%u fmt %u", i, x->width, x->height, x->pixel_format);
    }
    stamp(t, draw);
}
void mvk_draw_times_report(const struct mvk_use *u, uint32_t pass) {
    if (!u->times || (!forced && !mvk_passlog())) return;
    for (const struct mvk_draw_times *t = u->times; t; t = t->next) {
        uint64_t at[STAMPS];
        if (vk.GetQueryPoolResults(gpu.dev, t->pool, 0, t->used, sizeof at, at, sizeof *at,
                                   VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) != VK_SUCCESS)
            continue;
        for (uint32_t i = 1; i < t->used; i++) {
            char line[WHAT + 60];
            snprintf(line, sizeof line, "pass %u draw %u: %.3f ms %s", pass, t->first + i - 1,
                     (double)(at[i] - at[i - 1]) * gpu.tick_ns / 1e6, t->what[i]);
            (forced ? forced : mvk_log)(line);
        }
    }
}
void mvk_draw_times_free(struct mvk_use *u) {
    for (struct mvk_draw_times *t = u->times, *n; t; t = n) {
        n = t->next;
        free(t);
    }
    u->times = NULL;
}
