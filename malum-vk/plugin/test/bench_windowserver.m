/* Frames as WindowServer draws them, through a finished bundle on a Mac: the plug-in takes this process for
 * WindowServer, finds no GPU and a made-up 4K display (service.c, inserted by dyld), so it draws and presents on the
 * CPU as on a board without a GPU. Prints the time of each kind of frame, and a hash of the display after every frame:
 * two bundles that draw the same print the same hashes. bench_windowserver.sh runs it.
 *
 * bench_windowserver BUNDLE cached|combined|uncached: how the shared surfaces are mapped */
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurfaceObjC.h>
#import <Metal/Metal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

enum { PORT = 0x1234, W = 1920, H = 1080, ROUNDS = 12 };
extern void made_up_display(uint8_t *memory, uint32_t width, uint32_t height, uint32_t pitch)
    __attribute__((weak));

@interface NSObject (Plugin)
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end

/* SkyLight's names: the plug-in knows these functions by them. The code never runs. */
static NSString *const source =
    @"#include <metal_stdlib>\nusing namespace metal;\n"
     "struct In { float2 p [[attribute(0)]]; float2 t [[attribute(1)]]; };\n"
     "struct Out { float4 p [[position]]; float2 t; };\n"
     "vertex Out SimpleVertex(In in [[stage_in]], constant float4x4 &m [[buffer(1)]]) {\n"
     "    return {m * float4(in.p, 0, 1), in.t}; }\n"
     "fragment half4 SimpleTextureFragment(Out in [[stage_in]], texture2d<half> t [[texture(0)]],\n"
     "    sampler s [[sampler(0)]]) { return t.sample(s, in.t); }\n";

static double seconds(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static id<MTLRenderPipelineState> opaque, over;
static id<MTLSamplerState> sampler;
static int cache;

static IOSurface *surface(int w, int h, int bytes, uint32_t code, NSString *name) {
    IOSurface *s = [[IOSurface alloc] initWithProperties:@{
        IOSurfacePropertyKeyWidth : @(w),
        IOSurfacePropertyKeyHeight : @(h),
        IOSurfacePropertyKeyBytesPerElement : @(bytes),
        IOSurfacePropertyKeyPixelFormat : @(code),
        IOSurfacePropertyKeyCacheMode : @(cache),
        IOSurfacePropertyKeyName : name
    }];
    [s lockWithOptions:0 seed:NULL];
    return s;
}

static id<MTLTexture> texture(IOSurface *s, MTLPixelFormat format, bool target) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                                                 width:(NSUInteger)s.width
                                                                                height:(NSUInteger)s.height
                                                                             mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | (target ? MTLTextureUsageRenderTarget : 0);
    d.storageMode = MTLStorageModeShared;
    return [dev newTextureWithDescriptor:d iosurface:(__bridge IOSurfaceRef)s plane:0];
}

static void paint(IOSurface *s, uint32_t seed, int clear) {
    for (long y = 0; y < s.height; ++y) {
        uint32_t *row = (uint32_t *)((char *)s.baseAddress + y * s.bytesPerRow);
        for (long x = 0; x < s.width; ++x) {
            const uint32_t n = (uint32_t)(x * 2654435761u) ^ (uint32_t)(y * 2654404609u) ^ seed;
            uint32_t c = 0xff000000u | (uint32_t)((x / 97 * 31 + y / 61 * 17) & 255) * 0x010203u;
            if ((n >> 13) % 7 == 0) c ^= (n >> 9) & 0x3f3f3f;
            row[x] = clear ? ((n >> 11) % 3 ? 0 : 0x40101010u) : c;
        }
    }
}

typedef struct {
    float x, y, w, h;
    __unsafe_unretained id<MTLTexture> t;
    float u, v; /* the texel at the corner; one texel a pixel */
    bool blend;
} Quad;

static double frame(id<MTLTexture> target, const Quad *q, int count) {
    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    const double start = seconds();
    id<MTLCommandBuffer> cb = [queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [cb renderCommandEncoderWithDescriptor:pass];
    const float m[16] = {2.0f / W, 0, 0, 0, 0, -2.0f / H, 0, 0, 0, 0, 1, 0, -1, 1, 0, 1};
    [e setVertexBytes:m length:sizeof m atIndex:1];
    [e setFragmentSamplerState:sampler atIndex:0];
    for (int i = 0; i < count; ++i, ++q) {
        const float tw = (float)q->t.width, th = (float)q->t.height;
        const float u0 = q->u / tw, v0 = q->v / th, u1 = (q->u + q->w) / tw, v1 = (q->v + q->h) / th;
        const float x1 = q->x + q->w, y1 = q->y + q->h;
        const float v[6][4] = {{q->x, q->y, u0, v0}, {x1, q->y, u1, v0}, {x1, y1, u1, v1},
                               {x1, y1, u1, v1},     {q->x, y1, u0, v1}, {q->x, q->y, u0, v0}};
        [e setRenderPipelineState:q->blend ? over : opaque];
        [e setVertexBytes:v length:sizeof v atIndex:0];
        [e setFragmentTexture:q->t atIndex:0];
        [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6];
    }
    [e endEncoding];
    [cb commit];
    [cb waitUntilCompleted];
    return (seconds() - start) * 1e3;
}

static id<MTLRenderPipelineState> pipeline(id<MTLLibrary> lib, bool blend) {
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"SimpleVertex"];
    d.fragmentFunction = [lib newFunctionWithName:@"SimpleTextureFragment"];
    MTLVertexDescriptor *v = [MTLVertexDescriptor vertexDescriptor];
    v.attributes[0].format = v.attributes[1].format = MTLVertexFormatFloat2;
    v.attributes[1].offset = 8;
    v.layouts[0].stride = 16;
    d.vertexDescriptor = v;
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    d.colorAttachments[0].blendingEnabled = blend;
    d.colorAttachments[0].sourceRGBBlendFactor = d.colorAttachments[0].sourceAlphaBlendFactor =
        MTLBlendFactorOne;
    d.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    d.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
    NSError *error = nil;
    id<MTLRenderPipelineState> p = [dev newRenderPipelineStateWithDescriptor:d error:&error];
    if (!p) printf("no pipeline: %s\n", error.localizedDescription.UTF8String);
    return p;
}

