/* A load shaped like Minecraft, straight on a Vulkan driver: mc_bench DRIVER [options]. Chunk sections with many
 * indexed draws (or indirect draws), a texture atlas with mip levels, depth, a solid, an alpha-tested and a blended
 * layer, uniforms, rebuilt meshes and particles uploaded each frame, and a full-screen last pass, two frames in
 * flight. CPU stages by the clock, GPU stages by timestamps, pictures checked by reading them back.
 *
 *   --load light|normal|heavy   (--distance, --caves, --rebuilds, --particles override)
 *   --size WxH (1920x1080)      --draws direct|indirect
 *   --window | --fullscreen     --interval 0|1 (with a window; 1)
 *   --frames N | --seconds S    (8 s, at most 30)
 *   --split                     a render pass per layer, to time each (costs more on a tiler)
 *   --check-every N             read back every Nth frame as well as the first and the last
 *   --verify                    the same frame with direct and with indirect draws must give the same picture
 *   --dump FILE                 the last read-back as PPM       --break-probes   make the checks fail on purpose
 *   --hide-window               likewise for the check of the screen
 *
 * With a window the frame rate counts presents. Whether frames reach the screen is checked at the end with two plain
 * colours, in the window's picture and, with the Screen Recording permission, in the display's. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "mc_gpu.h"
#include "mc_window.h"

mc_options opt = {.width = 1920, .height = 1080, .interval = 1, .seconds = 8, .load = "normal",
         .distance = -1, .caves = -1, .rebuilds = -1, .particles = -1};

const float sky[3] = {0.55f, 0.70f, 0.95f};
static const char *const cpu_names[CPU_STAGES] = {"wait", "acquire", "cull", "update", "record", "submit", "present"};
static item *visible[MC_LAYERS];
static uint32_t visible_count[MC_LAYERS], particle_quads, rebuild_next;
static uint64_t drawn_draws, drawn_triangles, drawn_frames;
static double *cpu_samples[CPU_STAGES], *gpu_samples[QUERIES], *frame_samples;
static uint32_t cpu_count, gpu_count, frame_count;
static unsigned checks, wrong;

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ---- the frame ---- */

static float eye[3], forward[3];

static void camera(frame_uniform *u, unsigned number) {
    const float yaw = 0.7f + 0.004f * (float)number, pitch = -0.25f, fov = 1.22f /* 70 degrees */;
    eye[0] = 8, eye[1] = world.top - 8, eye[2] = 8;
    forward[0] = cosf(pitch) * cosf(yaw), forward[1] = sinf(pitch), forward[2] = cosf(pitch) * sinf(yaw);
    const float right[3] = {-sinf(yaw), 0, cosf(yaw)};
    const float up[3] = {right[1] * forward[2] - right[2] * forward[1], right[2] * forward[0] - right[0] * forward[2],
                         right[0] * forward[1] - right[1] * forward[0]};
    const float f = 1 / tanf(fov / 2), near = 0.05f, far = 1000, depths = far / (far - near);
    const float x = f * (float)opt.height / (float)opt.width, *rows[3] = {right, up, forward};
    float view[3][4];
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) view[r][c] = rows[r][c];
        view[r][3] = -(rows[r][0] * eye[0] + rows[r][1] * eye[1] + rows[r][2] * eye[2]);
    }
    for (int c = 0; c < 4; c++) { /* column major; y points down in Vulkan's clip space */
        u->view_projection[c * 4 + 0] = x * view[0][c];
        u->view_projection[c * 4 + 1] = -f * view[1][c];
        u->view_projection[c * 4 + 2] = depths * view[2][c] - (c == 3 ? depths * near : 0);
        u->view_projection[c * 4 + 3] = view[2][c];
    }
    memcpy(u->camera, eye, 12);
    memcpy(u->fog, sky, 12);
    u->range[0] = (float)opt.distance * 16 * 0.7f, u->range[1] = (float)opt.distance * 16;
}

static int nearer(const void *a, const void *b) {
    const float x = ((const item *)a)->key, y = ((const item *)b)->key;
    return (x > y) - (x < y);
}

