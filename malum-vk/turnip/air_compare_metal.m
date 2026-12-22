/* The reference side of air_compare: the function itself, run by Apple's compiler on this Mac's GPU. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "air_compare.h"
static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static id<MTLLibrary> lib;

bool cmp_metal_open(const char *path) {
    dev = MTLCreateSystemDefaultDevice();
    queue = [dev newCommandQueue];
    NSError *e = nil;
    lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
    if (!lib) fprintf(stderr, "%s: %s\n", path, e.localizedDescription.UTF8String);
    return lib != nil;
}
static bool fail(struct cmp_case *c, NSString *why) {
    snprintf(c->why, sizeof c->why, "%s",
             [why stringByReplacingOccurrencesOfString:@"\n" withString:@" "].UTF8String);
    return false;
}
/* A scalar type and its width from a MTLDataType; false for what is no scalar, vector or matrix */
static bool shape(MTLDataType t, char *kind, unsigned *size, unsigned *n, unsigned *cols) {
    static const struct {
        MTLDataType first;
        char kind;
        uint8_t size;
    } k[] = {{MTLDataTypeFloat, 'f', 4}, {MTLDataTypeHalf, 'h', 2},  {MTLDataTypeInt, 'i', 4},
             {MTLDataTypeUInt, 'i', 4},  {MTLDataTypeShort, 'i', 2}, {MTLDataTypeUShort, 'i', 2},
             {MTLDataTypeChar, 'i', 1},  {MTLDataTypeUChar, 'i', 1}, {MTLDataTypeBool, 'b', 1}};
    *cols = 1;
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++)
        if (t >= k[i].first && t < k[i].first + 4) {
            *kind = k[i].kind, *size = k[i].size, *n = (unsigned)(t - k[i].first) + 1;
            return true;
        }
    const bool f = t >= MTLDataTypeFloat2x2 && t <= MTLDataTypeFloat4x4;
    if (!f && !(t >= MTLDataTypeHalf2x2 && t <= MTLDataTypeHalf4x4)) return false;
    const unsigned m = (unsigned)(t - (f ? MTLDataTypeFloat2x2 : MTLDataTypeHalf2x2));
    *kind = f ? 'f' : 'h', *size = f ? 4 : 2, *cols = m / 3 + 2, *n = m % 3 + 2;
    return true;
}
static void put(uint8_t *p, char kind, unsigned size, unsigned seed, uint32_t ints) {
    const float f =
        0.1373f + 0.0611f * (float)(seed * 7 % 13); /* no multiple of a texel, where rounding decides */
    if (kind == 'f')
        memcpy(p, &f, 4);
    else if (kind == 'h') {
        const __fp16 h = f;
        memcpy(p, &h, 2);
    } else {
        const uint32_t v = ints ? (kind == 'b' ? seed + ints & 1 : (seed + ints) % 3) : 0;
        memcpy(p, &v, size);
    }
}
static unsigned seed;
static void fill(uint8_t *base, size_t off, MTLDataType t, MTLStructType *s, MTLArrayType *a) {
    if (off >= CMP_BUF - 64) return;
    if (t == MTLDataTypeStruct) {
        for (MTLStructMember *m in s.members)
            fill(base, off + m.offset, m.dataType, m.structType, m.arrayType);
    } else if (t == MTLDataTypeArray) {
        for (NSUInteger i = 0; i < a.arrayLength; i++)
            fill(base, off + i * a.stride, a.elementType, a.elementStructType, a.elementArrayType);
    } else {
        char kind;
        unsigned size, n, cols;
        if (!shape(t, &kind, &size, &n, &cols)) return;
        for (unsigned c = 0; c < cols; c++)
            for (unsigned i = 0; i < n; i++)
                put(base + off + (c * (n == 3 ? 4 : n) + i) * size, kind, size, ++seed, 1);
    }
}
/* "generated(3texDv2_f)" as a member of a Metal struct: type and name */
static bool member(const char *v, char *type, char *name, unsigned *n) {
    unsigned len;
    int used;
    if (sscanf(v, "generated(%u%n", &len, &used) != 1 || len > 63) return false;
    memcpy(name, v + used, len);
    name[len] = 0;
    const char *t = v + used + len;
    *n = 1;
    if (t[0] == 'D' && t[1] == 'v') *n = (unsigned)(t[2] - '0'), t += 4;
    const char *s = !strcmp(t, "f)") ? "float" : !strcmp(t, "DF16_)") || !strcmp(t, "Dh)") ? "half" : NULL;
    if (!s) return false;
    snprintf(type, 16, *n > 1 ? "%s%u" : "%s", s, *n);
    return true;
}
static id<MTLFunction> vertex_function(struct cmp_case *c) {
    NSMutableString *decl = [NSMutableString string], *body = [NSMutableString string];
    for (unsigned i = 0; i < c->varyings; i++) {
        char type[16], name[64];
        unsigned n;
        if (!member(c->varying[i], type, name, &n)) {
            fail(c, [NSString stringWithFormat:@"varying %s", c->varying[i]]);
            return nil;
        }
        [decl appendFormat:@"%s %s;", type, name];
        for (unsigned k = 0; k < n; k++) {
            float b, du, dv;
            cmp_varying(i, k, &b, &du, &dv);
            [body appendFormat:@"o.%s%s=%.9g+%.9g*p.x+%.9g*p.y;", name,
                               n > 1 ? (const char *[]){".x", ".y", ".z", ".w"}[k] : "", b, du, dv];
        }
    }
    NSString *src = [NSString
        stringWithFormat:
            @"#include <metal_stdlib>\nusing namespace metal; struct O{float4 position_[[position]];%@};"
             "vertex O v(uint i[[vertex_id]]){float2 p=float2(i==1?2:0,i==2?2:0);O o;"
             "o.position_=float4(2*p.x-1,1-2*p.y,0.5,1);%@return o;}",
            decl, body];
    NSError *e = nil;
    id<MTLLibrary> l = [dev newLibraryWithSource:src options:nil error:&e];
    if (!l) fail(c, e.localizedDescription);
    return [l newFunctionWithName:@"v"];
}
static id<MTLTexture> texture(unsigned slot, unsigned dim) {
    MTLTextureDescriptor *d =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                           width:CMP_TEX
                                                          height:CMP_TEX
                                                       mipmapped:NO];
    unsigned layers = 1, depth = 1;
    unsigned rows = CMP_TEX;
    if (dim == 1) d.textureType = MTLTextureType1D, d.height = rows = 1;
    if (dim == 4) d.textureType = MTLTextureType2DArray, d.arrayLength = layers = 4;
    if (dim == 5) d.textureType = MTLTextureType3D, d.depth = depth = CMP_TEX;
    if (dim == 3) d.textureType = MTLTextureTypeCube, layers = 6;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    __fp16 px[CMP_TEX][CMP_TEX][4];
    for (unsigned z = 0; z < layers * depth; z++) {
        for (unsigned y = 0; y < CMP_TEX; y++)
            for (unsigned x = 0; x < CMP_TEX; x++)
                for (unsigned k = 0; k < 4; k++)
                    px[y][x][k] = cmp_texel(slot, x, y, z, k);
        [t replaceRegion:MTLRegionMake3D(0, 0, depth > 1 ? z : 0, CMP_TEX, rows, 1)
              mipmapLevel:0
                    slice:depth > 1 ? 0 : z
                withBytes:px
              bytesPerRow:sizeof px[0]
            bytesPerImage:sizeof px];
    }
    return t;
}
static MTLFunctionConstantValues *constants(struct cmp_case *c) {
    MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
    id<MTLFunction> plain = [lib newFunctionWithName:@(c->name)];
    if (!plain) return fail(c, @"not in the library"), nil;
    for (MTLFunctionConstant *k in plain.functionConstantsDictionary.allValues) {
        char kind;
        unsigned size, n, cols;
        if (k.index >= 128 || !shape(k.type, &kind, &size, &n, &cols)) return fail(c, @"constant type"), nil;
        memset(c->constant[k.index], 0, 16);
        for (unsigned i = 0; c->value && i < n; i++)
            put(c->constant[k.index] + i * size, kind, size, (unsigned)k.index * 5 + i + c->value * 3,
                c->value);
        c->constant_size[k.index] = (uint8_t)(n * size);
        [cv setConstantValue:c->constant[k.index] type:k.type atIndex:k.index];
    }
    return cv;
}
bool cmp_metal_constants(struct cmp_case *c) {
    @autoreleasepool {
        return constants(c) != nil;
    }
}
bool cmp_metal(struct cmp_case *c, float *out) {
    @autoreleasepool {
        NSError *e = nil;
        MTLFunctionConstantValues *cv = constants(c);
        id<MTLFunction> fs = [lib newFunctionWithName:@(c->name) constantValues:cv error:&e],
                        vs = vertex_function(c);
        if (!fs) return fail(c, e.localizedDescription);
        if (!vs) return false;
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = vs;
        pd.fragmentFunction = fs;
        MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor new];
        id<MTLTexture> rt[CMP_TARGETS];
        MTLTextureDescriptor *td =
            [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                               width:CMP_SIZE
                                                              height:CMP_SIZE
                                                           mipmapped:NO];
        td.usage = MTLTextureUsageRenderTarget;
        static float px[CMP_SIZE * CMP_SIZE * 4];
        for (unsigned i = 0; i < CMP_TARGETS; i++) {
            const unsigned nc = target_components(c, i);
            td.pixelFormat = nc == 1   ? MTLPixelFormatR32Float
                             : nc == 2 ? MTLPixelFormatRG32Float
                                       : MTLPixelFormatRGBA32Float;
            rt[i] = [dev newTextureWithDescriptor:td];
            for (unsigned y = 0; y < CMP_SIZE; y++)
                for (unsigned x = 0; x < CMP_SIZE; x++)
                    for (unsigned k = 0; k < nc; k++)
                        px[(y * CMP_SIZE + x) * nc + k] = cmp_target(i, x, y, k);
            [rt[i] replaceRegion:MTLRegionMake2D(0, 0, CMP_SIZE, CMP_SIZE)
                     mipmapLevel:0
                       withBytes:px
                     bytesPerRow:CMP_SIZE * nc * 4];
            pd.colorAttachments[i].pixelFormat = td.pixelFormat;
            rp.colorAttachments[i].texture = rt[i];
            rp.colorAttachments[i].loadAction = MTLLoadActionLoad;
            rp.colorAttachments[i].storeAction = MTLStoreActionStore;
        }
        MTLRenderPipelineReflection *r = nil;
        id<MTLRenderPipelineState> ps =
            [dev newRenderPipelineStateWithDescriptor:pd
                                              options:MTLPipelineOptionBindingInfo |
                                                      MTLPipelineOptionBufferTypeInfo
                                           reflection:&r
                                                error:&e];
        if (!ps) return fail(c, e.localizedDescription);
        seed = 0;
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
        [en setRenderPipelineState:ps];
        for (id<MTLBinding> b in r.fragmentBindings) {
            if (b.type != MTLBindingTypeBuffer || b.index >= CMP_SLOTS) continue;
            id<MTLBufferBinding> bb = (id<MTLBufferBinding>)b;
            fill(c->buffer[b.index], 0, bb.bufferDataType, bb.bufferStructType, nil);
        }
        for (unsigned i = 0; i < CMP_SLOTS; i++)
            [en setFragmentBuffer:[dev newBufferWithBytes:c->buffer[i] length:CMP_BUF options:0]
                           offset:0
                          atIndex:i];
        for (unsigned i = 0; i < 16; i++) {
            if (c->textures >> i & 1) [en setFragmentTexture:texture(i, c->texture_dim[i]) atIndex:i];
            MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
            sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
            if (c->samplers >> i & 1)
                [en setFragmentSamplerState:[dev newSamplerStateWithDescriptor:sd] atIndex:i];
        }
        [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
        [en endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.error) return fail(c, cb.error.localizedDescription);
        for (unsigned i = 0; i < CMP_TARGETS; i++)
            [rt[i] getBytes:out + i * CMP_SIZE * CMP_SIZE * 4
                bytesPerRow:CMP_SIZE * 4 * target_components(c, i)
                 fromRegion:MTLRegionMake2D(0, 0, CMP_SIZE, CMP_SIZE)
                mipmapLevel:0];
        return true;
    }
}
