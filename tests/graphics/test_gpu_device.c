// The plug-in's device layer (plugin/gpu_device.h) on the V3D: which request each call makes, and with what.
#include <IOKit/IOKitLib.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../malum-kext/v3d_jobs.h"

static struct {
    unsigned calls, selector, inputs, outputs;
    uint64_t in[5];
    MalumTfuJob copy;
} last;
static int answer;

static int scalar(unsigned connection, unsigned selector, const uint64_t *in, unsigned n, uint64_t *out,
                  uint32_t *count) {
    assert(connection == 7 && n <= 5 && !out == !count);
    if (selector == MALUM_QUIET_RELEASE_BUFFER && n == 1 && !in[0])
        return (int)0xe00002f0; // malum_request asks
    last.calls++;
    last.selector = selector;
    last.inputs = n;
    last.outputs = count ? *count : 0;
    memcpy(last.in, in, n * sizeof *in);
    for (unsigned i = 0; count && i < *count; ++i)
        out[i] = 100 + i;
    if (count && selector == MALUM_ACQUIRE_SCANOUT) *count = 4; // an older kernel: no handle
    return answer;
}

static int copy_job(unsigned connection, unsigned selector, const void *job, size_t size, uint64_t *time,
                    uint32_t *count) {
    assert(connection == 7 && selector == MALUM_SUBMIT_TFU && size == sizeof last.copy && *count == 1);
    memcpy(&last.copy, job, size);
    *time = 12;
    return answer;
}

static int map(unsigned connection, unsigned handle, mach_vm_address_t *address, mach_vm_size_t *size,
               unsigned flags) {
    assert(connection == 7 && handle == 5 && flags == (kIOMapAnywhere | kIOMapCopybackCache));
    *address = 0x4000;
    *size = 0x8000;
    return answer;
}

static int unmap(unsigned connection, unsigned handle, mach_vm_address_t address) {
    assert(connection == 7 && handle == 5 && address == 0x4000);
    return answer;
}

bool mf_iokit_seq_cache, mf_iokit_wait_room;

#define IOConnectCallScalarMethod(c, s, p, n, o, count) scalar(c, s, p, n, o, count)
#define IOConnectCallMethod(c, s, a, b, p, n, t, count, ...) copy_job(c, s, p, n, t, count)
#define IOConnectMapMemory64(c, h, task, a, size, f) map(c, h, a, size, f)
#define IOConnectUnmapMemory64(c, h, task, a) unmap(c, h, a)
#include "plugin/gpu_device.h"

static void expect(unsigned selector, unsigned inputs, unsigned outputs) {
    assert(last.calls == 1 && last.selector == selector && last.inputs == inputs && last.outputs == outputs);
    last.calls = 0;
}

static void buffers(void) {
    uint64_t bo[3] = {0};
    const uint64_t bytes = 4096, five = 5;
    uint32_t count = 3;
    assert(rv_gpu_bo_create(7, &bytes, bo, &count) == KERN_SUCCESS && bo[0] == 100 && bo[1] == 101 &&
           bo[2] == 102);
    expect(MALUM_CREATE_BUFFER, 1, 3);
    assert(last.in[0] == 4096);
    rv_gpu_bo_sync(7, &five);
    expect(MALUM_SYNC_BUFFER, 1, 0);
    assert(last.in[0] == 5);
    rv_gpu_bo_release(7, &five);
    expect(MALUM_QUIET_RELEASE_BUFFER, 1, 0);
    assert(last.in[0] == 5);

    uint32_t handle = 0, va = 0;
    assert(rv_gpu_import_surface(7, 9, &handle, &va) && handle == 100 && va == 101);
    expect(MALUM_IMPORT_SURFACE, 1, 3);
    assert(last.in[0] == 9 && !rv_gpu_import_surface(7, 0, &handle, &va) && !last.calls);

    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    assert(rv_gpu_bo_map(7, 5, &address, &size) == KERN_SUCCESS && address == 0x4000 && size == 0x8000);
    assert(rv_gpu_bo_unmap(7, 5, address) == KERN_SUCCESS);
}

