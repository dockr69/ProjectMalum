/* a690_probe: the A690 accelerator end to end from user space, for the board (boot-args malum_gpu_spike=9
 * malum_gpu_cooled=1 malum_gpu_accel=1). Opens MalumA690Accelerator, reads the GPU id, makes a target buffer
 * and an IB with one CP_MEM_WRITE, submits it, waits for its fence and reads the word back through the
 * client's own mapping. Then the same into an IOSurface it imports. Prints PASS/FAIL lines; exit 0 only when every step passed.
 *
 * Method table (malum-kext/gpu_a690_uc.hpp): 0 GET_PARAM, 1 GEM_NEW, 2 GEM_INFO, 3 GEM_CLOSE, 4 SUBMIT,
 * 5 WAIT, 6 GEM_IMPORT; clientMemoryForType(type = buffer handle) maps a buffer.
 *
 * Build: clang -arch arm64 -O2 -o a690_probe a690_probe.c -framework IOKit \
 *        -framework IOSurface -framework CoreFoundation && codesign -s - -f a690_probe */

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { kGetParam = 0, kGemNew = 1, kGemInfo = 2, kGemClose = 3, kSubmit = 4, kWait = 5, kGemImport = 6 };
enum { kParamGpuId = 1, kParamGmemSize = 2, kParamChipId = 3 };
enum { kMsmBoWc = 0x20000, kMsmBoGpuReadOnly = 0x2 };
static const uint32_t kMagic = 0x600dcafeu;

struct IbRef {
    uint32_t handle, dwords;
    uint64_t offset;
};
struct SubmitBlob {
    uint32_t nib, nbo;
    struct IbRef ib;
    uint32_t bos[1];
};

static uint32_t odd_parity(uint32_t v) {
    v ^= v >> 16;
    v ^= v >> 8;
    v ^= v >> 4;
    return (0x9669u >> (v & 0xfu)) & 1u;
}
static uint32_t pkt7(uint32_t op, uint32_t n) {
    return 0x70000000u | n | odd_parity(n) << 15 | (op & 0x7fu) << 16 | odd_parity(op) << 23;
}

static int fails;
static void report(int ok, const char *what, kern_return_t kr) {
    printf("%s %s", ok ? "PASS" : "FAIL", what);
    if (!ok && kr != KERN_SUCCESS) printf(" (0x%x)", kr);
    printf("\n");
    if (!ok) ++fails;
}

static kern_return_t call(io_connect_t c, uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out,
                          uint32_t nout, const void *sin, size_t sin_size) {
    uint32_t n = nout;
    return IOConnectCallMethod(c, sel, in, nin, sin, sin_size, out, out ? &n : NULL, NULL, NULL);
}

static kern_return_t gem_new(io_connect_t c, uint64_t size, uint64_t flags, uint32_t *handle, uint64_t *iova) {
    const uint64_t in[2] = {size, flags};
    uint64_t out[2] = {0, 0};
    const kern_return_t kr = call(c, kGemNew, in, 2, out, 2, NULL, 0);
    *handle = (uint32_t)out[0];
    *iova = out[1];
    return kr;
}

static volatile uint32_t *map(io_connect_t c, uint32_t handle, mach_vm_size_t *size) {
    mach_vm_address_t addr = 0;
    if (IOConnectMapMemory64(c, handle, mach_task_self(), &addr, size, kIOMapAnywhere) != KERN_SUCCESS) return NULL;
    return (volatile uint32_t *)(uintptr_t)addr;
}

/* IB: write `value` to `iova`; submits it, waits for its fence. */
static void gpu_write(io_connect_t c, volatile uint32_t *w, uint32_t ib, uint32_t target, uint64_t iova, uint32_t value) {
    w[0] = pkt7(0x3d /* CP_MEM_WRITE */, 3);
    w[1] = (uint32_t)iova;
    w[2] = (uint32_t)(iova >> 32);
    w[3] = value;
    __asm__ volatile("dsb sy" ::: "memory"); /* write-combined stores out before the submit */

    struct SubmitBlob b = {1, 1, {ib, 4, 0}, {target}};
    uint64_t fence = 0;
    /* exactly header + IbRef[nib] + u32[nbo]: sizeof b has 4 bytes of tail padding the kernel refuses */
    kern_return_t kr = call(c, kSubmit, NULL, 0, &fence, 1, &b, offsetof(struct SubmitBlob, bos) + sizeof b.bos);
    report(kr == KERN_SUCCESS, "SUBMIT", kr);
    if (kr != KERN_SUCCESS) return;
    const uint64_t in[2] = {fence, 1000000};
    kr = call(c, kWait, in, 2, NULL, 0, NULL, 0);
    report(kr == KERN_SUCCESS, "WAIT fence (1 s)", kr);
}

