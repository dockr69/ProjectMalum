/* The whole Metal plug-in on the Vulkan back end (Lavapipe), driven through Metal's own API: every test runs on this
 * Mac's GPU and on the plug-in, and both must leave the same bytes.
 * plugin_test SHADERS.metal [NAME...]. MALUM_TEST_RUNS_ONLY=1: for a GPU that executes nothing (the fake A690): what is
 * drawn is not compared, but everything has to be accepted and to end. MALUM_TEST_BUNDLE: the plug-in from this bundle,
 * with service.c inserted by dyld; there is no A690 then, and it has to get by without. The kernel service is made up (service.c). */
#import <IOSurface/IOSurfaceObjC.h>
#import <Metal/Metal.h>
#include <stdio.h>

extern unsigned refused_requests(void) __attribute__((weak)); /* service.c */
enum { PORT = 0x1234 };
/* tests/turnip_fake_backend.cpp: the surface its kernel driver knows */
extern void malum_fake_surface(uint64_t bytes) __attribute__((weak));
extern void malum_fake_surface_id(uint32_t id) __attribute__((weak));

@interface NSObject (Plugin)
- (NSString *)vendorName;
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end

/* --- the tests ----------------------------------------------------------- */
static id<MTLDevice> dev;
static id<MTLLibrary> lib;
static id<MTLCommandQueue> queue;
static NSMutableData *left; /* what a test leaves behind */
static NSString *problem;

static bool need(id x, NSString *what, NSError *e) {
    if (!x && !problem)
        problem = [NSString stringWithFormat:@"no %@: %@", what, e.localizedDescription ?: @"-"];
    return x != nil;
}
static void run(id<MTLCommandBuffer> cb) {
    __block bool called = false;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [cb addCompletedHandler:^(id<MTLCommandBuffer> b) {
      called = b.status == MTLCommandBufferStatusCompleted;
      dispatch_semaphore_signal(done);
    }];
    [cb commit];
    [cb waitUntilCompleted];
    dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC));
    if ((!called || cb.error) && !problem)
        problem =
            [NSString stringWithFormat:@"command buffer: status %lu, %@", (unsigned long)cb.status, cb.error];
}
static void keep(const void *p, size_t n) {
    [left appendBytes:p length:n];
}
static id<MTLBuffer> buffer(size_t n, uint8_t first) {
    id<MTLBuffer> b = [dev newBufferWithLength:n options:MTLResourceStorageModeShared];
    if (need(b, @"buffer", nil))
        for (size_t i = 0; i < n; i++)
            ((uint8_t *)b.contents)[i] = (uint8_t)(first + i * 7);
    return b;
}
static id<MTLTexture> texture(MTLPixelFormat f, NSUInteger w, NSUInteger h, bool mips, MTLStorageMode mode) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f
                                                                                 width:w
                                                                                height:h
                                                                             mipmapped:mips];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget |
              (f == MTLPixelFormatDepth32Float_Stencil8 ? 0 : MTLTextureUsageShaderWrite);
    d.storageMode = mode;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    need(t, @"texture", nil);
    return t;
}
static void keep_texture(id<MTLTexture> t, NSUInteger level) {
    const NSUInteger w = MAX(t.width >> level, 1), h = MAX(t.height >> level, 1);
    NSMutableData *d = [NSMutableData dataWithLength:w * h * 4];
    [t getBytes:d.mutableBytes bytesPerRow:w * 4 fromRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:level];
    [left appendData:d];
}
static id<MTLTexture> checkers(bool mips) {
    id<MTLTexture> t = texture(MTLPixelFormatBGRA8Unorm, 64, 64, mips, MTLStorageModeShared);
    uint32_t px[64 * 64];
    for (unsigned i = 0; i < 64 * 64; i++)
        px[i] = 0xff000000u | (i % 64 / 8 + i / 64 / 8) % 2 * 0xffffff | (i % 64) << 2;
    [t replaceRegion:MTLRegionMake2D(0, 0, 64, 64) mipmapLevel:0 withBytes:px bytesPerRow:256];
    return t;
}