/* the sections in view, solid and cutout ones near to far, blended ones far to near */
static void cull(const float m[16]) {
    float planes[5][4]; /* left, right, two of top and bottom, near */
    for (int c = 0; c < 4; c++) {
        const float x = m[c * 4], y = m[c * 4 + 1], z = m[c * 4 + 2], w = m[c * 4 + 3];
        planes[0][c] = w + x, planes[1][c] = w - x, planes[2][c] = w + y, planes[3][c] = w - y, planes[4][c] = z;
    }
    memset(visible_count, 0, sizeof visible_count);
    for (uint32_t i = 0; i < world.count; i++) {
        const mc_section *s = &world.sections[i];
        int out = 0;
        for (int p = 0; p < 5 && !out; p++) {
            float d = planes[p][3];
            for (int a = 0; a < 3; a++) d += planes[p][a] * (planes[p][a] > 0 ? s->high[a] : s->low[a]);
            out = d < 0;
        }
        if (out) continue;
        float key = 0;
        for (int a = 0; a < 3; a++) {
            const float d = (s->low[a] + s->high[a]) / 2 - eye[a];
            key += d * d;
        }
        visible[s->layer][visible_count[s->layer]++] =
            (item){s->layer == MC_TRANSLUCENT ? -key : key, i};
    }
    for (int l = 0; l < MC_LAYERS; l++) qsort(visible[l], visible_count[l], sizeof(item), nearer);
}

static void clip_quad(mc_vertex *v, float x0, float y0, float x1, float y1, float z, int tile, int r, int g, int b) {
    const float w = (float)opt.width, h = (float)opt.height;
    float u0, v0, u1, v1;
    mc_uv(tile, &u0, &v0, &u1, &v1);
    for (int i = 0; i < 4; i++) {
        const int right = i == 1 || i == 2, up = i >= 2;
        v[i] = (mc_vertex){.position = {(right ? x1 : x0) / w * 2 - 1, (up ? y0 : y1) / h * 2 - 1, z},
                           .color = {(uint8_t)r, (uint8_t)g, (uint8_t)b, 255},
                           .uv = {right ? u1 : u0, up ? v0 : v1}};
    }
}

/* Quads in screen space whose colour after a right frame is known: the depth test (red before green behind it), the
 * alpha test (half a tile over blue) and blending (half white over blue). Quads 0-2 solid, 3 cutout, 4 blended. */
static void probes(mc_vertex *v) {
    const float u = (float)opt.height / 12;
    clip_quad(v, u, u, 2 * u, 2 * u, 0.0004f, MC_WHITE, 255, 0, 0);
    clip_quad(v + 4, u, u, 2 * u, 2 * u, opt.broken ? 0.0002f : 0.0006f, MC_WHITE, 0, 255, 0);
    clip_quad(v + 8, 3 * u, u, 6 * u, 2 * u, 0.0008f, MC_WHITE, 0, 0, 255);
    clip_quad(v + 12, 3 * u, u, 4 * u, 2 * u, 0.0004f, MC_HALF, 255, 255, 255);
    clip_quad(v + 16, 5 * u, u, 6 * u, 2 * u, 0.0004f, MC_PALE, 255, 255, 255);
}

static void update(struct frame *f, unsigned number, const frame_uniform *u) {
    memcpy(f->uniform.mapped, u, sizeof *u);
    mc_vertex *v = f->particles.mapped;
    float u0, v0, u1, v1;
    mc_uv(MC_LEAVES, &u0, &v0, &u1, &v1);
    for (uint32_t p = 0; p < particle_quads; p++) { /* falling leaves in front of the camera */
        const float a = (float)p * 2.39996f, far = 4 + (float)(p % 97) * 0.4f;
        const float spread = (float)(p % 53) / 53 - 0.5f, fall = fmodf((float)(p % 89) + 0.05f * (float)number, 20);
        const float c[3] = {eye[0] + forward[0] * far + cosf(a) * far * spread, eye[1] - 2 - fall * far / 40,
                            eye[2] + forward[2] * far + sinf(a) * far * spread};
        for (int i = 0; i < 4; i++) {
            const int right = i == 1 || i == 2, up = i >= 2;
            *v++ = (mc_vertex){
                .position = {c[0] - forward[2] * (right ? 0.1f : -0.1f), c[1] + (up ? 0.1f : -0.1f),
                             c[2] + forward[0] * (right ? 0.1f : -0.1f)},
                .color = {255, 255, 255, 255}, .uv = {right ? u1 : u0, up ? v0 : v1}, .light = {65535, 65535},
                .normal = {0, 127, 0, 0}};
        }
    }
    probes((mc_vertex *)f->particles.mapped + (size_t)opt.particles * 4);
}

