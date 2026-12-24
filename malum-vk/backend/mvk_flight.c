/* The picture that is handed over (mvk_batch_hand_over): the passes of one batch, which another thread submits and
 * waits for while the next picture is encoded. There is one at a time, and nothing the batch submits runs beside it:
 * whoever submits, or needs what it writes, comes here first (mvk_flight_run) and runs it or waits for its end.
 *
 * Running it takes no lock of the batch, so a thread that holds that one may wait here. */
#include "mvk.h"

static struct {
    pthread_mutex_t lock; /* taken with the batch's held, never the other way round */
    pthread_cond_t ended;
    enum { NONE, HANDED, RUNNING } state;
    struct mvk_job job;
} flight = {.lock = PTHREAD_MUTEX_INITIALIZER, .ended = PTHREAD_COND_INITIALIZER};

void mvk_job_free(struct mvk_job *j) {
    free(j->use), free(j->cb), free(j->pass), free(j->wrote), free(j->held);
    memset(j, 0, sizeof *j);
}
void mvk_flight_hand_over(struct mvk_job *j) {
    pthread_mutex_lock(&flight.lock);
    flight.job = *j;
    flight.state = HANDED;
    pthread_mutex_unlock(&flight.lock);
    memset(j, 0, sizeof *j);
}
static void run(struct mvk_job *j) {
    char why[300] = "no memory";
    struct mvk_use **uses = malloc(j->uses * sizeof *uses);
    for (uint32_t i = 0; uses && i < j->uses; i++)
        uses[i] = &j->use[i];
    const bool ok = uses && (!j->cbs || mvk_run_many(uses, j->uses, j->cb, j->cbs, why, sizeof why));
    free(uses);
    if (!ok) {
        mvk_lasting_drop(); /* what was to fill them has not run */
        mvk_batch_failed();
        fprintf(stderr, "[malum:vk] a picture of %u passes failed: %s\n", j->passes, why);
    }
    for (uint32_t i = 0; i < j->passes; i++) {
        const struct mfrp_output *o = &j->pass[i].output;
        if (o->mark) o->mark(o->sid, o->width, o->height, 0, 0, ok ? o->width : 0, ok ? o->height : 0);
        if (!ok && j->pass[i].ticket) j->pass[i].ticket->failed = 1;
    }
    for (uint32_t i = 0; i < j->uses; i++)
        mvk_use_end(&j->use[i]);
    mvk_lasting_collect(j->number);
}
void mvk_flight_run(void) {
    pthread_mutex_lock(&flight.lock);
    if (flight.state == HANDED) {
        flight.state = RUNNING;
        pthread_mutex_unlock(&flight.lock);
        run(&flight.job);
        pthread_mutex_lock(&flight.lock);
        mvk_job_free(&flight.job);
        flight.state = NONE;
        pthread_cond_broadcast(&flight.ended);
    } else if (flight.state == RUNNING) {
        const uint64_t start = mvk_now();
        while (flight.state == RUNNING)
            pthread_cond_wait(&flight.ended, &flight.lock);
        MVK_COUNT(joined, 1);
        MVK_COUNT(joined_ns, mvk_now() - start);
    }
    pthread_mutex_unlock(&flight.lock);
}
bool mvk_flight_has(const struct mfrp_ticket *ticket) {
    bool has = false;
    pthread_mutex_lock(&flight.lock);
    for (uint32_t i = 0; flight.state != NONE && !has && i < flight.job.passes; i++)
        has = flight.job.pass[i].ticket == ticket;
    pthread_mutex_unlock(&flight.lock);
    return has;
}
bool mvk_flight_uses(const struct mvk_bo *bo, bool only_writes) {
    bool uses = false;
    pthread_mutex_lock(&flight.lock);
    if (flight.state != NONE) {
        const struct mvk_job *j = &flight.job;
        for (uint32_t i = 0; !uses && i < j->writes; i++)
            uses = j->wrote[i].buffer == bo->buffer || (bo->id && j->wrote[i].surface == bo->id);
        for (uint32_t i = 0; !only_writes && !uses && i < j->holds; i++)
            uses = j->held[i] == bo->buffer;
    }
    pthread_mutex_unlock(&flight.lock);
    return uses;
}