static void compute(void) {
    NSError *e = nil;
    id<MTLComputePipelineState> p =
        [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"saxpy"] error:&e];
    id<MTLBuffer> x = [dev newBufferWithLength:4096 options:0], y = [dev newBufferWithLength:4096 options:0];
    if (!need(p, @"pipeline", e) || !need(x, @"buffer", nil) || !need(y, @"buffer", nil)) return;
    for (int i = 0; i < 1024; i++)
        ((float *)x.contents)[i] = i, ((float *)y.contents)[i] = 1000 - i;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
    const float a = 2.5f;
    [c setComputePipelineState:p];
    [c setBuffer:y offset:256 atIndex:0];
    [c setBuffer:x offset:512 atIndex:1];
    [c setBytes:&a length:4 atIndex:2];
    [c dispatchThreads:MTLSizeMake(700, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)];
    [c dispatchThreads:MTLSizeMake(100, 1, 1) threadsPerThreadgroup:MTLSizeMake(10, 1, 1)];
    [c endEncoding];
    run(cb);
    keep(y.contents, 4096);
}
static void heap(void) {
    MTLHeapDescriptor *d = [MTLHeapDescriptor new];
    d.size = 65536;
    d.storageMode = MTLStorageModeShared;
    id<MTLHeap> h = [dev newHeapWithDescriptor:d];
    if (!need(h, @"heap", nil)) return;
    id<MTLBuffer> a = [h newBufferWithLength:5000 options:0], b = [h newBufferWithLength:5000 options:0];
    if (!need(a, @"heap buffer", nil) || !need(b, @"heap buffer", nil)) return;
    memset(a.contents, 0, 5000);
    for (int i = 0; i < 5000; i++)
        ((uint8_t *)b.contents)[i] = (uint8_t)(i * 3);
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLBlitCommandEncoder> c = [cb blitCommandEncoder];
    [c copyFromBuffer:b sourceOffset:4 toBuffer:a destinationOffset:100 size:4000];
    [c endEncoding];
    run(cb);
    keep(a.contents, 5000);
}
static void blits(void) {
    id<MTLBuffer> a = buffer(64 * 64 * 4, 1), b = buffer(64 * 64 * 4, 9);
    id<MTLTexture> t = texture(MTLPixelFormatRGBA8Unorm, 64, 64, false, MTLStorageModeShared);
    id<MTLTexture> u = texture(MTLPixelFormatRGBA8Unorm, 64, 64, false, MTLStorageModePrivate);
    if (problem) return;
    memset(b.contents, 0, b.length);
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLBlitCommandEncoder> c = [cb blitCommandEncoder];
    const MTLSize all = MTLSizeMake(64, 64, 1);
    const MTLOrigin zero = MTLOriginMake(0, 0, 0);
    [c copyFromBuffer:a
               sourceOffset:0
          sourceBytesPerRow:256
        sourceBytesPerImage:0
                 sourceSize:all
                  toTexture:t
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:zero];
    [c copyFromTexture:t
              sourceSlice:0
              sourceLevel:0
             sourceOrigin:zero
               sourceSize:all
                toTexture:u
         destinationSlice:0
         destinationLevel:0
        destinationOrigin:zero];
    [c copyFromTexture:t
              sourceSlice:0
              sourceLevel:0
             sourceOrigin:MTLOriginMake(3, 5, 0)
               sourceSize:MTLSizeMake(20, 11, 1)
                toTexture:u
         destinationSlice:0
         destinationLevel:0
        destinationOrigin:MTLOriginMake(30, 40, 0)];
    [c copyFromTexture:u
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:zero
                      sourceSize:all
                        toBuffer:b
               destinationOffset:0
          destinationBytesPerRow:256
        destinationBytesPerImage:0];
    [c fillBuffer:b range:NSMakeRange(12, 100) value:0xab];
    [c endEncoding];
    run(cb);
    keep(b.contents, b.length);
    keep_texture(t, 0);
}
static void mipmaps(void) {
    id<MTLTexture> t = checkers(true);
    if (problem) return;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLBlitCommandEncoder> c = [cb blitCommandEncoder];
    [c generateMipmapsForTexture:t];
    [c endEncoding];
    run(cb);
    for (NSUInteger l = 0; l < t.mipmapLevelCount; l++)
        keep_texture(t, l);
}
static void depth_stencil_copies(void) {
    id<MTLTexture> t = texture(MTLPixelFormatDepth32Float_Stencil8, 40, 24, false, MTLStorageModePrivate);
    id<MTLBuffer> z = [dev newBufferWithLength:48 * 4 * 24 options:0], s = buffer(48 * 24, 3),
                  back = buffer(48 * 5 * 24, 0);
    if (problem) return;
    for (int i = 0; i < 48 * 24; i++)
        ((float *)z.contents)[i] = i / 2000.f;
    memset(back.contents, 0, back.length);
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLBlitCommandEncoder> c = [cb blitCommandEncoder];
    const MTLSize all = MTLSizeMake(40, 24, 1);
    const MTLOrigin zero = MTLOriginMake(0, 0, 0);
    [c copyFromBuffer:z
               sourceOffset:0
          sourceBytesPerRow:192
        sourceBytesPerImage:0
                 sourceSize:all
                  toTexture:t
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:zero
                    options:MTLBlitOptionDepthFromDepthStencil];
    [c copyFromBuffer:s
               sourceOffset:0
          sourceBytesPerRow:48
        sourceBytesPerImage:0
                 sourceSize:all
                  toTexture:t
           destinationSlice:0
           destinationLevel:0
          destinationOrigin:zero
                    options:MTLBlitOptionStencilFromDepthStencil];
    [c copyFromTexture:t
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:zero
                      sourceSize:all
                        toBuffer:back
               destinationOffset:0
          destinationBytesPerRow:192
        destinationBytesPerImage:0
                         options:MTLBlitOptionDepthFromDepthStencil];
    [c copyFromTexture:t
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:zero
                      sourceSize:all
                        toBuffer:back
               destinationOffset:192 * 24
          destinationBytesPerRow:48
        destinationBytesPerImage:0
                         options:MTLBlitOptionStencilFromDepthStencil];
    [c endEncoding];
    run(cb);
    keep(back.contents, back.length);
}
static void texture_kernel(void) {
    NSError *e = nil;
    id<MTLComputePipelineState> p =
        [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"paint"] error:&e];
    id<MTLTexture> in = checkers(false),
                   out = texture(MTLPixelFormatRGBA8Unorm, 64, 64, false, MTLStorageModeShared);
    if (!need(p, @"pipeline", e) || problem) return;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
    [c setComputePipelineState:p];
    [c setTexture:out atIndex:0];
    [c setTexture:in atIndex:1];
    [c dispatchThreadgroups:MTLSizeMake(8, 8, 1) threadsPerThreadgroup:MTLSizeMake(8, 8, 1)];
    [c endEncoding];
    run(cb);
    keep_texture(out, 0);
}
/* two quads with 't', the second behind the first and blended, into 'target', whose format is 'cf' */
static void draw_with(id<MTLTexture> t, id<MTLTexture> target, MTLPixelFormat cf, bool stencil) {
    NSError *e = nil;
    const MTLPixelFormat zf = stencil ? MTLPixelFormatDepth32Float_Stencil8 : MTLPixelFormatDepth32Float;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"quad_vertex"];
    d.fragmentFunction = [lib newFunctionWithName:@"quad_fragment"];
    d.colorAttachments[0].pixelFormat = cf;
    d.colorAttachments[0].blendingEnabled = YES;
    d.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
    d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    d.depthAttachmentPixelFormat = zf;
    if (stencil) d.stencilAttachmentPixelFormat = zf;
    MTLVertexDescriptor *v = [MTLVertexDescriptor vertexDescriptor];
    v.attributes[0].format = MTLVertexFormatFloat4;
    v.attributes[1].format = MTLVertexFormatFloat2;
    v.attributes[1].offset = 16;
    v.layouts[0].stride = 24;
    d.vertexDescriptor = v;
    id<MTLRenderPipelineState> p = [dev newRenderPipelineStateWithDescriptor:d error:&e];
    MTLDepthStencilDescriptor *zd = [MTLDepthStencilDescriptor new];
    zd.depthCompareFunction = MTLCompareFunctionLess;
    zd.depthWriteEnabled = YES;
    id<MTLDepthStencilState> zs = [dev newDepthStencilStateWithDescriptor:zd];
    MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
    sd.sAddressMode = MTLSamplerAddressModeRepeat;
    id<MTLSamplerState> s = [dev newSamplerStateWithDescriptor:sd];
    id<MTLTexture> z = texture(zf, target.width, target.height, false, MTLStorageModePrivate);
    if (!need(p, @"pipeline", e) || !need(zs, @"depth state", nil) || !need(s, @"sampler", nil) || problem)
        return;
    static const float corners[] = {-0.5, -0.5, 0.25, 1, 0, 0, 0.5, -0.5, 0.25, 1, 1, 0,
                                    -0.5, 0.5,  0.25, 1, 0, 1, 0.5, 0.5,  0.25, 1, 1, 1};
    static const uint16_t order[] = {0, 1, 2, 2, 1, 3};
    id<MTLBuffer> vb = [dev newBufferWithBytes:corners length:sizeof corners options:0];
    id<MTLBuffer> ib = [dev newBufferWithBytes:order length:sizeof order options:0];
    MTLRenderPassDescriptor *r = [MTLRenderPassDescriptor renderPassDescriptor];
    r.colorAttachments[0].texture = target;
    r.colorAttachments[0].loadAction = MTLLoadActionClear;
    r.colorAttachments[0].clearColor = MTLClearColorMake(0.2, 0.4, 0.6, 1);
    r.colorAttachments[0].storeAction = MTLStoreActionStore;
    r.depthAttachment.texture = z;
    r.depthAttachment.clearDepth = 1;
    r.depthAttachment.loadAction = MTLLoadActionClear;
    if (stencil) r.stencilAttachment.texture = z;
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLRenderCommandEncoder> c = [cb renderCommandEncoderWithDescriptor:r];
    [c setRenderPipelineState:p];
    [c setDepthStencilState:zs];
    [c setVertexBuffer:vb offset:0 atIndex:0];
    [c setFragmentTexture:t atIndex:0];
    [c setFragmentSamplerState:s atIndex:0];
    static const float move[2][4] = {{1, 1, 0, 0}, {1, 1, 0.25, 0.25}},
                       tint[2][4] = {{1, 1, 1, 1}, {1, 0, 0, 0.5}};
    [c setVertexBytes:move[0] length:16 atIndex:1];
    [c setFragmentBytes:tint[0] length:16 atIndex:0];
    [c drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [c setVertexBytes:move[1] length:16 atIndex:1];
    [c setFragmentBytes:tint[1] length:16 atIndex:0];
    [c drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                  indexCount:6
                   indexType:MTLIndexTypeUInt16
                 indexBuffer:ib
           indexBufferOffset:0];
    [c endEncoding];
    run(cb);
}
static void draw(id<MTLTexture> target, bool stencil) {
    draw_with(checkers(false), target, target.pixelFormat, stencil);
}
/* What Core Animation keeps flattened layers in: a two-plane format, without a surface */
static void two_planes(void) {
    const MTLPixelFormat f = (MTLPixelFormat)550;
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f
                                                                                 width:128
                                                                                height:128
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
    d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> kept = [dev newTextureWithDescriptor:d],
                   t = texture(MTLPixelFormatBGRA8Unorm, 128, 128, false, MTLStorageModeShared);
    if (!need(kept, @"two-plane texture", nil) || problem) return;
    draw_with(checkers(false), kept, f, false);
    if (!problem) draw_with(kept, t, t.pixelFormat, false);
    if (!problem) keep_texture(t, 0);
}
static void render(void) {
    id<MTLTexture> t = texture(MTLPixelFormatBGRA8Unorm, 128, 128, false, MTLStorageModeShared);
    if (t) draw(t, false);
    if (!problem) keep_texture(t, 0);
}
static void render_stencil(void) {
    id<MTLTexture> t = texture(MTLPixelFormatRGBA8Unorm, 128, 128, false, MTLStorageModePrivate);
    if (t) draw(t, true);
    if (problem) return;
    id<MTLBuffer> b = [dev newBufferWithLength:128 * 128 * 4 options:0];
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLBlitCommandEncoder> c = [cb blitCommandEncoder];
    [c copyFromTexture:t
                     sourceSlice:0
                     sourceLevel:0
                    sourceOrigin:MTLOriginMake(0, 0, 0)
                      sourceSize:MTLSizeMake(128, 128, 1)
                        toBuffer:b
               destinationOffset:0
          destinationBytesPerRow:512
        destinationBytesPerImage:0];
    [c endEncoding];
    run(cb);
    keep(b.contents, b.length);
}
static void surface(void) {
    IOSurface *s = [[IOSurface alloc] initWithProperties:@{
        IOSurfacePropertyKeyWidth : @128,
        IOSurfacePropertyKeyHeight : @128,
        IOSurfacePropertyKeyBytesPerElement : @4,
        IOSurfacePropertyKeyPixelFormat : @((uint32_t)'BGRA'),
    }];
    if (malum_fake_surface) {
        malum_fake_surface(s.allocationSize);
        malum_fake_surface_id(s.surfaceID);
    }
    MTLTextureDescriptor *d =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:128
                                                          height:128
                                                       mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d iosurface:(__bridge IOSurfaceRef)s plane:0];
    if (!need(t, @"surface texture", nil)) return;
    draw(t, false);
    [s lockWithOptions:kIOSurfaceLockReadOnly seed:NULL];
    for (int y = 0; y < 128; y++)
        keep((uint8_t *)s.baseAddress + y * s.bytesPerRow, 512);
    [s unlockWithOptions:kIOSurfaceLockReadOnly seed:NULL];
}

