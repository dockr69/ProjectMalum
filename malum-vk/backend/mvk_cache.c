/* Compiled pipelines on disk. Turnip needs seconds for CoreAnimation's larger shaders, and the desktop waits for them
 * after every start. One file per program in the user's own cache directory (Darwin's, mode 0700). It is only read
 * when it was written whole, by this very build of the plug-in: a damaged shader can hang the GPU. */
#include "mvk.h"
#include <CommonCrypto/CommonDigest.h>
#include <dispatch/dispatch.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <mach-o/loader.h>
#include <sys/stat.h>
#include <unistd.h>

enum { MAX_SIZE = 64 << 20, SAVE_DELAY_S = 3 };
struct head {
    char magic[8];
    uint8_t image[16]; /* the plug-in's LC_UUID */
    uint8_t digest[CC_SHA256_DIGEST_LENGTH];
    uint64_t size; /* of what follows */
};
static const char magic[8] = "MVKPIPE1";

static struct {
    pthread_mutex_t lock;
    bool chosen, opened, saving; /* the directory is; the cache was tried; a save is on its way */
    char path[1024];             /* "": nothing is kept on disk */
    size_t saved;                /* the cache's size as it is on disk */
    VkPipelineCache cache;
} c = {.lock = PTHREAD_MUTEX_INITIALIZER};

static bool image_uuid(uint8_t out[16]) {
    Dl_info i;
    if (!dladdr((const void *)image_uuid, &i)) return false;
    const struct mach_header_64 *h = i.dli_fbase;
    const uint8_t *p = (const uint8_t *)(h + 1);
    for (uint32_t n = 0; n < h->ncmds; n++) {
        const struct load_command *l = (const struct load_command *)p;
        if (l->cmd == LC_UUID) {
            memcpy(out, ((const struct uuid_command *)l)->uuid, 16);
            return true;
        }
        p += l->cmdsize;
    }
    return false;
}

static bool transfer(int fd, void *data, size_t size, bool out) {
    for (uint8_t *p = data; size;) {
        const ssize_t n = out ? write(fd, p, size) : read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

void *mvk_cache_read(const char *path, size_t *size) {
    const int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    struct head h;
    uint8_t image[16], digest[CC_SHA256_DIGEST_LENGTH];
    void *data = NULL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 022) &&
        transfer(fd, &h, sizeof h, false) && !memcmp(h.magic, magic, sizeof magic) && image_uuid(image) &&
        !memcmp(h.image, image, sizeof image) && h.size && h.size <= MAX_SIZE &&
        (uint64_t)st.st_size == sizeof h + h.size && (data = malloc(h.size)) &&
        transfer(fd, data, h.size, false)) {
        CC_SHA256(data, (CC_LONG)h.size, digest);
        if (!memcmp(digest, h.digest, sizeof digest)) {
            close(fd);
            *size = h.size;
            return data;
        }
    }
    free(data);
    close(fd);
    return NULL;
}

/* A new file takes the old one's place, so that no reader sees half of one. */
bool mvk_cache_write(const char *path, void *data, size_t size) {
    struct head h = {.size = size};
    char temporary[1100];
    if (!size || size > MAX_SIZE || !image_uuid(h.image)) return false;
    memcpy(h.magic, magic, sizeof magic);
    CC_SHA256(data, (CC_LONG)size, h.digest);
    snprintf(temporary, sizeof temporary, "%s.XXXXXX", path);
    const int fd = mkstemp(temporary); /* mode 0600 */
    if (fd < 0) return false;
    bool ok = transfer(fd, &h, sizeof h, true) && transfer(fd, data, size, true) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok && rename(temporary, path) == 0;
    if (!ok) unlink(temporary);
    return ok;
}

/* This program's file in `dir`, which is made if it is missing; false if others could write there. */
static bool choose(const char *dir) {
    struct stat st;
    if (mkdir(dir, 0700) && errno != EEXIST) return false;
    if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || st.st_mode & 077) return false;
    char name[64];
    snprintf(name, sizeof name, "%s", getprogname() ? getprogname() : "");
    for (char *p = name; *p; p++)
        if (*p == '/') *p = '_';
    return (size_t)snprintf(c.path, sizeof c.path, "%s/%s.pipelines", dir, name) < sizeof c.path;
}
void mvk_cache_use(const char *dir) {
    pthread_mutex_lock(&c.lock);
    c.chosen = true;
    if (!dir || !choose(dir)) c.path[0] = 0;
    pthread_mutex_unlock(&c.lock);
}

VkPipelineCache mvk_cache(void) {
    pthread_mutex_lock(&c.lock);
    if (!c.opened) {
        c.opened = true;
        char dir[900];
        const size_t n = c.chosen ? 0 : confstr(_CS_DARWIN_USER_CACHE_DIR, dir, sizeof dir);
        static const char leaf[] = "/com.malum.MalumV3DMetal"; /* as the V3D's shaders (mfv3d_shader.c) */
        if (n > 1 && n + sizeof leaf <= sizeof dir) {
            strcpy(dir + n - 1, leaf);
            if (!choose(dir)) c.path[0] = 0;
        }
        size_t size = 0;
        void *data = c.path[0] ? mvk_cache_read(c.path, &size) : NULL;
        VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO, .initialDataSize = size,
                                        .pInitialData = data};
        if (vk.CreatePipelineCache(gpu.dev, &ci, NULL, &c.cache) != VK_SUCCESS) c.cache = VK_NULL_HANDLE;
        c.saved = size;
        free(data);
    }
    const VkPipelineCache cache = c.cache;
    pthread_mutex_unlock(&c.lock);
    return cache;
}

static void save(void *unused) {
    (void)unused;
    pthread_mutex_lock(&c.lock);
    c.saving = false; /* what is compiled from here on asks for another save */
    const size_t before = c.saved;
    pthread_mutex_unlock(&c.lock);
    size_t size = 0;
    if (vk.GetPipelineCacheData(gpu.dev, c.cache, &size, NULL) != VK_SUCCESS || size <= before ||
        size > MAX_SIZE)
        return;
    void *data = malloc(size);
    if (data && vk.GetPipelineCacheData(gpu.dev, c.cache, &size, data) == VK_SUCCESS &&
        mvk_cache_write(c.path, data, size)) {
        pthread_mutex_lock(&c.lock);
        if (size > c.saved) c.saved = size;
        pthread_mutex_unlock(&c.lock);
    }
    free(data);
}
void mvk_cache_changed(void) {
    pthread_mutex_lock(&c.lock);
    const bool start = c.cache && c.path[0] && !c.saving;
    if (start) c.saving = true;
    pthread_mutex_unlock(&c.lock);
    if (start)
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, SAVE_DELAY_S * NSEC_PER_SEC),
                         dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, save);
}
