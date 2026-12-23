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
static bool centred; /* vertex functions: values on both sides of 0, so that positions reach the picture */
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
static bool kernel;
/* Members of QuartzCore's tile kernels that must fit the dispatch, or the kernel does nothing sensible: the threadgroup,
 * the part of the target to draw, source and target mip level and size. */
static void tune(uint8_t *p, const char *name) {
    static const struct {
        const char *name;
        uint8_t kind, n; /* s: 16-bit, i: 32-bit, f: float */
        float v[4];
    } k[] = {{"group_size", 's', 2, {CMP_TILE, CMP_TILE}},
             {"tg_bounds", 'i', 4, {5, 3, 59, 57}},
             {"tg_offset_x", 'i', 1, {0}},
             {"tg_offset_y", 'i', 1, {0}},
             {"dst_vertex_to_tex_scale", 'f', 2, {1.f / CMP_OUT, 1.f / CMP_OUT}},
             {"dst_vertex_to_tex_offset", 'f', 2, {0, 0}},
             {"tex_mat", 'f', 4, {0.9f, 0.8f, 0.03f, 0.05f}},
             {"src_size", 'f', 2, {CMP_TEX, CMP_TEX}},
             {"src_level", 's', 1, {0}},
             {"dst_level", 's', 1, {1}},
             {"dst_w", 's', 1, {CMP_OUT / 2}},
             {"dst_h", 's', 1, {CMP_OUT / 2}},
             {"dst_dx", 'f', 1, {2.f / CMP_OUT}},
             {"dst_dy", 'f', 1, {2.f / CMP_OUT}},
             {"tex_coord_base", 's', 2, {0, 0}},
             {"tex_coord_clamp", 's', 4, {0, 0, CMP_TEX - 1, CMP_TEX - 1}},
             {"dst_0_size", 's', 2, {CMP_OUT, CMP_OUT}},
             {"dst_1_size", 's', 2, {CMP_OUT / 2, CMP_OUT / 2}},
             {"dst_1_level", 's', 1, {1}}};
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++)
        for (unsigned j = 0; !strcmp(name, k[i].name) && j < k[i].n; j++) {
            const uint16_t s = (uint16_t)k[i].v[j];
            const int32_t v = (int32_t)k[i].v[j];
            if (k[i].kind == 's') memcpy(p + j * 2, &s, 2);
            if (k[i].kind == 'i') memcpy(p + j * 4, &v, 4);
            if (k[i].kind == 'f') memcpy(p + j * 4, &k[i].v[j], 4);
        }
}
static void fill(uint8_t *base, size_t off, MTLDataType t, MTLStructType *s, MTLArrayType *a) {
    if (off >= CMP_BUF - 64) return;
    if (t == MTLDataTypeStruct) {
        for (MTLStructMember *m in s.members) {
            fill(base, off + m.offset, m.dataType, m.structType, m.arrayType);
            if (kernel && off + m.offset < CMP_BUF - 64) tune(base + off + m.offset, m.name.UTF8String);
        }
    } else if (t == MTLDataTypeArray) {
        for (NSUInteger i = 0; i < a.arrayLength; i++)
            fill(base, off + i * a.stride, a.elementType, a.elementStructType, a.elementArrayType);
    } else {
        char kind;
        unsigned size, n, cols;
        if (!shape(t, &kind, &size, &n, &cols)) return;
        for (unsigned c = 0; c < cols; c++)
            for (unsigned i = 0; i < n; i++) {
                uint8_t *p = base + off + (c * (n == 3 ? 4 : n) + i) * size;
                put(p, kind, size, ++seed, 1);
                if (cols > 1 && kind == 'f') { /* near the identity, or nothing would be seen */
                    float f;
                    memcpy(&f, p, 4);
                    f = (c == i) + 0.1f * f * (i < 3);
                    memcpy(p, &f, 4);
                }
            }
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
/* Shows a vertex function's outputs: cmp_place says where */
static id<MTLFunction> show_function(struct cmp_case *c) {
    NSMutableString *decl = [NSMutableString string], *body = [NSMutableString string];
    unsigned n[CMP_VARYINGS];
    for (unsigned i = 0; i < c->varyings; i++) {
        char type[16], name[64];
        if (!member(c->varying[i], type, name, &n[i])) {
            fail(c, [NSString stringWithFormat:@"varying %s", c->varying[i]]);
            return nil;
        }
        [decl appendFormat:@"%s %s;", type, name];
        for (unsigned k = 0; k < n[i]; k++) {
            const int at = cmp_place(c, n, i, k);
            if (at >= 0)
                [body appendFormat:@"o.c%d[%d]=i.%s%s;", at / 4, at % 4, name,
                                   n[i] > 1 ? (const char *[]){".x", ".y", ".z", ".w"}[k] : ""];
        }
    }
    NSString *src = [NSString
        stringWithFormat:
            @"#include <metal_stdlib>\nusing namespace metal; struct I{float4 position_[[position]];%@};"
             "struct O{float4 c0[[color(0)]],c1[[color(1)]],c2[[color(2)]],c3[[color(3)]];};"
             "fragment O f(I i[[stage_in]]){O o;o.c0=o.c1=o.c2=o.c3=float4(2);"
             "o.c3.xy=i.position_.zw;%@return o;}",
            decl, body];
    NSError *e = nil;
    id<MTLLibrary> l = [dev newLibraryWithSource:src options:nil error:&e];
    if (!l) fail(c, e.localizedDescription);
    return [l newFunctionWithName:@"f"];
}
/* The position attribute spans two triangles over most of the target, the others hold a pattern. */
static MTLVertexDescriptor *vertices(struct cmp_case *c, id<MTLFunction> vs) {
    static const float corner[CMP_VERTICES][2] = {{-.83, -.79}, {.87, -.81}, {-.77, .85},
                                                  {.87, -.81},  {.79, .83},  {-.77, .85}};
    MTLVertexDescriptor *d = [MTLVertexDescriptor vertexDescriptor];
    unsigned position = 0;
    for (MTLVertexAttribute *a in vs.vertexAttributes)
        if ([a.name rangeOfString:@"pos"].location != NSNotFound) position = (unsigned)a.attributeIndex;
    for (unsigned v = 0; v < CMP_VERTICES; v++)
        for (unsigned a = 0; a < CMP_ATTRIBUTES; a++)
            for (unsigned k = 0; k < 4; k++)
                c->vertices[(v * CMP_ATTRIBUTES + a) * 4 + k] =
                    a != position ? 0.0731f * (float)((v * 5 + a * 3 + k * 2) % 13)
                    : k < 2       ? corner[v][k]
                    : k == 2      ? 0.4f
                                  : 1.0f;
    for (MTLVertexAttribute *a in vs.vertexAttributes) {
        char kind;
        unsigned size, n, cols;
        if (!a.active) continue;
        if (!shape(a.attributeType, &kind, &size, &n, &cols) || kind == 'i' || kind == 'b' ||
            a.attributeIndex >= CMP_ATTRIBUTES)
            return fail(c, @"attribute type"), nil;
        d.attributes[a.attributeIndex].format = MTLVertexFormatFloat + (n - 1);
        d.attributes[a.attributeIndex].offset = a.attributeIndex * 16;
        d.attributes[a.attributeIndex].bufferIndex = CMP_VERTEX_SLOT;
    }
    if (vs.vertexAttributes.count) d.layouts[CMP_VERTEX_SLOT].stride = CMP_ATTRIBUTES * 16;
    return d;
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
        id<MTLFunction> own = [lib newFunctionWithName:@(c->name) constantValues:cv error:&e];
        if (!own) return fail(c, e.localizedDescription);
        id<MTLFunction> other = c->vertex ? show_function(c) : vertex_function(c);
        if (!other) return false;
        centred = c->vertex;
        MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
        pd.vertexFunction = c->vertex ? own : other;
        pd.fragmentFunction = c->vertex ? other : own;
        if (c->vertex && !(pd.vertexDescriptor = vertices(c, own))) return false;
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
        seed = c->vertex ? c->value * 17 : 0;
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
        [en setRenderPipelineState:ps];
        for (id<MTLBinding> b in c->vertex ? r.vertexBindings : r.fragmentBindings) {
            if (b.type != MTLBindingTypeBuffer || b.index >= CMP_SLOTS) continue;
            if (c->vertex && b.index == CMP_VERTEX_SLOT) continue;
            id<MTLBufferBinding> bb = (id<MTLBufferBinding>)b;
            /* A vertex function indexes some of its buffers by vertex or instance: more than one element. */
            for (NSUInteger i = 0; i < (c->vertex ? 16 : 1); i++)
                fill(c->buffer[b.index], i * bb.bufferDataSize, bb.bufferDataType, bb.bufferStructType, nil);
        }
        for (unsigned i = 0; i < CMP_SLOTS; i++) {
            const bool stream = c->vertex && i == CMP_VERTEX_SLOT;
            id<MTLBuffer> b = [dev newBufferWithBytes:stream ? (void *)c->vertices : c->buffer[i]
                                               length:stream ? CMP_VERTICES * CMP_ATTRIBUTES * 16 : CMP_BUF
                                              options:0];
            c->vertex ? [en setVertexBuffer:b offset:0 atIndex:i]
                      : [en setFragmentBuffer:b offset:0 atIndex:i];
        }
        for (unsigned i = 0; i < 16; i++) {
            MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
            sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
            id<MTLSamplerState> s = [dev newSamplerStateWithDescriptor:sd];
            id<MTLTexture> x = c->textures >> i & 1 ? texture(i, c->texture_dim[i]) : nil;
            if (x) c->vertex ? [en setVertexTexture:x atIndex:i] : [en setFragmentTexture:x atIndex:i];
            if (c->samplers >> i & 1)
                c->vertex ? [en setVertexSamplerState:s atIndex:i] : [en setFragmentSamplerState:s atIndex:i];
        }
        [en drawPrimitives:MTLPrimitiveTypeTriangle
               vertexStart:0
               vertexCount:c->vertex ? CMP_VERTICES : 3
             instanceCount:c->vertex ? 2 : 1];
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

#pragma mark - kernels
static id<MTLTexture> written(unsigned slot) {
    MTLTextureDescriptor *d =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Float
                                                           width:CMP_OUT
                                                          height:CMP_OUT
                                                       mipmapped:YES];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d];
    static float px[CMP_OUT][CMP_OUT][4];
    for (unsigned l = 0; l < CMP_LEVELS; l++) {
        const unsigned n = CMP_OUT >> l;
        for (unsigned y = 0; y < n; y++)
            for (unsigned x = 0; x < n; x++)
                for (unsigned k = 0; k < 4; k++)
                    px[y][x][k] = l ? 0.25f : cmp_texel(slot, x, y, 0, k);
        [t replaceRegion:MTLRegionMake2D(0, 0, n, n) mipmapLevel:l withBytes:px bytesPerRow:sizeof px[0]];
    }
    return t;
}
bool cmp_metal_kernel(struct cmp_case *c, float *image, uint8_t (*data)[CMP_BUF]) {
    @autoreleasepool {
        NSError *e = nil;
        MTLFunctionConstantValues *cv = constants(c);
        id<MTLFunction> f = [lib newFunctionWithName:@(c->name) constantValues:cv error:&e];
        if (!f) return fail(c, e.localizedDescription);
        MTLComputePipelineReflection *r = nil;
        id<MTLComputePipelineState> ps = [dev
            newComputePipelineStateWithFunction:f
                                        options:MTLPipelineOptionBindingInfo | MTLPipelineOptionBufferTypeInfo
                                     reflection:&r
                                          error:&e];
        if (!ps) return fail(c, e.localizedDescription);
        if (ps.maxTotalThreadsPerThreadgroup < c->local[0] * c->local[1])
            return fail(c, @"threadgroup too large");
        centred = false;
        kernel = true;
        seed = 0;
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLComputeCommandEncoder> en = [cb computeCommandEncoder];
        [en setComputePipelineState:ps];
        id<MTLTexture> out[16] = {nil};
        id<MTLBuffer> bufs[CMP_SLOTS] = {nil};
        c->writes = 0;
        for (id<MTLBinding> b in r.bindings) {
            if (b.type == MTLBindingTypeBuffer && b.index < CMP_SLOTS) {
                id<MTLBufferBinding> bb = (id<MTLBufferBinding>)b;
                for (NSUInteger i = 0; i < 16; i++)
                    fill(c->buffer[b.index], i * bb.bufferDataSize, bb.bufferDataType, bb.bufferStructType,
                         nil);
            } else if (b.type == MTLBindingTypeTexture && b.index < 16) {
                id<MTLTextureBinding> tb = (id<MTLTextureBinding>)b;
                if (b.access == MTLBindingAccessReadOnly) {
                    static const uint8_t dim[] = {[MTLTextureType1D] = 1,
                                                  [MTLTextureType2D] = 0,
                                                  [MTLTextureType2DArray] = 4,
                                                  [MTLTextureTypeCube] = 3,
                                                  [MTLTextureType3D] = 5};
                    [en setTexture:texture((unsigned)b.index, dim[tb.textureType]) atIndex:b.index];
                } else {
                    if (tb.textureType != MTLTextureType2D)
                        return [en endEncoding], fail(c, @"writes a texture not 2D");
                    c->writes |= 1u << b.index;
                    [en setTexture:out[b.index] = written((unsigned)b.index) atIndex:b.index];
                }
            } else if (b.type == MTLBindingTypeThreadgroupMemory && b.index < 31) {
                const NSUInteger n = MAX(((id<MTLThreadgroupBinding>)b).threadgroupMemoryDataSize * 256, 16);
                c->threadgroup_length[b.index] = (uint32_t)(n + 15 & ~15ul);
                [en setThreadgroupMemoryLength:c->threadgroup_length[b.index] atIndex:b.index];
            }
        }
        for (unsigned i = 0; i < CMP_SLOTS; i++)
            [en setBuffer:bufs[i] = [dev newBufferWithBytes:c->buffer[i] length:CMP_BUF options:0]
                   offset:0
                  atIndex:i];
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
        for (unsigned i = 0; i < 16; i++)
            [en setSamplerState:[dev newSamplerStateWithDescriptor:sd] atIndex:i];
        const MTLSize local = {c->local[0], c->local[1], 1};
        if (c->tile[0]) [en setImageblockWidth:c->tile[0] height:c->tile[1]];
        c->uneven ? [en dispatchThreads:MTLSizeMake(c->local[0] * 2 - 4, c->local[1] + 3, 1)
                        threadsPerThreadgroup:local]
                  : [en dispatchThreadgroups:MTLSizeMake(2, 2, 1) threadsPerThreadgroup:local];
        [en endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.error) return fail(c, cb.error.localizedDescription);
        for (unsigned i = 0; i < CMP_SLOTS; i++)
            memcpy(data[i], bufs[i].contents, CMP_BUF);
        for (unsigned i = 0; i < 16; i++)
            for (unsigned l = 0, at = 0; out[i] && l < CMP_LEVELS; at += (CMP_OUT >> l) * (CMP_OUT >> l), l++)
                [out[i] getBytes:image + (i * CMP_PIXELS + at) * 4
                     bytesPerRow:(CMP_OUT >> l) * 16
                      fromRegion:MTLRegionMake2D(0, 0, CMP_OUT >> l, CMP_OUT >> l)
                     mipmapLevel:l];
        return true;
    }
}