/* Without a GPU: memory works, a copy and a pipeline are refused with a reason */
static void without(void) {
    const bool mac = [[(id)dev vendorName] hasPrefix:@"Apple"];
    id<MTLBuffer> a = buffer(4096, 5), b = buffer(4096, 0);
    id<MTLTexture> t = checkers(false);
    if (problem) return;
    keep(a.contents, 4096);
    keep_texture(t, 0);
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLBlitCommandEncoder> c = [cb blitCommandEncoder];
    [c copyFromBuffer:a sourceOffset:16 toBuffer:b destinationOffset:0 size:4000];
    [c endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    if (!mac && (cb.status != MTLCommandBufferStatusError || !cb.error)) problem = @"a copy, or no error";
    /* WindowServer gets a pipeline that does not run: it does not start without */
    if (![dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"saxpy"] error:NULL])
        problem = @"no pipeline";
}

static const struct {
    const char *name;
    void (*run)(void);
    int apart; /* how far a byte may be off: the rounding of colours */
} tests[] = {{"compute", compute, 0},
             {"heap", heap, 0},
             {"blits", blits, 0},
             {"mipmaps", mipmaps, 1},
             {"depth_stencil_copies", depth_stencil_copies, 0},
             {"texture_kernel", texture_kernel, 1},
             {"render", render, 1},
             {"render_stencil", render_stencil, 1},
             {"surface", surface, 1},
             {"two_planes", two_planes, 2},
             {"without", without, 0}};