static void copies(void) {
    uint64_t us = 0;
    uint32_t count = 1;
    RvGpuCopy copy;
    memset(&copy, 0xff, sizeof copy);
    rv_gpu_copy_set(&copy, 0x100000, 256, 0x200000, 128, 100, 50);
    assert(rv_gpu_copy(7, &copy, &us, &count) == KERN_SUCCESS && us == 12 && count == 1);
    const MalumTfuJob job = {.icfg = 101u << 16,
                             .iia = 0x100000,
                             .iis = 256,
                             .ioa = 0x200000,
                             .ios = 50u << 16 | 100,
                             .ioc = 128u << 16};
    assert(!memcmp(&job, &last.copy, sizeof job));

    // a checked plan sends the same job
    MalumTfuCopy plan;
    assert(malum_tfu_copy_plan((MalumTfuImage){0x100000, 0, 1024}, (MalumTfuImage){0x200000, 0, 512}, 100, 50,
                               &plan));
    memset(&copy, 0xff, sizeof copy);
    rv_gpu_copy_set_plan(&copy, &plan);
    memset(&last.copy, 0, sizeof last.copy);
    assert(rv_gpu_copy(7, &copy, &us, &count) == KERN_SUCCESS && !memcmp(&job, &last.copy, sizeof job));
}

static void display(void) {
    const uint64_t version = 2, index = 3, acquire[2] = {50000, 4};
    uint64_t out[5] = {0};
    uint32_t count = 1;
    assert(rv_gpu_display_swaps(7, &version, out, &count) == KERN_SUCCESS && count == 1 && out[0] == 100);
    expect(MALUM_ENABLE_DISPLAY_SWAPS, 1, 1);
    assert(last.in[0] == 2);

    count = 5;
    assert(rv_gpu_scanout_acquire(7, acquire, 2, out, &count) == KERN_SUCCESS && count == 4 && out[3] == 103);
    expect(MALUM_ACQUIRE_SCANOUT, 2, 5);
    assert(last.in[0] == 50000 && last.in[1] == 4);
    count = 5;
    rv_gpu_scanout_acquire(7, acquire, 1, out, &count);
    expect(MALUM_ACQUIRE_SCANOUT, 1, 5);

    count = 1;
    assert(rv_gpu_scanout_flip(7, &index, out, &count) == KERN_SUCCESS && out[0] == 100);
    expect(MALUM_FLIP_SCANOUT, 1, 1);
    assert(last.in[0] == 3);

    const uint64_t direct[5] = {3, 9, 1920, 1080, 7680};
    count = 4;
    assert(rv_gpu_scanout_direct(7, direct, 5, out, &count) == KERN_SUCCESS && out[3] == 103);
    expect(MALUM_DIRECT_SCANOUT, 5, 4);
    assert(!memcmp(last.in, direct, sizeof direct));
    rv_gpu_scanout_direct(7, direct, 5, NULL, NULL);
    expect(MALUM_DIRECT_SCANOUT, 5, 0);

    const uint64_t shown[3] = {9, 5, 7680};
    assert(rv_gpu_scanout_register(7, shown) == KERN_SUCCESS);
    expect(MALUM_REGISTER_SCANOUT_CONVERSION, 3, 0);
    assert(!memcmp(last.in, shown, sizeof shown));
}

// The caller decides what a refusal means, so every answer reaches it.
static void refusals(void) {
    const uint64_t in[5] = {0};
    uint64_t out[5] = {0};
    uint32_t count = 3, handle = 0, va = 0;
    mach_vm_address_t address = 0x4000;
    mach_vm_size_t size = 0;
    answer = (int)0xe00002c2;
    assert(rv_gpu_bo_create(7, in, out, &count) == answer && rv_gpu_bo_map(7, 5, &address, &size) == answer);
    assert(rv_gpu_bo_unmap(7, 5, 0x4000) == answer && !rv_gpu_import_surface(7, 9, &handle, &va));
    assert(rv_gpu_scanout_acquire(7, in, 2, out, &count) == answer);
    assert(rv_gpu_scanout_direct(7, in, 5, out, &count) == answer && rv_gpu_scanout_register(7, in) == answer);
    count = 1;
    RvGpuCopy copy;
    rv_gpu_copy_set(&copy, 0, 0, 0, 0, 0, 0);
    assert(rv_gpu_copy(7, &copy, out, &count) == answer && rv_gpu_scanout_flip(7, in, out, &count) == answer);
    assert(rv_gpu_display_swaps(7, in, out, &count) == answer);
}

int main(void) {
    buffers();
    copies();
    display();
    refusals();
    rv_gpu_seq_cache(true);
    assert(mf_iokit_seq_cache && !mf_iokit_wait_room);
    rv_gpu_seq_cache(false);
    rv_gpu_wait_room(true);
    assert(!mf_iokit_seq_cache && mf_iokit_wait_room);
    puts("gpu device PASS");
}