/* meshes "rebuilt" this frame: copies of what is there, so that the picture stays */
static void rebuild(struct frame *f, VkCommandBuffer cb) {
    VkDeviceSize at = 0;
    for (int i = 0; i < opt.rebuilds && world.count; i++) {
        const mc_section *s = &world.sections[rebuild_next++ % world.count];
        const VkDeviceSize size = (VkDeviceSize)s->quads * 4 * sizeof(mc_vertex);
        memcpy((char *)f->staging.mapped + at, world.vertices[s->buffer] + s->first_vertex, size);
        const VkBufferCopy copy = {at, (VkDeviceSize)s->first_vertex * sizeof(mc_vertex), size};
        CmdCopyBuffer(cb, f->staging.buffer, vertex_buffers[s->buffer].buffer, 1, &copy);
        at += size;
    }
}

static void draw_layer(struct frame *f, VkCommandBuffer cb, int layer, int indirect, uint32_t *written) {
    const item *list = visible[layer];
    const VkDeviceSize zero = 0;
    VkDrawIndexedIndirectCommand *commands = f->indirect.mapped;
    for (uint32_t i = 0; i < visible_count[layer];) {
        const uint32_t buffer = world.sections[list[i].section].buffer, start = *written;
        CmdBindVertexBuffers(cb, 0, 1, &vertex_buffers[buffer].buffer, &zero);
        for (; i < visible_count[layer] && world.sections[list[i].section].buffer == buffer; i++) {
            const mc_section *s = &world.sections[list[i].section];
            drawn_triangles += s->quads * 2, drawn_draws++;
            if (indirect)
                commands[(*written)++] = (VkDrawIndexedIndirectCommand){s->quads * 6, 1, 0, (int32_t)s->first_vertex,
                                                                        list[i].section};
            else
                CmdDrawIndexed(cb, s->quads * 6, 1, 0, (int32_t)s->first_vertex, list[i].section);
        }
        if (indirect)
            CmdDrawIndexedIndirect(cb, f->indirect.buffer, start * sizeof *commands, *written - start,
                                   sizeof *commands);
    }
}

static void begin_rendering(VkCommandBuffer cb, VkImageView target, VkImageView depths, int clear) {
    const VkRenderingAttachmentInfo c = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = target,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = !depths ? VK_ATTACHMENT_LOAD_OP_DONT_CARE
                  : clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .clearValue.color.float32 = {sky[0], sky[1], sky[2], 1}};
    const VkRenderingAttachmentInfo d = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = depths,
        .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
        .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = opt.split ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .clearValue.depthStencil = {1, 0}};
    const VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = {{0, 0}, {(uint32_t)opt.width, (uint32_t)opt.height}},
                                  .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &c,
                                  .pDepthAttachment = depths ? &d : NULL};
    CmdBeginRendering(cb, &info);
    const VkViewport viewport = {0, 0, (float)opt.width, (float)opt.height, 0, 1};
    const VkRect2D scissor = info.renderArea;
    CmdSetViewport(cb, 0, 1, &viewport);
    CmdSetScissor(cb, 0, 1, &scissor);
}