static NSData *result(id<MTLDevice> d, NSString *source, unsigned i) {
    left = [NSMutableData data];
    problem = nil;
    dev = d;
    NSError *e = nil;
    lib = [dev newLibraryWithSource:source options:nil error:&e];
    queue = [dev newCommandQueue];
    if (need(lib, @"library", e) && need(queue, @"queue", nil)) @autoreleasepool {
            tests[i].run();
        }
    return left;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 2) return 2;
        NSString *source = [NSString stringWithContentsOfFile:@(argv[1])
                                                     encoding:NSUTF8StringEncoding
                                                        error:NULL];
        id<MTLDevice> mac = MTLCreateSystemDefaultDevice();
        const char *bundle = getenv("MALUM_TEST_BUNDLE");
        if (bundle && ![[NSBundle bundleWithPath:@(bundle)] load])
            return printf("%s does not load\n", bundle), 1;
        const bool compare = !getenv("MALUM_TEST_RUNS_ONLY");
        Class device = NSClassFromString(@"MalumV3DMTLDevice");
        if (argc > 2 && !strcmp(argv[2], "without")) {
            /* an application draws on the CPU itself when it gets no device; WindowServer needs one */
            if ([[device alloc] initWithAcceleratorPort:PORT]) {
                printf("FAIL an application gets a device without a GPU\n");
                return 1;
            }
            setprogname("WindowServer");
        }
        id<MTLDevice> plugin = [[device alloc] initWithAcceleratorPort:PORT];
        if (!mac || !plugin) return printf("no device: %d %d\n", !!mac, !!plugin), 1;
        printf("%s and %s\n", mac.name.UTF8String, plugin.name.UTF8String);
        unsigned bad = 0;
        for (unsigned i = 0; i < sizeof tests / sizeof *tests; i++) {
            bool wanted = argc == 2 && tests[i].run != without;
            for (int a = 2; a < argc; a++)
                wanted |= !strcmp(argv[a], tests[i].name);
            if (!wanted) continue;
            NSData *want = result(mac, source, i);
            if (problem) return printf("%s on this Mac: %s\n", tests[i].name, problem.UTF8String), 1;
            NSData *got = result(plugin, source, i);
            const uint8_t *a = want.bytes, *b = got.bytes;
            size_t off = 0, first = 0;
            for (size_t k = 0; want.length == got.length && k < want.length; k++)
                if (compare && abs(a[k] - b[k]) > tests[i].apart && !off++) first = k;
            const bool ok = !problem && want.length && want.length == got.length && !off;
            printf("%s %s", ok ? "ok  " : "FAIL", tests[i].name);
            if (problem) printf(": %s", problem.UTF8String);
            if (off)
                printf(": %zu of %zu bytes differ, the first at %zu: %02x, not %02x", off, want.length, first,
                       b[first], a[first]);
            printf("\n");
            bad += !ok;
        }
        printf("%u failed", bad);
        if (refused_requests) printf("; %u requests refused by the display service", refused_requests());
        printf("\n");
        fflush(stdout);
        _exit(bad != 0); /* the plug-in's device is not made to be torn down */
    }
}
