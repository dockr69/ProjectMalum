/* The Metal plug-in's Vulkan back end (Turnip on the A690): the functions of malum-air2v3d/runtime/mfcs.h that the
 * plug-in draws and computes with, over Vulkan instead of the V3D. This header is the back end's own.
 *
 *   mvk_device.c    the Vulkan device, buffers, memory for a pass's uploads, command buffers
 *   mvk_format.c    pixel formats, vertex formats
 *   mvk_texture.c   textures and samplers
 *   mvk_pipeline.c  render pipelines and their variants
 *   mvk_bind.c      a stage's resources as a descriptor set
 *   mvk_pass.c      render passes and draws
 *   mvk_compute.c   kernels
 *   mvk_batch.c     queued passes that share a submission, and waiting for them
 *   mvk_order.c     the functions of mfcs.h that have nothing to do here
 *   mvk_stats.c     counters and the switches to measure on the board
 *   mvk_keep.c      command and descriptor pools kept from one pass to the next
 *   mvk_plugin.c    what the plug-in's device layer (malum-vk/plugin/gpu_device.h) is made of
 *   mvk_surface.c   an IOSurface's memory as a buffer, through Turnip
 *   mvk_ws.c        mfws.h, the V3D's own desktop compositor, as switched off
 *
 * Buffers are the memory everything lives in, as on the V3D: a texture is rows of pixels in a buffer (or in an
 * IOSurface). The GPU's own images are copies of it, made for one pass: filled before the pass and, if the pass
 * wrote them, copied back after it. A pass runs when it ends, and mfrp_pass_end returns when it has run; with the
 * batching (off: 'nobatch'), a queued one runs later, together with its neighbours (mvk_batch.c). */
#ifndef MVK_H
#define MVK_H
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#include "mfcs.h"
#include "air2nir.h"
#include "air_vk.h"

/* --- mvk_device.c -------------------------------------------------------- */
/* clang-format off */
#define MVK_FUNCTIONS(F)                                                                                    \
    F(AllocateCommandBuffers) F(AllocateDescriptorSets) F(AllocateMemory) F(BeginCommandBuffer)             \
    F(BindBufferMemory) F(BindImageMemory) F(CmdBeginQuery) F(CmdBeginRendering) F(CmdBindDescriptorSets)   \
    F(CmdBindIndexBuffer) F(CmdBindPipeline) F(CmdBlitImage) F(CmdFillBuffer) F(CmdBindVertexBuffers2) F(CmdCopyBuffer) F(CmdCopyBufferToImage) \
    F(CmdCopyImageToBuffer) F(CmdDispatch) F(CmdDraw) F(CmdDrawIndexed) F(CmdEndQuery) F(CmdEndRendering)   \
    F(CmdPipelineBarrier2) F(CmdPushConstants) F(CmdResetQueryPool) F(CmdSetBlendConstants)                 \
    F(CmdSetCullMode) F(CmdSetDepthBias) F(CmdSetDepthBiasEnable) F(CmdSetDepthBounds)                      \
    F(CmdSetDepthBoundsTestEnable) F(CmdSetDepthCompareOp) F(CmdSetDepthTestEnable)                         \
    F(CmdSetDepthWriteEnable) F(CmdSetFrontFace) F(CmdSetPrimitiveRestartEnable)                            \
    F(CmdSetPrimitiveTopology) F(CmdSetScissor) F(CmdSetStencilCompareMask) F(CmdSetStencilOp)              \
    F(CmdSetStencilReference) F(CmdSetStencilTestEnable) F(CmdSetStencilWriteMask) F(CmdSetViewport) F(CmdWriteTimestamp) \
    F(CreateBuffer) F(CreateCommandPool) F(CreateComputePipelines) F(CreateDescriptorPool)                  \
    F(CreateDescriptorSetLayout) F(CreateFence) F(CreateGraphicsPipelines) F(CreateImage)                   \
    F(CreateImageView) F(CreatePipelineCache) F(CreatePipelineLayout) F(CreateQueryPool) F(CreateSampler) F(DestroyBuffer)         \
    F(DestroyCommandPool) F(DestroyDescriptorPool) F(DestroyDescriptorSetLayout) F(DestroyFence)            \
    F(DestroyImage) F(DestroyImageView) F(DestroyPipeline) F(DestroyPipelineLayout) F(DestroyQueryPool)     \
    F(EndCommandBuffer) F(FreeMemory) F(GetBufferMemoryRequirements) F(GetDeviceQueue)                      \
    F(GetImageMemoryRequirements) F(GetImageSubresourceLayout) F(GetPipelineCacheData) F(GetQueryPoolResults) F(MapMemory) F(QueueSubmit) F(ResetCommandPool) F(ResetDescriptorPool)                        \
    F(ResetFences) F(UpdateDescriptorSets) F(WaitForFences)