static void layer_contents(struct frame *f, VkCommandBuffer cb, int layer, int indirect, uint32_t *written) {
    const VkPipeline pipelines[MC_LAYERS] = {solid, cutout, translucent};
    const VkDeviceSize probe_at = (VkDeviceSize)opt.particles * 4 * sizeof(mc_vertex);
    static const uint32_t world_space = 0, screen_space = 1;
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[layer]);
    CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, scene_layout, 0, 1, &f->set, 0, NULL);
    CmdBindIndexBuffer(cb, indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    CmdPushConstants(cb, scene_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &screen_space);
    CmdBindVertexBuffers(cb, 0, 1, &f->particles.buffer, &probe_at);
    CmdDrawIndexed(cb, layer == MC_SOLID ? 18 : 6, 1, 0, layer == MC_SOLID ? 0 : layer == MC_CUTOUT ? 12 : 16, 0);
    CmdPushConstants(cb, scene_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &world_space);
    draw_layer(f, cb, layer, indirect, written);
    if (layer == MC_CUTOUT && particle_quads) {
        const VkDeviceSize zero = 0;
        CmdBindVertexBuffers(cb, 0, 1, &f->particles.buffer, &zero);
        CmdDrawIndexed(cb, particle_quads * 6, 1, 0, 0, world.count);
    }
}

#define STAMP(i) CmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, f->queries, i)