static uint64_t hash(const uint8_t *p, size_t bytes) {
    uint64_t h = 0xcbf29ce484222325u;
    for (size_t i = 0; i + 8 <= bytes; i += 8) {
        uint64_t word;
        memcpy(&word, p + i, 8);
        h = (h ^ word) * 0x100000001b3u;
        h ^= h >> 29;
    }
    return h;
}

static int by_value(const void *a, const void *b) {
    const double x = *(const double *)a, y = *(const double *)b;
    return x < y ? -1 : x > y;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc < 3 || !made_up_display) return 2;
        cache = !strcmp(argv[2], "uncached")   ? 0x100
                : !strcmp(argv[2], "combined") ? 0x400
                                               : 0; /* IOTypes.h */
        uint8_t *shown = NULL;
        const uint32_t pitch = 4 * 2 * W;
        if (posix_memalign((void **)&shown, 16384, (size_t)pitch * 2 * H)) return 1;
        memset(shown, 0, (size_t)pitch * 2 * H);
        made_up_display(shown, 2 * W, 2 * H, pitch);
        setprogname("WindowServer");
        NSBundle *bundle = [NSBundle bundleWithPath:@(argv[1])];
        if (![bundle load]) return printf("%s does not load\n", argv[1]), 1;
        dev = (id<MTLDevice>)[[bundle.principalClass alloc] initWithAcceleratorPort:PORT];
        NSError *error = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:source options:nil error:&error];
        queue = [dev newCommandQueue];
        if (!lib || !queue)
            return printf("no device or library: %s\n", error.localizedDescription.UTF8String), 1;
        opaque = pipeline(lib, false), over = pipeline(lib, true);
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
        sampler = [dev newSamplerStateWithDescriptor:sd];
        if (!opaque || !over || !sampler) return 1;

        IOSurface *buffers[3];
        id<MTLTexture> screens[3];
        for (int i = 0; i < 3; ++i) {
            buffers[i] = surface(W, H, 4, 'BGRA', @"CA Framebuffer");
            /* not memset(): it faults in uncached memory */
            for (long k = 0; k < buffers[i].allocationSize / 4; ++k)
                ((volatile uint32_t *)buffers[i].baseAddress)[k] = 0;
            screens[i] = texture(buffers[i], MTLPixelFormatBGRA8Unorm, true);
        }
        IOSurface *rgba = surface(W, H, 4, 'RGBA', @"window"),
                  *bgra = surface(1000, 700, 4, 'BGRA', @"window");
        IOSurface *clear = surface(1100, 800, 4, 'BGRA', @"window");
        id<MTLTexture> picture = texture(rgba, MTLPixelFormatRGBA8Unorm, false);
        id<MTLTexture> window = texture(bgra, MTLPixelFormatBGRA8Unorm, false);
        id<MTLTexture> shadow = texture(clear, MTLPixelFormatBGRA8Unorm, false);
        if (!screens[0] || !picture || !window || !shadow) return printf("no texture\n"), 1;
        paint(rgba, 1, 0), paint(bgra, 2, 0), paint(clear, 3, 1);

        static const char *const names[] = {"RGBA picture over the whole screen",
                                            "picture, window with a shadow", "a line in the window"};
        int number = 0;
        for (int kind = 0; kind < 3; ++kind) {
            double t[ROUNDS];
            for (int round = 0; round < ROUNDS; ++round) {
                /* new contents, the same for every bundle */
                uint32_t *row = (uint32_t *)((char *)bgra.baseAddress + 340 * bgra.bytesPerRow);
                for (int k = 0; k < 16; ++k, row = (uint32_t *)((char *)row + bgra.bytesPerRow))
                    for (int x = 100; x < 300; ++x)
                        row[x] = 0xff000000u | (uint32_t)(x * (k + 1) * (round + kind + 2));
                const float at = kind == 1 ? 400 + 4 * (float)round : 444;
                const Quad q[3] = {{0, 0, W, H, picture, 0, 0, false},
                                   {at - 50, 100, 1100, 800, shadow, 0, 0, true},
                                   {at, 150, 1000, 700, window, 0, 0, false}};
                const Quad line = {544, 490, 200, 16, window, 100, 340, false};
                /* each of the three buffers has to get the same change */
                double sum = 0;
                for (int i = 0; i < 3; ++i, ++number) {
                    sum += kind == 2 ? frame(screens[number % 3], &line, 1)
                                     : frame(screens[number % 3], q, kind ? 3 : 1);
                    printf("hash %d %016llx\n", number,
                           (unsigned long long)hash(shown, (size_t)pitch * 2 * H));
                }
                t[round] = sum / 3;
            }
            qsort(t, ROUNDS, sizeof *t, by_value);
            printf("time %-40s %8.2f ms a frame\n", names[kind], t[ROUNDS / 2]);
        }
        uint32_t seen = 0;
        for (size_t i = 0; i < (size_t)pitch / 4 * 2 * H; i += 4099)
            seen |= ((uint32_t *)shown)[i];
        if (!(seen & 0xffffff)) return printf("the display stayed black\n"), 1;
    }
    return 0;
}
