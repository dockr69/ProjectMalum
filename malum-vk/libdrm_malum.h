/* libdrm_malum: where the libdrm subset gets its devices from, and the calls the Turnip patches use. */
#ifndef LIBDRM_MALUM_H
#define LIBDRM_MALUM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct malum_msm;

struct malum_drm_backend {
    void *ctx;
    int (*present)(void *ctx);                 /* is there an accelerator to report */
    struct malum_msm *(*open)(void *ctx);      /* a new connection; NULL on failure */
    void (*close)(void *ctx, struct malum_msm *dev);
    uint64_t (*now_ns)(void *ctx);             /* CLOCK_MONOTONIC: syncobj wait deadlines */
};

/* The board's: MalumA690Accelerator through IOKit (malum_msm_iokit.c). Host tests define their own. */
struct malum_drm_backend malum_drm_default_backend(void);
/* Replaces the backend (tests); NULL goes back to the default. */
void malum_drm_set_backend(const struct malum_drm_backend *b);

/* A GEM_INFO(GET_OFFSET) token of the descriptor's device mapped (the mapping lives until the buffer is closed);
 * NULL with errno on failure. Turnip's msm_bo_map calls this instead of mmap. */
void *drmMalumMap(int fd, uint64_t offset, uint64_t size);

/* A descriptor that stands for the IOSurface with this id, for VkImportMemoryFdInfoKHR (DMA_BUF or OPAQUE_FD) and
 * drmPrimeFDToHandle; -1 with errno on failure. It holds no reference: the kernel looks the surface up at the import,
 * with the rights of this process, and the caller keeps the surface alive until then. Closed like any descriptor (a
 * successful vkAllocateMemory does that). */
int drmMalumSurfaceFD(uint32_t surface);
/* The size of a buffer of the descriptor's device in bytes; 0 with errno on failure. */
uint64_t drmMalumBoSize(int fd, uint32_t handle);

#ifdef __cplusplus
}
#endif

#endif