static void record(struct frame *f, VkImage target, VkImageView target_view, int indirect, int read) {
    const VkCommandBuffer cb = f->commands;
    const VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    uint32_t written = 0, stamp = 0;
    CHECK(ResetCommandBuffer(cb, 0));
    CHECK(BeginCommandBuffer(cb, &begin));
    CmdResetQueryPool(cb, f->queries, 0, QUERIES);
    STAMP(stamp++);
    /* the frame before still reads the vertices */
    memory_barrier(cb, VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT, 0);
    rebuild(f, cb);
    memory_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT, VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT);
    STAMP(stamp++);
    image_barrier(cb, color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    const VkPipelineStageFlags2 tests =
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    image_barrier(cb, depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, tests, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  tests,
                  VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
    for (int layer = 0; layer < MC_LAYERS; layer++) {
        if (!layer || opt.split) begin_rendering(cb, color.view, depth.view, !layer);
        layer_contents(f, cb, layer, indirect, &written);
        if (opt.split || layer == MC_LAYERS - 1) {
            CmdEndRendering(cb);
            STAMP(stamp++);
            if (layer != MC_LAYERS - 1)
                memory_barrier(cb, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | tests,
                               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | tests,
                               VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
        }
    }
    image_barrier(cb, color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_READ_BIT);
    image_barrier(cb, target, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    begin_rendering(cb, target_view, VK_NULL_HANDLE, 0);
    CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, post);
    CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, post_layout, 0, 1, &post_set, 0, NULL);
    CmdDraw(cb, 3, 1, 0, 0);
    CmdEndRendering(cb);
    STAMP(stamp++);
    VkImageLayout layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    if (read) {
        image_barrier(cb, target, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        const VkBufferImageCopy whole = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                         .imageExtent = {(uint32_t)opt.width, (uint32_t)opt.height, 1}};
        CmdCopyImageToBuffer(cb, target, layout, readback.buffer, 1, &whole);
        memory_barrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    }
    if (swapchain)
        image_barrier(cb, target, VK_IMAGE_ASPECT_COLOR_BIT, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                      VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, 0, 0);
    CHECK(EndCommandBuffer(cb));
}

/* ---- checks and figures ---- */

static void expect(const char *what, float px, float py, float r, float g, float b, int near) {
    const int x = (int)px, y = (int)py;
    const uint8_t *p = (const uint8_t *)readback.mapped + ((size_t)y * (size_t)opt.width + (size_t)x) * 4;
    const float dx = ((float)x + 0.5f) / (float)opt.width - 0.5f, dy = ((float)y + 0.5f) / (float)opt.height - 0.5f;
    const float shade = 1 - 0.3f * (dx * dx + dy * dy);
    const int want[3] = {(int)(r * shade + 0.5f), (int)(g * shade + 0.5f), (int)(b * shade + 0.5f)};
    const int same = abs(p[2] - want[0]) <= 3 && abs(p[1] - want[1]) <= 3 && abs(p[0] - want[2]) <= 3;
    if (same == near) return;
    if (wrong++ < 8)
        printf("wrong: %s at %d,%d is %d,%d,%d, %s%d,%d,%d\n", what, x, y, p[2], p[1], p[0], near ? "not " : "as ",
               want[0], want[1], want[2]);
}
static void check_picture(void) {
    const float u = (float)opt.height / 12, w = (float)opt.width, h = (float)opt.height;
    const unsigned before = wrong;
    expect("the near probe", 1.5f * u, 1.5f * u, 255, 0, 0, 1);
    expect("the cut-out half", 3.25f * u, 1.5f * u, 0, 0, 255, 1);
    expect("the kept half", 3.75f * u, 1.5f * u, 255, 255, 255, 1);
    expect("the blended probe", 5.5f * u, 1.5f * u, 128, 128, 255, 1);
    expect("the sky", w / 2, 2, sky[0] * 255, sky[1] * 255, sky[2] * 255, 1);
    expect("the ground", w / 2, h - 3, sky[0] * 255, sky[1] * 255, sky[2] * 255, 0);
    checks++;
    if (wrong != before) wrong = before + 1; /* count pictures, not pixels */
}

static int ascending(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
static void line(const char *name, double *samples, uint32_t n) {
    double sum = 0;
    for (uint32_t i = 0; i < n; i++) sum += samples[i];
    qsort(samples, n, sizeof *samples, ascending);
    printf("  %-12s %7.2f mean  %7.2f median  %7.2f 99th  %7.2f worst\n", name, n ? sum / n : 0,
           n ? samples[n / 2] : 0, n ? samples[n * 99 / 100] : 0, n ? samples[n - 1] : 0);
}

static void gpu_times(struct frame *f) {
    const uint32_t stamps = opt.split ? 6 : 4;
    uint64_t t[QUERIES];
    const VkResult r = GetQueryPoolResults(device, f->queries, 0, stamps, sizeof t, t, 8,
                                           VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    f->timed = 0;
    if (r != VK_SUCCESS) { /* a GPU that wrote no time: said once, the frame has no GPU figures */
        static int said;
        if (!said++) printf("no timestamps: VkResult %d\n", r);
        return;
    }
    for (uint32_t i = 0; i + 1 < stamps; i++) gpu_samples[i][gpu_count] = (double)(t[i + 1] - t[i]) * tick_ns / 1e6;
    gpu_samples[stamps - 1][gpu_count] = (double)(t[stamps - 1] - t[0]) * tick_ns / 1e6;
    gpu_count++;
}

/* one frame; 'counted' adds it to the figures */
static void frame(unsigned number, int indirect, int read, int counted) {
    struct frame *f = &frames[number % FLIGHT];
    double t[CPU_STAGES + 1];
    t[0] = now();
    CHECK(WaitForFences(device, 1, &f->fence, VK_TRUE, 10000000000ull));
    if (f->timed) gpu_times(f);
    CHECK(ResetFences(device, 1, &f->fence));
    t[1] = now();
    uint32_t image = 0;
    if (swapchain) {
        mc_window_events();
        const VkResult r = acquire_image(device, swapchain, 1000000000ull, f->acquired, VK_NULL_HANDLE, &image);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) FAIL("acquire: VkResult %d", r);
    }
    t[2] = now();
    frame_uniform u = {0};
    camera(&u, number);
    cull(u.view_projection);
    t[3] = now();
    update(f, number, &u);
    t[4] = now();
    record(f, swapchain ? swap[image].image : offscreen.image, swapchain ? swap[image].view : offscreen.view, indirect,
           read);
    t[5] = now();
    const VkPipelineStageFlags output = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = swapchain ? 1 : 0,
                                 .pWaitSemaphores = &f->acquired, .pWaitDstStageMask = &output,
                                 .commandBufferCount = 1, .pCommandBuffers = &f->commands,
                                 .signalSemaphoreCount = swapchain ? 1 : 0, .pSignalSemaphores = &rendered[image]};
    CHECK(QueueSubmit(queue, 1, &submit, f->fence));
    t[6] = now();
    if (swapchain) {
        const VkPresentInfoKHR present = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
                                          .pWaitSemaphores = &rendered[image], .swapchainCount = 1,
                                          .pSwapchains = &swapchain, .pImageIndices = &image};
        const VkResult r = queue_present(queue, &present);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) FAIL("present: VkResult %d", r);
    }
    t[7] = now();
    drawn_frames++;
    f->timed = counted && !read;
    if (read) {
        CHECK(WaitForFences(device, 1, &f->fence, VK_TRUE, 10000000000ull));
        check_picture();
    }
    if (counted && !read) {
        for (int i = 0; i < CPU_STAGES; i++) cpu_samples[i][cpu_count] = (t[i + 1] - t[i]) * 1e3;
        cpu_count++;
    }
}

