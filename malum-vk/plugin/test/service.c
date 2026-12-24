/* The kernel service the plug-in is loaded for, made up: a display that is not there right now and no GPU, like the
 * Q8B's (malum-kext/q8b_cpu_accel.cpp). Linked into the test in place of IOKit's functions, or with INTERPOSE a library
 * that dyld inserts: everything that is not about this service goes on to IOKit then. */
#include <IOKit/IOKitLib.h>
#include <string.h>
#include "../../../malum-kext/v3d_jobs.h"

enum { PORT = 0x1234, CONNECTION = 0x5678, UNSUPPORTED = (int)0xe00002c7 };
static unsigned refused;
unsigned refused_requests(void);
unsigned refused_requests(void) {
    return refused;
}
/* A display for bench_windowserver.m: until it is set, there is none. */
static struct {
    uint8_t *memory;
    uint32_t width, height, pitch;
} display;
void made_up_display(uint8_t *memory, uint32_t width, uint32_t height, uint32_t pitch);
void made_up_display(uint8_t *memory, uint32_t width, uint32_t height, uint32_t pitch) {
    display.memory = memory;
    display.width = width, display.height = height, display.pitch = pitch;
}
#ifdef INTERPOSE
#define NAME(f) my_##f
#define PASS(ours, f, ...)                                                                                   \
    if (!(ours)) return f(__VA_ARGS__)
#define HOOK(f)                                                                                              \
    __attribute__((used, section("__DATA,__interpose"))) static const void *const hook_##f[2] = {            \
        (const void *)my_##f, (const void *)f}
#else
#define NAME(f) f
#define PASS(ours, f, ...) (void)(ours)
#define HOOK(f) _Static_assert(1, "")
#endif

kern_return_t NAME(IOServiceOpen)(io_service_t service, task_port_t task, uint32_t type,
                                  io_connect_t *connection) {
    PASS(service == PORT, IOServiceOpen, service, task, type, connection);
    (void)task, (void)type;
    *connection = CONNECTION;
    return service == PORT ? KERN_SUCCESS : kIOReturnNoDevice;
}
HOOK(IOServiceOpen);
kern_return_t NAME(IOServiceClose)(io_connect_t c) {
    PASS(c == CONNECTION, IOServiceClose, c);
    return KERN_SUCCESS;
}
HOOK(IOServiceClose);
kern_return_t NAME(IORegistryEntryGetRegistryEntryID)(io_registry_entry_t entry, uint64_t *id) {
    PASS(entry == PORT, IORegistryEntryGetRegistryEntryID, entry, id);
    *id = entry;
    return KERN_SUCCESS;
}
HOOK(IORegistryEntryGetRegistryEntryID);
static kern_return_t request(uint32_t selector, uint64_t *out, uint32_t *nout, void *sout, size_t *nsout) {
    if (selector == MALUM_GPU_INFO && sout && *nsout >= sizeof(MalumGpuInfo)) {
        const MalumGpuInfo info = {.ver = 71, .iprev = 7, .total_qpus = 16};
        memcpy(sout, &info, *nsout = sizeof info);
        return KERN_SUCCESS;
    }
    if (selector == MALUM_QUERY_QUEUE && out && *nout >= MALUM_QUEUE_WORDS) {
        memset(out, 0, (*nout = MALUM_QUEUE_WORDS) * sizeof *out);
        return KERN_SUCCESS;
    }
    if (selector == MALUM_FRAMEBUFFER_INFO && display.memory && out && *nout >= 5) {
        const uint64_t info[5] = {1, display.width, display.height, display.pitch,
                                  (uint64_t)display.pitch * display.height};
        memcpy(out, info, sizeof info);
        *nout = 5;
        return KERN_SUCCESS;
    }
    refused++;
    return UNSUPPORTED;
}
kern_return_t NAME(IOConnectCallMethod)(mach_port_t c, uint32_t s, const uint64_t *in, uint32_t nin,
                                        const void *sin, size_t nsin, uint64_t *out, uint32_t *nout,
                                        void *sout, size_t *nsout) {
    PASS(c == CONNECTION, IOConnectCallMethod, c, s, in, nin, sin, nsin, out, nout, sout, nsout);
    (void)in, (void)nin, (void)sin, (void)nsin;
    return request(s, out, nout, sout, nsout);
}
HOOK(IOConnectCallMethod);
kern_return_t NAME(IOConnectCallScalarMethod)(mach_port_t c, uint32_t s, const uint64_t *in, uint32_t nin,
                                              uint64_t *out, uint32_t *nout) {
    PASS(c == CONNECTION, IOConnectCallScalarMethod, c, s, in, nin, out, nout);
    (void)in, (void)nin;
    return request(s, out, nout, NULL, NULL);
}
HOOK(IOConnectCallScalarMethod);
kern_return_t NAME(IOConnectCallStructMethod)(mach_port_t c, uint32_t s, const void *in, size_t nin,
                                              void *out, size_t *nout) {
    PASS(c == CONNECTION, IOConnectCallStructMethod, c, s, in, nin, out, nout);
    (void)in, (void)nin;
    return request(s, NULL, NULL, out, nout);
}
HOOK(IOConnectCallStructMethod);
kern_return_t NAME(IOConnectMapMemory64)(io_connect_t c, uint32_t type, task_port_t task,
                                         mach_vm_address_t *address, mach_vm_size_t *size,
                                         IOOptionBits options) {
    PASS(c == CONNECTION, IOConnectMapMemory64, c, type, task, address, size, options);
    (void)task, (void)options;
    if (type == MALUM_FB_PRIMARY && display.memory) {
        *address = (mach_vm_address_t)(uintptr_t)display.memory;
        *size = (mach_vm_size_t)display.pitch * display.height;
        return KERN_SUCCESS;
    }
    refused++;
    return UNSUPPORTED;
}
HOOK(IOConnectMapMemory64);
