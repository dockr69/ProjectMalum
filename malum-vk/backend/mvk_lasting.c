/* Images of large textures that stay from one submission to the next (mvk.h). A desktop's wallpaper is 66 MB, or 88 MB
 * with its smaller levels, and was read into a new image for every picture.
 *
 * Which textures: those whose memory was made for a texture alone (mvk_bo_texture). The app has no pointer into it, so
 * whatever writes it is known here: a GPU job that names the memory as written (mvk_use_range), or as a buffer
 * (mvk_use_address), and the CPU, which waits for the GPU first (mvk_batch_wait, mvk_batch_wait_writes). Each ends the
 * image's use. Besides, words all over the memory are compared once per submission. */
#include "mvk.h"

enum { MOST = 32, WORDS = 1024, IDLE = 240 };
static const uint64_t least = 4ull << 20, most_bytes = 768ull << 20;

static struct {
    pthread_mutex_t lock; /* no other is taken with it held */
    struct lasting {
        struct mvk_image img; /* image: none, the entry is free */
        VkDeviceMemory memory;
        uint64_t size, lo, hi, address, used, compared;
        uint32_t type;
        const uint8_t *map;
        bool gone; /* not handed out any more; destroyed when no job uses it */
        uint32_t word[WORDS];
    } e[MOST];
    uint32_t count;
    uint64_t bytes, now; /* submissions */
} all = {.lock = PTHREAD_MUTEX_INITIALIZER, .now = 1};

static void words(const struct lasting *l, uint32_t *to) {
    const uint64_t step = (l->hi - l->lo) / WORDS & ~3ull;
    for (unsigned i = 0; i < WORDS; i++)
        memcpy(&to[i], l->map + ((l->lo + 3) & ~3ull) + step * i, 4);
}
struct mvk_image *mvk_lasting_find(const struct mfcs_texture *t, const struct mvk_bo *bo) {
    struct mvk_image *found = NULL;
    if (!bo->texture) return NULL;
    pthread_mutex_lock(&all.lock);
    for (unsigned i = 0; i < MOST && !found; i++) {
        struct lasting *l = &all.e[i];
        if (!l->img.image || l->gone || l->address != bo->address || !mvk_same_texture(&l->img.t, t)) continue;
        if (l->compared != all.now) {
            uint32_t word[WORDS];
            words(l, word);
            l->compared = all.now;
            if (memcmp(word, l->word, sizeof word)) {
                l->gone = true;
                MVK_COUNT(stale, 1);
                continue;
            }
        }
        l->used = all.now;
        found = &l->img;
    }
    pthread_mutex_unlock(&all.lock);
    return found;
}
bool mvk_lasting_keep(const struct mvk_image *img, struct mvk_object *o, const struct mvk_bo *bo, uint64_t lo,
                      uint64_t hi) {
    if (!bo->texture || !bo->map || hi > bo->size || hi - lo < least || mvk_switched("nolasting")) return false;
    struct lasting *l = NULL;
    pthread_mutex_lock(&all.lock);
    for (unsigned i = 0; i < MOST && !l && all.bytes + o->size <= most_bytes; i++)
        if (!all.e[i].img.image) l = &all.e[i];
    if (l) {
        l->img = *img;
        l->img.next = NULL;
        l->memory = o->memory, l->size = o->size, l->type = o->type;
        l->lo = lo, l->hi = hi, l->address = bo->address, l->map = bo->map;
        l->used = l->compared = all.now;
        l->gone = false;
        words(l, l->word);
        o->image = VK_NULL_HANDLE, o->memory = VK_NULL_HANDLE; /* the pass no longer destroys them */
        all.bytes += l->size;
        all.count++;
    }
    pthread_mutex_unlock(&all.lock);
    return l != NULL;
}
static void end(VkBuffer buffer, uint64_t address, uint64_t lo, uint64_t hi, bool every) {
    if (!__atomic_load_n(&all.count, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&all.lock);
    for (unsigned i = 0; i < MOST; i++) {
        struct lasting *l = &all.e[i];
        if (l->img.image && (every || ((buffer ? l->img.buffer == buffer : l->address == address) && lo < l->hi &&
                                       l->lo < hi)))
            l->gone = true;
    }
    pthread_mutex_unlock(&all.lock);
}
void mvk_lasting_written(VkBuffer buffer, uint64_t lo, uint64_t hi) {
    if (buffer) end(buffer, 0, lo, hi, false);
}
void mvk_lasting_touched(const struct mvk_bo *bo) {
    if (bo->texture) end(VK_NULL_HANDLE, bo->address, 0, UINT64_MAX, false);
}
void mvk_lasting_drop(void) {
    end(VK_NULL_HANDLE, 0, 0, 0, true);
}
uint64_t mvk_lasting_next(void) {
    pthread_mutex_lock(&all.lock);
    const uint64_t number = all.now++;
    pthread_mutex_unlock(&all.lock);
    return number;
}
void mvk_lasting_collect(uint64_t done) {
    if (!__atomic_load_n(&all.count, __ATOMIC_RELAXED)) return;
    struct lasting *old[MOST];
    unsigned n = 0;
    pthread_mutex_lock(&all.lock);
    for (unsigned i = 0; i < MOST; i++) {
        struct lasting *l = &all.e[i];
        if (l->img.image && l->used <= done && (l->gone || all.now - l->used > IDLE)) l->gone = true, old[n++] = l;
    }
    pthread_mutex_unlock(&all.lock);
    for (unsigned i = 0; i < n; i++) {
        vk.DestroyImage(gpu.dev, old[i]->img.image, NULL);
        mvk_memory_put(old[i]->memory, old[i]->size, old[i]->type);
        pthread_mutex_lock(&all.lock);
        old[i]->img.image = VK_NULL_HANDLE;
        all.bytes -= old[i]->size;
        all.count--;
        pthread_mutex_unlock(&all.lock);
    }
}