#ifdef __APPLE__
/* one frame of a plain colour on the screen */
static void present_colour(int colour) {
    struct frame *f = &frames[0];
    CHECK(WaitForFences(device, 1, &f->fence, VK_TRUE, 10000000000ull));
    CHECK(ResetFences(device, 1, &f->fence));
    uint32_t image = 0;
    const VkResult r = acquire_image(device, swapchain, 1000000000ull, f->acquired, VK_NULL_HANDLE, &image);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) FAIL("acquire: VkResult %d", r);
    const VkCommandBuffer cb = f->commands;
    const VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(ResetCommandBuffer(cb, 0));
    CHECK(BeginCommandBuffer(cb, &begin));
    image_barrier(cb, swap[image].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    const VkRenderingAttachmentInfo c = {
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = swap[image].view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue.color.float32 = {colour ? 0 : 1, colour ? 1 : 0, colour ? 0 : 1, 1}};
    const VkRenderingInfo info = {VK_STRUCTURE_TYPE_RENDERING_INFO,
                                  .renderArea = {{0, 0}, {(uint32_t)opt.width, (uint32_t)opt.height}},
                                  .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &c};
    CmdBeginRendering(cb, &info);
    CmdEndRendering(cb);
    image_barrier(cb, swap[image].image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                  VK_ACCESS_2_MEMORY_WRITE_BIT, 0, 0);
    CHECK(EndCommandBuffer(cb));
    const VkPipelineStageFlags output = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1,
                                 .pWaitSemaphores = &f->acquired, .pWaitDstStageMask = &output,
                                 .commandBufferCount = 1, .pCommandBuffers = &cb,
                                 .signalSemaphoreCount = 1, .pSignalSemaphores = &rendered[image]};
    CHECK(QueueSubmit(queue, 1, &submit, f->fence));
    const VkPresentInfoKHR present = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
                                      .pWaitSemaphores = &rendered[image], .swapchainCount = 1,
                                      .pSwapchains = &swapchain, .pImageIndices = &image};
    const VkResult p = queue_present(queue, &present);
    if (p != VK_SUCCESS && p != VK_SUBOPTIMAL_KHR) FAIL("present: VkResult %d", p);
    mc_window_events();
}

/* Do presented frames reach the screen? 0 when they were seen not to. */
static int screen_check(void) {
    int own = 1, shown = 1; /* over both colours: the second tells a new frame from an old one left standing */
    if (opt.hidden) mc_window_hide();
    for (int colour = 0; colour < 2; colour++) {
        int o = 0, d = 0;
        const double start = now();
        do {
            present_colour(colour);
            usleep(50000);
            o = mc_window_shows(0, colour);
            d = mc_window_shows(1, colour);
        } while ((o == 0 || d == 0) && now() - start < 1.5);
        own = o < own ? o : own;
        shown = d < shown ? d : shown;
    }
    const int listed = mc_window_describe();
    printf("screen: window's own picture: %s\n",
           own > 0 ? "shows the frames" : own ? "cannot be read" : "does NOT show the frames");
    printf("screen: display's picture: %s\n",
           shown > 0 ? "shows the frames"
           : shown   ? "cannot be read (it needs the Screen Recording permission)"
                     : "does NOT show the frames");
    if (!listed || own == 0 || shown == 0) {
        puts("screen: NOT ON SCREEN; the frame rate above counts presents nobody saw");
        return 0;
    }
    puts(shown > 0 ? "screen: verified (the frame rate counts presents)"
                   : "screen: not verified on screen (the frame rate counts presents)");
    return 1;
}
#endif