static IOSurfaceRef make_surface(void) {
    const int side = 256, four = 4;
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &side), e = CFNumberCreate(NULL, kCFNumberIntType, &four);
    const void *k[] = {kIOSurfaceWidth, kIOSurfaceHeight, kIOSurfaceBytesPerElement}, *v[] = {n, n, e};
    CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    IOSurfaceRef s = IOSurfaceCreate(d);
    CFRelease(d);
    CFRelease(n);
    CFRelease(e);
    return s;
}

/* The surface is CPU-cached: its lines leave the cache before the read. */
static void surface_test(io_connect_t c, volatile uint32_t *w, uint32_t ib) {
    IOSurfaceRef s = make_surface();
    report(s != NULL, "IOSurface created", KERN_SUCCESS);
    if (!s) return;
    const uint64_t id = IOSurfaceGetID(s);
    uint64_t out[3] = {0, 0, 0}; /* handle, iova, size */
    const kern_return_t kr = call(c, kGemImport, &id, 1, out, 3, NULL, 0);
    report(kr == KERN_SUCCESS && out[0] && out[1] && out[2] >= 256 * 256 * 4, "GEM_IMPORT surface", kr);
    if (kr == KERN_SUCCESS) {
        volatile uint32_t *px = IOSurfaceGetBaseAddress(s);
        gpu_write(c, w, ib, (uint32_t)out[0], out[1], kMagic);
        sys_dcache_flush((void *)(uintptr_t)px, 64);
        report(px[0] == kMagic, "GPU wrote into the surface", KERN_SUCCESS);
        report(call(c, kGemClose, out, 1, NULL, 0, NULL, 0) == KERN_SUCCESS, "GEM_CLOSE surface", KERN_SUCCESS);
    }
    CFRelease(s);
}

int main(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching("MalumA690Accelerator"));
    report(svc != IO_OBJECT_NULL, "accelerator registered", KERN_SUCCESS);
    if (!svc) return 1;
    io_connect_t c = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &c);
    report(kr == KERN_SUCCESS, "user client opened", kr);
    if (kr != KERN_SUCCESS) return 1;

    uint64_t p = kParamGpuId, v[1] = {0};
    kr = call(c, kGetParam, &p, 1, v, 1, NULL, 0);
    report(kr == KERN_SUCCESS && v[0] == 690, "GET_PARAM gpu id 690", kr);
    p = kParamChipId;
    kr = call(c, kGetParam, &p, 1, v, 1, NULL, 0);
    report(kr == KERN_SUCCESS && v[0] == 0x06090000u, "GET_PARAM chip id 0x06090000", kr);

    uint32_t dst = 0, ib = 0;
    uint64_t dst_iova = 0, ib_iova = 0;
    kr = gem_new(c, 4096, kMsmBoWc, &dst, &dst_iova);
    report(kr == KERN_SUCCESS && dst && dst_iova, "GEM_NEW target", kr);
    kr = gem_new(c, 4096, kMsmBoWc | kMsmBoGpuReadOnly, &ib, &ib_iova);
    report(kr == KERN_SUCCESS && ib && ib_iova, "GEM_NEW IB (GPU read-only)", kr);
    if (fails) return 1;

    mach_vm_size_t dsz = 0, isz = 0;
    volatile uint32_t *d = map(c, dst, &dsz), *w = map(c, ib, &isz);
    report(d && w && dsz >= 4096 && isz >= 4096, "buffers mapped", KERN_SUCCESS);
    if (!d || !w) return 1;
    report(d[0] == 0, "target starts zeroed", KERN_SUCCESS);
    gpu_write(c, w, ib, dst, dst_iova, kMagic);
    report(d[0] == kMagic, "GPU wrote 0x600dcafe through the client's table", KERN_SUCCESS);
    if (d[0] != kMagic) printf("  read 0x%08x\n", d[0]);
    surface_test(c, w, ib);

    IOConnectUnmapMemory64(c, dst, mach_task_self(), (mach_vm_address_t)(uintptr_t)d);
    IOConnectUnmapMemory64(c, ib, mach_task_self(), (mach_vm_address_t)(uintptr_t)w);
    uint64_t h = dst;
    report(call(c, kGemClose, &h, 1, NULL, 0, NULL, 0) == KERN_SUCCESS, "GEM_CLOSE target", KERN_SUCCESS);
    h = ib;
    report(call(c, kGemClose, &h, 1, NULL, 0, NULL, 0) == KERN_SUCCESS, "GEM_CLOSE IB", KERN_SUCCESS);
    IOServiceClose(c);
    IOObjectRelease(svc);
    printf("%s a690_probe\n", fails ? "FAIL" : "PASS");
    return fails ? 1 : 0;
}