/* clang-format on */
struct mvk_functions {
#define F(n) PFN_vk##n n;
    MVK_FUNCTIONS(F)
#undef F
};
extern struct mvk_functions vk;
struct mvk_gpu {
    VkDevice dev;
    VkQueue queue;
    uint32_t uniform_align, uniform_range;
    uint32_t threads, shared_size; /* of a threadgroup */
    float tick_ns;                 /* of the GPU's clock */
    uint32_t group[3], groups[3];  /* the largest threadgroup and dispatch, per dimension */
    uint32_t memory_type;          /* seen by the CPU, coherent */
    uint32_t surface_type;         /* seen by the CPU and cached, for memory that is not ours */
    pthread_mutex_t lock;          /* the queue, the buffer table, the samplers, pipelines' variants */
};
extern struct mvk_gpu gpu;
bool mvk_open(char *err, size_t err_size);
bool mvk_format_supported(VkFormat f, VkFormatFeatureFlags2 needs);
bool mvk_format_linear(VkFormat f, VkFormatFeatureFlags2 needs); /* the same for linear images */
bool mvk_format_fetched(VkFormat f); /* as a vertex attribute */
/* 0 and a message in err */
int mvk_fail(char *err, size_t err_size, const char *format, ...) __attribute__((format(printf, 3, 4)));
#define MVK_TRY(call, err, size)                                                                             \
    do {                                                                                                     \
        const VkResult r_ = (call);                                                                          \
        if (r_ != VK_SUCCESS) return mvk_fail(err, size, "%s: VkResult %d", #call, r_);                      \
    } while (0)

/* --- mvk_stats.c --------------------------------------------------------- */
/* Since the process began. target_in, target_out: bytes copied between memory and the images of render targets;
 * texture_in: into the images of textures; run_ns: from the submission to the fence. */
struct mvk_stats {
    uint64_t passes, draws, jobs, run_ns, flush_ns, flushed, target_in, target_out, texture_in;
    uint64_t encode_ns; /* from a pass's first call to its submission */
    /* the plug-in's (mvk_plugin_count) */
    uint64_t clears, clear_ns, cleared, presents, present_ns, read_ns, write_ns, written;
    uint64_t pools; /* command and descriptor pools made: each is GPU memory of its own */
    uint64_t imports; /* IOSurfaces mapped for the GPU */
    uint64_t stale; /* kept images whose memory had changed unannounced */
    uint64_t memories; /* made for images, none that was kept fitted */
    /* mvk_batch.c: passes that joined a batch, why batches were submitted, and the copies that keeping images saved */
    uint64_t batched, ended[4], kept_in, kept_out, kept_textures;
    uint64_t destroyed; /* pipelines */
    uint64_t stays_out, stays_shown; /* what stays (mvk_batch.c): written back, and shown from the image */
    /* mvk_flight.c: pictures another thread ran, and how often and long someone waited for one */
    uint64_t handed, joined, joined_ns;
};
extern struct mvk_stats mvk_stats;
#define MVK_COUNT(field, n) __atomic_add_fetch(&mvk_stats.field, (n), __ATOMIC_RELAXED)
uint64_t mvk_now(void); /* ns */
void mvk_stats_report(void);
bool mvk_stats_on(void); /* the word 'stats' is set */
/* True for the next PASSLOG_LINES lines after the word 'passlog' appears: what a picture is made of */
bool mvk_passlog(void);
void mvk_log(const char *line);
/* A stage this long is logged by itself. gap: the time from one picture on the screen to the next, which is also long
 * when nothing changes. */
static inline bool mvk_stalled(uint64_t ns, bool gap) {
    return ns >= 50000000u && (!gap || ns < 300000000u);
}
void mvk_stall(const char *what, uint64_t ns, bool gap); /* logs it if it is one and 'stats' is set */
bool mvk_copies_whole(void);
bool mvk_switched(const char *word); /* the switch file has it */
/* 'text': what is in the switch file at 'path', empty unless it is a regular file of root or of this user */
void mvk_switch_read(const char *path, char *text, size_t size);

/* Buffers. The plug-in names one by its handle; 0 is none. */
struct mvk_bo {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint64_t size;
    uint64_t address; /* the plug-in's name for byte 0: unique, above 4 GB, not the GPU's own address */
    void *map;
    void *
        surface; /* the IOSurface it is the memory of; its CPU caches are cleaned around every job (mvk_run) */
    uint32_t id; /* the surface's: two imports of one surface are two buffers with one memory */
    bool texture; /* mvk_bo_texture */
};
uint32_t mvk_bo_create(uint64_t size);
void mvk_bo_texture(uint32_t handle); /* it was made for a texture alone, and nobody else has a pointer into it */
void mvk_bo_release(uint32_t handle); /* the memory stays until the passes that use it have run */
bool mvk_bo_get(uint32_t handle, struct mvk_bo *bo); /* false: no such buffer */
uint32_t mvk_bo_import(uint32_t surface); /* the IOSurface with this id; released like any buffer */
/* The CPU's writes reach memory, and it reads from there next */
void mvk_bo_sync(const struct mvk_bo *bo);
bool mvk_coherent(void); /* mvk_coherent.c: surfaces need no flushing */
void mvk_coherent_force(int on); /* for the tests; -1: as it is */
void mvk_flush(const void *memory, uint64_t size); /* writes the CPU's caches back and empties them */

/* What a pass or a dispatch uses until it has run: command buffers, images, views, descriptor pools, uploads. */
struct mfrp_pipeline;
struct mvk_use {
    struct mvk_commands *commands;
    struct mvk_drawn_with {
        struct mvk_drawn_with *next;
        struct mfrp_pipeline *pipeline;
    } *pipelines; /* alive until the job has run, also when the caller destroys them */
    struct mvk_block {
        struct mvk_block *next;
        struct mvk_bo bo;
        uint64_t used;
    } *upload;
    struct mvk_object {
        struct mvk_object *next;
        VkImage image;
        VkImageView view;
        VkDeviceMemory memory; /* from mvk_memory_get */
        uint64_t size;
        uint32_t type;
        VkDescriptorPool pool;
        VkQueryPool queries;
        uint32_t *shared; /* how many objects have this image and memory; the last one destroys them. NULL: one */
    } *objects;
    VkDescriptorPool sets;  /* the newest pool */
    struct mvk_hold *holds; /* the buffers, whatever their handles name by now, and the bytes used */
    struct mvk_late {
        struct mvk_late *next;
        const void *from;
        void *to;
        uint64_t size;
    } *late; /* copies by the CPU when the job starts: the plug-in fills buffers until then */
    struct mvk_draw_times *times; /* mvk_draw_times.c */
};
bool mvk_use_begin(struct mvk_use *u, char *err, size_t err_size);
void mvk_use_end(struct mvk_use *u);
bool mvk_use_copy(struct mvk_use *u, void *to, const void *from, uint64_t size); /* in mvk_run */
/* Memory for an image that lives as long as its pass; what is there from before is undefined. The driver takes long
 * to map and unmap memory for the GPU, so some is kept for the next pass. *size: rounded up. */
VkDeviceMemory mvk_memory_get(uint64_t *size, uint32_t type);
void mvk_memory_put(VkDeviceMemory memory, uint64_t size, uint32_t type); /* the GPU is done with it */
struct mvk_object *mvk_use_object(struct mvk_use *u);
/* 'u' has the image and the memory of 'o' too, until it ends */
bool mvk_use_share(struct mvk_use *u, struct mvk_object *o);
void mvk_use_merge(struct mvk_use *u, struct mvk_use *from); /* objects and buffers of 'from', which is empty then */
bool mvk_use_holding(struct mvk_use *u, const struct mvk_use *from); /* holds the buffers that 'from' holds, unused so far */
/* A buffer for commands: every one they name must come from here. false: no such buffer, or no memory */
bool mvk_use_bo(struct mvk_use *u, uint32_t handle, struct mvk_bo *bo);
/* mvk_use_bo counts all of the buffer as read and written, for the CPU's caches. This one counts nothing: say what
 * with mvk_use_range. */
bool mvk_use_memory(struct mvk_use *u, uint32_t handle, struct mvk_bo *bo);
void mvk_use_range(struct mvk_use *u, VkBuffer buffer, uint64_t lo, uint64_t hi, bool written);
bool mvk_use_holds(const struct mvk_use *u, uint32_t handle);
uint32_t mvk_use_buffers(const struct mvk_use *u, VkBuffer *to); /* all it holds; to NULL: how many */
void mvk_use_copy_now(struct mvk_use *u);                        /* makes the copies of mvk_use_copy */
/* The same for the buffer that has the byte at 'address' */
bool mvk_use_address(struct mvk_use *u, uint64_t address, struct mvk_bo *bo);
/* Where in the buffer 'va' is: what is in a heap has the heap's handle and an address of its own. 0: at byte 0.
 * false: not in this buffer */
static inline bool mvk_bo_at(const struct mvk_bo *bo, uint64_t va, uint64_t *at) {
    *at = va ? va - bo->address : 0;
    return *at < bo->size;
}
VkCommandBuffer mvk_use_commands(struct mvk_use *u); /* begun; VK_NULL_HANDLE on failure */

/* --- mvk_keep.c ---------------------------------------------------------- */
/* Command and descriptor pools hold GPU memory, which takes the driver long to make and give back, so they are reset
 * and kept for the passes to come. 'put' only when the GPU is done with what came from them. */
struct mvk_commands *mvk_commands_get(void);                   /* NULL: no memory */
VkCommandBuffer mvk_commands_next(struct mvk_commands *c);     /* not begun; VK_NULL_HANDLE: none */
void mvk_commands_put(struct mvk_commands *c);
VkDescriptorPool mvk_sets_get(void); /* empty; VK_NULL_HANDLE: no memory */
void mvk_sets_put(VkDescriptorPool pool);
/* 'size' bytes for the GPU to read, NULL: none left */
void *mvk_use_upload(struct mvk_use *u, uint64_t size, VkBuffer *buffer, uint64_t *offset);
/* Ends the command buffers, which use what 'u' holds, runs them in order, and waits. */
bool mvk_run(struct mvk_use *u, VkCommandBuffer *cb, uint32_t count, char *err, size_t err_size);
/* The same for command buffers that use what several hold */
bool mvk_run_many(struct mvk_use **u, uint32_t uses, VkCommandBuffer *cb, uint32_t count, char *err,
                  size_t err_size);
/* Everything before is done and seen by everything after. */
void mvk_barrier(VkCommandBuffer cb);

/* --- mvk_surface.c (test/surface_host.c in the host's test) --------------- */
extern const char *const mvk_surface_extensions[];
extern const unsigned mvk_surface_extension_count;
extern const bool mvk_surface_pitch; /* a linear image can be given its rows' length */
extern const VkExternalMemoryHandleTypeFlagBits mvk_surface_handle; /* what the surface's memory was imported as */
/* Fills in buffer, memory, size and surface, which it retains. false: not possible, and nothing is left behind */
bool mvk_surface_open(uint32_t id, VkBufferUsageFlags usage, struct mvk_bo *bo);
void mvk_surface_close(void *surface);

/* The screen's memory as a buffer of this size, not mapped: the CPU has its own mapping of it. */
bool mvk_surface_screen(uint64_t size, VkBufferUsageFlags usage, struct mvk_bo *bo);
uint32_t mvk_bo_screen(uint64_t size); /* mvk_device.c */
struct mvk_screen_picture;
unsigned mvk_screen_around(const struct mvk_screen_picture *p, uint32_t out[4][4]);
void mvk_screen_close(void);           /* mvk_screen.c: gives the buffer back */

/* --- mvk_format.c -------------------------------------------------------- */
struct mvk_format {
    uint32_t mtl;
    VkFormat vk;
    uint8_t bytes, block; /* bytes per pixel, or per block of 'block' x 'block' */
    uint8_t type;         /* MVK_FLOAT ... */
    VkImageAspectFlags aspect;
};
enum { MVK_FLOAT, MVK_UINT, MVK_SINT };
enum { MVK_COPIED = 4096 }; /* bytes: a constant buffer at an odd offset is copied up to here */
enum { MVK_XR = 554 }; /* MTLPixelFormatBGR10_XR: air_vk_encode_xr */
const struct mvk_format *mvk_format(uint32_t mtl); /* NULL: not supported */
VkFormat mvk_linear(VkFormat f);                   /* the format of the same bits that is not sRGB */
/* 'wants': the shader input is a float, an unsigned or a signed integer */
VkFormat mvk_vertex_format(uint32_t mtl, unsigned wants);

/* --- mvk_lasting.c -------------------------------------------------------- */
struct mvk_image;
/* Batched passes only sample these: large textures' images that outlive a submission, until their memory is written. */
struct mvk_image *mvk_lasting_find(const struct mfcs_texture *t, const struct mvk_bo *bo);
/* Takes the image and its memory out of 'o'. false: not such a texture, or no room */
bool mvk_lasting_keep(const struct mvk_image *img, struct mvk_object *o, const struct mvk_bo *bo, uint64_t lo,
                      uint64_t hi);
void mvk_lasting_written(VkBuffer buffer, uint64_t lo, uint64_t hi);
void mvk_lasting_touched(const struct mvk_bo *bo); /* perhaps written, by whomever */
void mvk_lasting_drop(void);                       /* all of them: a job failed */
uint64_t mvk_lasting_next(void); /* numbers the submission that is made now; what is used from here on is the next one's */
void mvk_lasting_collect(uint64_t done); /* up to this number all have run */ /* every job has run and no pass is open: destroys what is not used any more */

/* --- mvk_texture.c ------------------------------------------------------- */
/* The images a pass has made so far, by the memory they copy */
struct mvk_image {
    struct mvk_image *next;
    struct mfcs_texture t;
    const struct mvk_format *f;
    VkImageUsageFlags usage;
    VkImage image;
    VkBuffer buffer; /* its memory, which the mvk_use holds */
    uint64_t base;   /* what the offsets in 't' count from */
    bool written;    /* copied back at the end */
    bool direct;     /* it is the memory itself: nothing to copy */
};
struct mvk_images {
    struct mvk_image *first;
    bool batched; /* sampled images may be the batch's, and stay for it */
    bool tiled;   /* an image of its own, not the surface's memory */
    /* memory the open pass draws into: a texture of it must not be the memory itself */
    struct mvk_drawn {
        VkBuffer buffer;
        uint64_t lo, hi;
    } drawn[MFRP_MAX_RTS];
    unsigned ndrawn;
};
/* The image of 't', copied from its memory in 'copy' unless 'fill' is off. */
struct mvk_image *mvk_image_get(struct mvk_images *l, struct mvk_use *u, VkCommandBuffer copy,
                                const struct mfcs_texture *t, VkImageUsageFlags usage, bool fill, char *err,
                                size_t err_size);
/* An image of its own memory, which 'o' has from then on, ready to use in 'cb' */
bool mvk_image_make(const VkImageCreateInfo *ci, VkImageAspectFlags aspect, VkCommandBuffer cb, struct mvk_object *o);
/* dim: MF_AIR_TEX_*, the type the function declares. level: one level (to write), or -1 for all. */
VkImageView mvk_image_view(struct mvk_use *u, const struct mvk_image *i, unsigned dim, int level);
/* box: x0, y0, x1, y1 of level 0, for a target of one level and layer; NULL: all of the image. An empty box copies
 * nothing. Both return the bytes copied. */
uint64_t mvk_image_load(VkCommandBuffer cb, const struct mvk_image *i, const uint32_t *box);
uint64_t mvk_image_store(VkCommandBuffer cb, const struct mvk_image *i, const uint32_t *box);
/* The bytes [lo, hi) of the buffer that the texture is in; false: not all of it */
bool mvk_image_range(const struct mfcs_texture *t, const struct mvk_bo *bo, uint64_t *lo, uint64_t *hi);
bool mvk_same_texture(const struct mfcs_texture *a, const struct mfcs_texture *b); /* one image serves both */
uint64_t mvk_box_bytes(const struct mvk_image *i, const uint32_t *box);
/* A pass uses the rows of the box (x0, y0, x1, y1) of a target of one level, NULL: all of it; for the CPU's caches */
void mvk_use_rows(struct mvk_use *u, const struct mvk_image *i, const uint32_t *box, bool written);
void mvk_images_drop(struct mvk_images *l); /* forgets them; the objects are the mvk_use's */
VkSampler mvk_sampler(const struct mfcs_sampler *s, bool compare); /* compare: for sample_compare */
struct mfcs_sampler mvk_inline_sampler(uint64_t bits);             /* AIR's packed constexpr sampler */

/* A surface whose rows the GPU can use as they are is not copied: the image is a linear one on the surface's own
 * memory (off: 'nodirect'). */
void mvk_direct_force(int on); /* for the tests; -1: as the switch says */

/* --- mvk_ycc.c ------------------------------------------------------------ */
bool mvk_ycc(const struct mfcs_texture *t); /* Y'CbCr in two planes */
/* Its picture in RGB, for functions to read: made by a kernel in 'copy', anew in each pass */
struct mvk_image *mvk_ycc_image(struct mvk_images *l, struct mvk_use *u, VkCommandBuffer copy,
                                const struct mfcs_texture *t, const struct mvk_bo *bo, VkImageUsageFlags usage,
                                char *err, size_t err_size);

/* --- mvk_batch.c ---------------------------------------------------------- */
enum { MVK_MAX_SEGMENTS = 32, MVK_PASS_CBS = 2 * MVK_MAX_SEGMENTS };
/* why a batch was submitted (mvk_stats.ended) */
enum { MVK_END_BARRIER, MVK_END_WAIT, MVK_END_NOT_QUEUED, MVK_END_OTHER, MVK_END_NONE };
struct mvk_kept; /* an image the batch keeps */
bool mvk_batch_on(void);
bool mvk_batch_wanted(void); /* this is WindowServer, whatever the switches say */
void mvk_batch_hold(bool on); /* the batch's lock, around the steps of the thread that encodes */
extern void (*mvk_batch_test_point)(
    void);                            /* tests: between a pass's last commands and its joining the batch */
void mvk_batch_force(int on);         /* for the tests; -1: as the switch says */
bool mvk_batch_flush(unsigned cause); /* runs what is pending */
/* What is pending becomes the picture in flight: mvk_flight_run, on any thread, runs it. false: nothing is pending, or
 * it cannot be handed over; nothing has changed then. */
bool mvk_batch_hand_over(void);
/* The CPU is about to read the buffer for a picture that has run: runs what still writes it */
void mvk_batch_settle(uint32_t handle);
/* The surface goes to the screen now: from the next batch on its image stays. Returns the one that has the picture, held
 * by 'u'; NULL: read memory, after mvk_batch_settle */
struct mvk_kept *mvk_batch_shown(uint32_t handle, struct mvk_use *u, struct mvk_image *out);
/* Copies the part of the surface's image to memory now, if it stays and memory is behind. false: could not, or the image
 * is not laid out as the part says */
struct mvk_screen_part;
bool mvk_batch_read(const struct mvk_screen_part *part);
void mvk_batch_failed(void);     /* the job of a picture in flight has failed; takes no lock */
void mvk_stays_force(int on);    /* for the tests: surfaces of any size; -1: as the switches say */
unsigned mvk_stays_count(void);

/* --- mvk_draw_times.c ----------------------------------------------------- */
bool mvk_draw_times_on(void);
void mvk_draw_times_force(void (*tell)(const char *line)); /* for the tests: on, and where lines go; NULL: as the switches say */
/* Around each draw of a pass. copy: runs before 'draw', outside of rendering. number: the draw's in its pass */
void mvk_draw_times_before(struct mvk_use *u, VkCommandBuffer copy, VkCommandBuffer draw, uint32_t number);
void mvk_draw_times_after(struct mvk_use *u, VkCommandBuffer draw, const struct mfrp_pipeline *pl,
                          const struct mfrp_draw_state *st, uint32_t vertices, VkRect2D r, bool reads);
void mvk_draw_times_report(const struct mvk_use *u, uint32_t pass); /* the job has run */
void mvk_draw_times_free(struct mvk_use *u);

/* --- mvk_flight.c --------------------------------------------------------- */
struct mvk_job {
    struct mvk_use *use;
    VkCommandBuffer *cb;
    struct mvk_job_pass {
        struct mfrp_ticket *ticket;
        struct mfrp_output output;
    } *pass;
    struct mvk_job_write {
        VkBuffer buffer;
        uint32_t surface;
    } *wrote;       /* memory it writes */
    VkBuffer *held; /* all it uses */
    uint32_t uses, cbs, passes, writes, holds;
    uint64_t number; /* mvk_lasting_next */
};
void mvk_job_free(struct mvk_job *j);              /* the arrays */
void mvk_flight_hand_over(struct mvk_job *j);      /* takes it over; there is none in flight */
void mvk_flight_run(void);                         /* on return there is none: run here, or by another thread */
bool mvk_flight_has(const struct mfrp_ticket *t);  /* a pass of it has the ticket */
bool mvk_flight_uses(const struct mvk_bo *bo, bool only_writes);
/* A kernel joins the batch like a pass, between mvk_batch_begin and mvk_batch_end, with mvk_batch_hold around all of
 * it. Then, for each texture it wrote: */
void mvk_batch_wrote(const struct mvk_bo *bo, uint64_t lo, uint64_t hi);
/* memory [lo, hi) of 'bo' is about to be written other than by drawing: kept images of it go; what is newer than
 * memory is there first */
void mvk_batch_overwritten(const struct mvk_bo *bo, uint64_t lo, uint64_t hi);
/* 'asker': named in the pass log. 0 as a handle: always runs what is pending */
void mvk_batch_wait(uint32_t handle, void *asker);        /* if it uses this buffer, or a surface is meant */
void mvk_batch_wait_writes(uint32_t handle, void *asker); /* if it writes it */
/* One pass at a time is encoded into the batch: false, another one is. True: end with _end or _abort */
bool mvk_batch_begin(struct mvk_use *u);
void mvk_batch_abort(void);
/* Takes over 'u' and the command buffers. cause other than MVK_END_NONE: submit now, then 'then' (arg) */
bool mvk_batch_end(struct mvk_use *u, const VkCommandBuffer *cb, uint32_t count, struct mfrp_ticket *ticket,
                   const struct mfrp_output *output, unsigned cause, void (*then)(void *), void *arg);
struct mvk_kept *mvk_batch_target(struct mvk_images *list, struct mvk_use *u, VkCommandBuffer copy,
                                  const struct mfcs_texture *t, VkImageUsageFlags usage, char *err,
                                  size_t err_size);
struct mvk_image *mvk_kept_image(struct mvk_kept *k);
/* After a segment of the pass, and after its last one: box NULL, the target was cleared and so is all new; else it
 * was loaded and drawn inside the box, which mvk_batch_ended loads in 'copy' as far as the image lacks it. */
void mvk_batch_drawn(struct mvk_kept *k, const uint32_t *box);
void mvk_batch_ended(struct mvk_kept *k, VkCommandBuffer copy, const uint32_t *box);
struct mvk_image *mvk_batch_sampled(VkCommandBuffer copy, const struct mfcs_texture *t,
                                    const struct mvk_bo *bo, uint64_t lo, uint64_t hi,
                                    VkImageUsageFlags usage);
void mvk_batch_keep_texture(const struct mvk_image *img, const struct mvk_bo *bo, uint64_t lo, uint64_t hi);
void mvk_batch_buffer_read(const struct mvk_bo *bo);

/* --- mvk_cache.c --------------------------------------------------------- */
VkPipelineCache mvk_cache(void);     /* every pipeline is made with it */
void mvk_cache_changed(void);        /* after a pipeline was made: the file follows in a few seconds */
void mvk_cache_use(const char *dir); /* before the first pipeline, in place of the user's cache directory; NULL: no file */
/* The file: NULL unless this build of the plug-in wrote it and it is whole. The caller frees. */
void *mvk_cache_read(const char *path, size_t *size);
bool mvk_cache_write(const char *path, void *data, size_t size);

/* --- mvk_bind.c ---------------------------------------------------------- */
/* The translator and Mesa's NIR passes are used by one thread at a time (mvk_pipeline.c). */
struct mvk_stage {
    struct nir_shader *nir;
    struct mf_air_info info;
    uint32_t written; /* textures */
    bool stores;      /* writes buffers */
    uint32_t indexed; /* constant buffers read at offsets only known at run time: always storage buffers */
    uint16_t extent[MFCS_MAX_BUFFERS]; /* the others: how far they are read; 0: further than is worth a copy */
};
/* The constant buffer slots to read as storage buffers, for air_vk_lower: Vulkan cannot bind these offsets. Short
 * ones are copied instead, or CoreAnimation's offsets would make a new variant every few draws; not where the GPU
 * may still write them ('pending'): what is not in this pass has run. */
uint32_t mvk_storage_mask(const struct mvk_stage *s, const struct mfcs_buffer *b, bool pending);
/* Of the textures the stage writes, those whose format is sRGB, for air_vk_encode_srgb */
uint32_t mvk_srgb_mask(const struct mvk_stage *s, const struct mfcs_texture *t);
void mvk_stage_scan(struct mvk_stage *s); /* fills in 'written' */
struct mvk_set {
    struct air_vk_layout layout;
    VkDescriptorSetLayout dsl;
};
/* Of the textures the stage uses, those in Metal's XR format */
uint32_t mvk_xr_mask(const struct mvk_stage *s, const struct mfcs_texture *t);
struct mvk_bindings {
    const struct mfcs_buffer *buffers;
    const struct mfcs_texture *textures;
    const struct mfcs_sampler *samplers;
    const VkImageView *color; /* attachments, for [[color(n)]] inputs */
};
/* A descriptor set of this layout; a new pool when the last one is full */
VkDescriptorSet mvk_set_get(struct mvk_use *u, VkDescriptorSetLayout l);
bool mvk_bind(struct mvk_use *u, struct mvk_images *images, VkCommandBuffer copy, const struct mvk_set *set,
              const struct mvk_stage *stage, const struct mvk_bindings *b, VkDescriptorSet *out, char *err,
              size_t err_size);

/* --- mvk_pipeline.c ------------------------------------------------------ */
struct mvk_variant_key {
    uint32_t storage[2], srgb[2], xr[2];
    uint8_t topology; /* 0 points, 1 lines, 2 triangles */
    uint8_t lines, depth_clamp;
};
struct mvk_variant {
    struct mvk_variant *next;
    struct mfrp_pipeline *owner;
    enum { MVK_QUEUED, MVK_BUILDING, MVK_READY, MVK_FAILED } state;
    bool sent; /* to a worker */
    char *why; /* it failed */
    struct mvk_variant_key key;
    struct mvk_set set[2];
    VkPipelineLayout layout;
    VkPipeline pipeline;
};
struct mfrp_pipeline {
    struct mvk_stage stage[2];   /* vertex, fragment (nir NULL: none) */
    struct mfrp_pipeline_desc d; /* without the pointers */
    uint32_t vertex_buffers;     /* slots [[stage_in]] reads */
    struct air_vk_xr xr;         /* the render targets */
    struct mvk_variant *variants;
    unsigned building; /* compiles that still use it */
    unsigned users;    /* uses (struct mvk_use) whose commands draw with it; under the compiler's lock */
    bool destroyed;    /* by the caller: the last use frees it */
    uint64_t functions; /* a hash: the functions and their constants, without the state around them */
    char name[160];
};
/* The commands of 'u' are going to draw with 'p'; false: no memory. mvk_use_end lets go. */
bool mvk_use_pipeline(struct mvk_use *u, struct mfrp_pipeline *p);
void mvk_pipelines_release(struct mvk_use *u);
/* waits for the compiler; NULL: failed */
const struct mvk_variant *mvk_variant_get(struct mfrp_pipeline *p, const struct mvk_variant_key *key,
                                          char *err, size_t err_size);
#endif