static int verify(void) {
    const size_t size = (size_t)opt.width * (size_t)opt.height * 4;
    uint8_t *first = malloc(size);
    if (!first) FAIL("memory");
    particle_quads = (uint32_t)opt.particles;
    frame(0, 0, 1, 0);
    memcpy(first, readback.mapped, size);
    frame(0, 1, 1, 0);
    size_t differ = 0;
    for (size_t i = 0; i < size; i += 4) differ += memcmp(first + i, (uint8_t *)readback.mapped + i, 4) != 0;
    CHECK(DeviceWaitIdle(device));
    if (differ) return printf("direct and indirect: %zu pixels differ\n", differ), 1;
    printf("direct and indirect: the same picture; %u read-backs, %u wrong\n", checks, wrong);
    return wrong != 0;
}

static void write_picture(const char *path) {
    FILE *file = fopen(path, "wb");
    if (!file) FAIL("cannot write %s", path);
    fprintf(file, "P6\n%d %d\n255\n", opt.width, opt.height);
    const uint8_t *p = readback.mapped;
    for (size_t i = 0; i < (size_t)opt.width * (size_t)opt.height; i++, p += 4)
        fputc(p[2], file), fputc(p[1], file), fputc(p[0], file);
    fclose(file);
}

static void options(int argc, char **argv) {
    for (int i = 2; i < argc; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : "";
        if (!strcmp(a, "--window")) opt.window = 1;
        else if (!strcmp(a, "--fullscreen")) opt.window = opt.fullscreen = 1;
        else if (!strcmp(a, "--split")) opt.split = 1;
        else if (!strcmp(a, "--hide-window")) opt.hidden = 1;
        else if (!strcmp(a, "--verify")) opt.verify = 1;
        else if (!strcmp(a, "--break-probes")) opt.broken = 1;
        else if (!*v) FAIL("%s?", a);
        else {
            i++;
            if (!strcmp(a, "--load")) opt.load = v;
            else if (!strcmp(a, "--distance")) opt.distance = atoi(v);
            else if (!strcmp(a, "--caves")) opt.caves = atoi(v);
            else if (!strcmp(a, "--rebuilds")) opt.rebuilds = atoi(v);
            else if (!strcmp(a, "--particles")) opt.particles = atoi(v);
            else if (!strcmp(a, "--size") && sscanf(v, "%dx%d", &opt.width, &opt.height) == 2) continue;
            else if (!strcmp(a, "--draws") && (!strcmp(v, "direct") || !strcmp(v, "indirect")))
                opt.indirect = *v == 'i';
            else if (!strcmp(a, "--interval")) opt.interval = atoi(v) != 0;
            else if (!strcmp(a, "--frames")) opt.frames = atoi(v);
            else if (!strcmp(a, "--seconds")) opt.seconds = atof(v);
            else if (!strcmp(a, "--check-every")) opt.check_every = atoi(v);
            else if (!strcmp(a, "--dump")) opt.dump = v;
            else FAIL("unknown: %s %s", a, v);
        }
    }
    static const struct {
        const char *name;
        int distance, caves, rebuilds, particles;
    } loads[] = {{"light", 8, 64, 2, 500}, {"normal", 12, 150, 6, 2000}, {"heavy", 24, 150, 16, 6000}};
    int found = 0;
    for (int i = 0; i < 3; i++)
        if (!strcmp(opt.load, loads[i].name)) {
            found = 1;
            if (opt.distance < 0) opt.distance = loads[i].distance;
            if (opt.caves < 0) opt.caves = loads[i].caves;
            if (opt.rebuilds < 0) opt.rebuilds = loads[i].rebuilds;
            if (opt.particles < 0) opt.particles = loads[i].particles;
        }
    if (!found) FAIL("--load light, normal or heavy");
    if (opt.distance < 1 || opt.distance > 32 || opt.width < 320 || opt.height < 180 || opt.width > 4096 ||
        opt.height > 4096 || opt.seconds <= 0 || opt.seconds > 30 || opt.frames < 0 || opt.frames > MAX_FRAMES ||
        opt.caves > 1000 || opt.rebuilds > 256 || opt.particles > 100000)
        FAIL("option out of range");
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "mc_bench VULKAN_DRIVER_OR_LOADER [options]\n"), 2;
    options(argc, argv);
    alarm(120); /* a hang ends */
    void *layer = NULL;
    if (opt.window) {
#ifdef __APPLE__
        layer = mc_window_open(opt.width, opt.height, opt.fullscreen);
#endif
        if (!layer) FAIL("no window");
    }
    const double start = now();
    world = mc_world_build(opt.distance, opt.caves);
    for (int l = 0; l < MC_LAYERS; l++)
        if (!(visible[l] = malloc(world.count * sizeof(item)))) FAIL("memory");
    open_device(argv[1], layer);
    upload_static();
    make_resources();
    particle_quads = (uint32_t)opt.particles;
    printf("load %s at %dx%d, %s draws%s: %u columns, %u sections, %.2f M quads in the world (%.1f s to make)\n",
           opt.load, opt.width, opt.height, opt.indirect ? "indirect" : "direct", opt.split ? ", a pass per layer" : "",
           world.columns, world.count, (double)world.quads / 1e6, now() - start);
    if (opt.verify) return verify();

    for (int i = 0; i < CPU_STAGES; i++) cpu_samples[i] = malloc(MAX_FRAMES * sizeof(double));
    for (int i = 0; i < QUERIES; i++) gpu_samples[i] = malloc(MAX_FRAMES * sizeof(double));
    frame_samples = malloc(MAX_FRAMES * sizeof(double));
    const int warmup = opt.frames ? 0 : 30;
    unsigned number = 0;
    frame(number++, opt.indirect, 1, 0);
    for (int i = 0; i < warmup; i++) frame(number++, opt.indirect, 0, 0);
    drawn_draws = drawn_triangles = drawn_frames = 0;
    const double begin = now();
    double last = begin;
    int settling = opt.frames ? 0 : FLIGHT; /* after the first read-back */
    for (unsigned n = 0; opt.frames ? n + 1 < (unsigned)opt.frames : now() - begin < opt.seconds; n++) {
        if (n >= MAX_FRAMES - 1) break;
        const int read = opt.check_every > 0 && number % (unsigned)opt.check_every == 0;
        frame(number++, opt.indirect, read, 1);
        const double t = now();
        /* a read-back empties the queue: the frames right after it do not wait for one another */
        if (read) settling = FLIGHT;
        else if (settling) settling--;
        else frame_samples[frame_count++] = (t - last) * 1e3;
        last = t;
    }
    const uint64_t draws = drawn_draws, triangles = drawn_triangles, counted = drawn_frames;
    frame(number++, opt.indirect, 1, 0);
    CHECK(DeviceWaitIdle(device));
    for (int i = 0; i < FLIGHT; i++)
        if (frames[i].timed) gpu_times(&frames[i]);

    double sum = 0;
    for (uint32_t i = 0; i < frame_count; i++) sum += frame_samples[i];
    if (counted)
        printf("drawn per frame: %llu draws, %llu triangles\n", (unsigned long long)(draws / counted),
               (unsigned long long)(triangles / counted));
    printf("%u frames, %.1f fps\nframe ms\n", frame_count, sum > 0 ? frame_count * 1e3 / sum : 0);
    line("frame", frame_samples, frame_count);
    printf("CPU ms\n");
    for (int i = 0; i < CPU_STAGES; i++) line(cpu_names[i], cpu_samples[i], cpu_count);
    static const char *const whole[] = {"upload", "world", "post", "total"};
    static const char *const each[] = {"upload", "solid", "cutout", "translucent", "post", "total"};
    printf("GPU ms\n");
    for (int i = 0; i < (opt.split ? 6 : 4); i++) line(opt.split ? each[i] : whole[i], gpu_samples[i], gpu_count);
    printf("checks: %u read-backs, %u wrong\n", checks, wrong);
    if (opt.dump) write_picture(opt.dump);
    int unseen = 0;
#ifdef __APPLE__
    if (swapchain) unseen = !screen_check();
#endif
    puts(wrong || unseen ? "FAIL" : "PASS");
    return wrong != 0 || unseen;
}
