/* A scene through Apple's Metal */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include "scene.h"
#include "mfcs_copy_bytes_air.h"
#include "mfcs_fill_buffer_air.h"
#include "mfcs_mip3d_air.h"
#include "mfcs_mip_air.h"

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static id<MTLLibrary> library;
@interface NSObject (Bitcode)
- (NSData *)bitcodeData;
@end

bool metal_open(const char *shaders) {
    dev = MTLCreateSystemDefaultDevice();
    queue = [dev newCommandQueue];
    NSError *e = nil;
    NSMutableString *src = [NSMutableString new];
    for (NSString *path in [@(shaders) componentsSeparatedByString:@":"]) {
        NSString *t = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:&e];
        if (!t) return fprintf(stderr, "%s: %s\n", path.UTF8String, e.localizedDescription.UTF8String), false;
        [src appendString:t];
    }
    MTLCompileOptions *o = [MTLCompileOptions new];
    if (src) library = [dev newLibraryWithSource:src options:o error:&e];
    if (!library) fprintf(stderr, "%s: %s\n", shaders, e.localizedDescription.UTF8String);
    return library != nil;
}
const void *metal_bitcode(const char *function, size_t *size) {
    /* the plug-in's own kernels: the bytes it carries, against what Apple's compiler makes of their source */
    static const struct {
        const char *name;
        const unsigned char *air;
        size_t size;
    } own[] = {{MFCS_COPY_KERNEL, kMfcsCopyAir, sizeof kMfcsCopyAir},
               {MFCS_FILL_KERNEL, kMfcsFillAir, sizeof kMfcsFillAir},
               {MFCS_MIP_KERNEL, kMfcsMipAir, sizeof kMfcsMipAir},
               {MFCS_MIP3D_KERNEL, kMfcsMip3DAir, sizeof kMfcsMip3DAir}};
    for (unsigned i = 0; i < 4; i++)
        if (!strcmp(function, own[i].name)) return *size = own[i].size, own[i].air;
    static NSMutableDictionary<NSString *, NSData *> *all;
    if (!all) all = [NSMutableDictionary new];
    NSData *d = all[@(function)];
    if (!d) d = all[@(function)] = [(NSObject *)[library newFunctionWithName:@(function)] bitcodeData];
    *size = d.length;
    return d.bytes;
}
static NSMutableDictionary<NSString *, id<MTLTexture>> *textures;
static id<MTLBuffer> buffers[MEMORIES + 1];

static MTLTextureType type_of(const struct mfcs_texture *t) {
    static const MTLTextureType k[] = {
        MTLTextureType2D, MTLTextureType1D,   MTLTextureType1DArray,       MTLTextureType2DArray,
        MTLTextureType3D, MTLTextureTypeCube, MTLTextureType2DMultisample, MTLTextureTypeCubeArray};
    return k[t->kind];
}
/* Copies between a texture and its memory */
static void copy(id<MTLBlitCommandEncoder> b, id<MTLTexture> x, const struct mfcs_texture *t, bool out) {
    const bool d3 = t->kind == MFCS_TEX_3D, both = t->pixel_format == 260;
    const unsigned layers = MAX(t->layers, 1u);
    for (unsigned l = 0; l < MAX(t->levels, 1u); l++)
        for (unsigned k = 0; k < (d3 ? 1 : layers); k++)
            for (unsigned plane = 0; plane < (both ? 2 : 1); plane++) {
                const unsigned w = MAX(t->width >> l, 1u), h = MAX(t->height >> l, 1u);
                unsigned pitch = l ? t->level_pitch[l] : t->pitch, off = l ? t->level_offset[l] : t->offset;
                off += k * pitch * h;
                MTLBlitOption o = MTLBlitOptionNone;
                if (both) {
                    o = plane ? MTLBlitOptionStencilFromDepthStencil : MTLBlitOptionDepthFromDepthStencil;
                    if (plane) off += pitch / 5 * 4 * h;
                    pitch = plane ? pitch / 5 : pitch / 5 * 4;
                }
                const MTLSize size = MTLSizeMake(w, h, d3 ? MAX(layers >> l, 1u) : 1);
                if (out)
                    [b copyFromTexture:x
                                     sourceSlice:k
                                     sourceLevel:l
                                    sourceOrigin:MTLOriginMake(0, 0, 0)
                                      sourceSize:size
                                        toBuffer:buffers[t->handle]
                               destinationOffset:off
                          destinationBytesPerRow:pitch
                        destinationBytesPerImage:pitch * h
                                         options:o];
                else
                    [b copyFromBuffer:buffers[t->handle]
                               sourceOffset:off
                          sourceBytesPerRow:pitch
                        sourceBytesPerImage:pitch * h
                                 sourceSize:size
                                  toTexture:x
                           destinationSlice:k
                           destinationLevel:l
                          destinationOrigin:MTLOriginMake(0, 0, 0)
                                    options:o];
            }
}
static id<MTLTexture> texture(id<MTLCommandBuffer> cb, const struct mfcs_texture *t) {
    NSString *key = [NSString stringWithFormat:@"%u %u", t->handle, t->offset];
    id<MTLTexture> x = textures[key];
    if (!x) {
        MTLTextureDescriptor *d = [MTLTextureDescriptor new];
        d.textureType = type_of(t);
        d.pixelFormat = t->pixel_format;
        d.width = t->width;
        d.height = t->height;
        const unsigned layers = MAX(t->layers, 1u);
        if (t->kind == MFCS_TEX_3D)
            d.depth = layers;
        else if (t->kind == MFCS_TEX_CUBE_ARRAY)
            d.arrayLength = layers / 6;
        else if (t->kind != MFCS_TEX_CUBE)
            d.arrayLength = layers;
        d.mipmapLevelCount = MAX(t->levels, 1u);
        d.storageMode = MTLStorageModePrivate;
        d.usage = MTLTextureUsageShaderRead | MTLTextureUsagePixelFormatView;
        for (unsigned i = 0; i < s.textures; i++)
            if (s.written[i].handle == t->handle)
                d.usage |= t->pixel_format == 71 || t->pixel_format == 81 || t->pixel_format == 11 ||
                                   t->pixel_format == 31 || t->pixel_format >= 250
                               ? MTLTextureUsageRenderTarget
                               : MTLTextureUsageRenderTarget | MTLTextureUsageShaderWrite;
        x = textures[key] = [dev newTextureWithDescriptor:d];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        copy(b, x, t, false);
        [b endEncoding];
    }
    if (t->swizzle && t->swizzle != MFCS_SWIZZLE_IDENTITY)
        x = [x newTextureViewWithPixelFormat:x.pixelFormat
                                 textureType:x.textureType
                                      levels:NSMakeRange(0, x.mipmapLevelCount)
                                      slices:NSMakeRange(0, t->kind == MFCS_TEX_3D ? 1 : MAX(t->layers, 1u))
                                     swizzle:MTLTextureSwizzleChannelsMake(
                                                 t->swizzle & 255, t->swizzle >> 8 & 255,
                                                 t->swizzle >> 16 & 255, t->swizzle >> 24)];
    return x;
}
static id<MTLSamplerState> sampler(const struct mfcs_sampler *q) {
    MTLSamplerDescriptor *d = [MTLSamplerDescriptor new];
    d.minFilter = q->min_linear;
    d.magFilter = q->mag_linear;
    d.mipFilter = q->mip;
    d.sAddressMode = q->addr_s;
    d.tAddressMode = q->addr_t;
    d.rAddressMode = q->addr_r;
    d.normalizedCoordinates = q->normalized;
    d.borderColor = q->border;
    d.compareFunction = q->compare;
    if (q->lod_clamp) d.lodMinClamp = q->lod_min, d.lodMaxClamp = q->lod_max;
    return [dev newSamplerStateWithDescriptor:d];
}
static id<MTLRenderPipelineState> pipeline(const struct mfrp_pipeline_desc *p, NSError **e) {
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [library newFunctionWithName:@(p->vs_name)];
    if (p->fs_name) d.fragmentFunction = [library newFunctionWithName:@(p->fs_name)];
    d.rasterizationEnabled = p->rasterization_enabled;
    d.alphaToCoverageEnabled = p->alpha_to_coverage;
    d.alphaToOneEnabled = p->alpha_to_one;
    d.inputPrimitiveTopology = p->topology_class;
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) {
        const struct mfrp_color_desc *c = &p->color[i];
        MTLRenderPipelineColorAttachmentDescriptor *a = d.colorAttachments[i];
        a.pixelFormat = c->pixel_format;
        a.blendingEnabled = c->blend;
        a.sourceRGBBlendFactor = c->src_rgb;
        a.destinationRGBBlendFactor = c->dst_rgb;
        a.rgbBlendOperation = c->op_rgb;
        a.sourceAlphaBlendFactor = c->src_a;
        a.destinationAlphaBlendFactor = c->dst_a;
        a.alphaBlendOperation = c->op_a;
        a.writeMask = c->write_mask;
    }
    d.depthAttachmentPixelFormat = p->depth_format;
    d.stencilAttachmentPixelFormat = p->stencil_format;
    if (p->has_vertex_desc) {
        MTLVertexDescriptor *v = [MTLVertexDescriptor vertexDescriptor];
        for (unsigned i = 0; i < MFRP_MAX_ATTRS; i++) {
            if (!p->attr[i].format) continue;
            v.attributes[i].format = p->attr[i].format;
            v.attributes[i].bufferIndex = p->attr[i].buffer;
            v.attributes[i].offset = p->attr[i].offset;
            const struct mfrp_vertex_layout *l = &p->layout[p->attr[i].buffer];
            MTLVertexBufferLayoutDescriptor *b = v.layouts[p->attr[i].buffer];
            b.stride = l->stride == MFRP_STRIDE_DYNAMIC ? MTLBufferLayoutStrideDynamic : l->stride;
            b.stepFunction = l->step_function;
            b.stepRate = l->step_function ? l->step_rate : 0;
        }
        d.vertexDescriptor = v;
    }
    return [dev newRenderPipelineStateWithDescriptor:d error:e];
}
static MTLStencilDescriptor *face(const struct mfrp_stencil_face *f) {
    MTLStencilDescriptor *d = [MTLStencilDescriptor new];
    d.stencilCompareFunction = f->compare;
    d.stencilFailureOperation = f->fail;
    d.depthFailureOperation = f->depth_fail;
    d.depthStencilPassOperation = f->pass;
    d.readMask = f->read_mask;
    d.writeMask = f->write_mask;
    return d;
}
static struct mfcs_texture attached(const struct mfrp_attachment *a) {
    return (struct mfcs_texture){.handle = a->handle,
                                 .offset = a->offset,
                                 .width = a->width,
                                 .height = a->height,
                                 .pitch = a->pitch,
                                 .pixel_format = a->pixel_format};
}
static bool kernel(id<MTLCommandBuffer> cb, char *why, size_t why_size) {
    NSError *e = nil;
    id<MTLComputePipelineState> p =
        [dev newComputePipelineStateWithFunction:[library newFunctionWithName:@(s.kernel)] error:&e];
    if (!p) return snprintf(why, why_size, "%s", e.localizedDescription.UTF8String), false;
    for (unsigned k = 0; k < MFCS_MAX_TEXTURES; k++)
        if (s.bind.textures[k].handle) texture(cb, &s.bind.textures[k]);
    id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder];
    [c setComputePipelineState:p];
    for (unsigned k = 0; k < MFCS_MAX_BUFFERS; k++) {
        const struct mfcs_buffer *b = &s.bind.buffers[k];
        if (b->bytes)
            [c setBytes:b->bytes length:b->bytes_len atIndex:k];
        else if (b->handle)
            [c setBuffer:buffers[b->handle] offset:b->offset atIndex:k];
        if (s.bind.threadgroup_length[k])
            [c setThreadgroupMemoryLength:s.bind.threadgroup_length[k] atIndex:k];
    }
    for (unsigned k = 0; k < MFCS_MAX_TEXTURES; k++) {
        if (s.bind.textures[k].handle) [c setTexture:texture(cb, &s.bind.textures[k]) atIndex:k];
        if (s.bind.samplers[k].valid) [c setSamplerState:sampler(&s.bind.samplers[k]) atIndex:k];
    }
    if (s.bind.imageblock_width)
        [c setImageblockWidth:s.bind.imageblock_width height:s.bind.imageblock_height];
    const MTLSize l = {s.local[0], s.local[1], s.local[2]};
    if (s.grid[0])
        [c dispatchThreads:MTLSizeMake(s.grid[0], s.grid[1], s.grid[2]) threadsPerThreadgroup:l];
    else
        [c dispatchThreadgroups:MTLSizeMake(s.groups[0], s.groups[1], s.groups[2]) threadsPerThreadgroup:l];
    [c endEncoding];
    return true;
}
static id<MTLRenderCommandEncoder> begin(id<MTLCommandBuffer> cb, bool first, bool last) {
    MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor renderPassDescriptor];
    for (unsigned i = 0; i < MFRP_MAX_RTS; i++) {
        const struct mfrp_attachment *a = &s.pass.color[i];
        if (!a->handle) continue;
        const struct mfcs_texture t = attached(a);
        d.colorAttachments[i].texture = texture(cb, &t);
        d.colorAttachments[i].loadAction = first ? a->load : MTLLoadActionLoad;
        d.colorAttachments[i].storeAction = a->store || !last ? MTLStoreActionStore : MTLStoreActionDontCare;
        d.colorAttachments[i].clearColor =
            MTLClearColorMake(a->clear[0], a->clear[1], a->clear[2], a->clear[3]);
    }
    if (s.pass.depth.handle) {
        const struct mfcs_texture t = attached(&s.pass.depth);
        d.depthAttachment.texture = texture(cb, &t);
        d.depthAttachment.loadAction = first ? s.pass.depth.load : MTLLoadActionLoad;
        d.depthAttachment.storeAction = MTLStoreActionStore;
        d.depthAttachment.clearDepth = s.pass.depth.clear[0];
    }
    if (s.pass.stencil.handle) {
        const struct mfcs_texture t = attached(&s.pass.stencil);
        d.stencilAttachment.texture = texture(cb, &t);
        d.stencilAttachment.loadAction = first ? s.pass.stencil.load : MTLLoadActionLoad;
        d.stencilAttachment.storeAction = MTLStoreActionStore;
        d.stencilAttachment.clearStencil = s.pass.stencil.clear[1];
    }
    if (s.counts) d.visibilityResultBuffer = buffers[s.counts];
    d.renderTargetWidth = s.pass.width;
    d.renderTargetHeight = s.pass.height;
    return [cb renderCommandEncoderWithDescriptor:d];
}
bool metal_run(struct memory *out, char *why, size_t why_size) {
    @autoreleasepool {
        NSError *e = nil;
        textures = [NSMutableDictionary new];
        for (unsigned i = 1; i <= s.memories; i++)
            buffers[i] = [dev newBufferWithBytes:s.memory[i].data
                                          length:s.memory[i].size
                                         options:MTLResourceStorageModeShared];
        id<MTLRenderPipelineState> ps[PIPELINES] = {nil};
        for (unsigned i = 0; i < PIPELINES; i++)
            if (s.pipeline[i].vs_name && !(ps[i] = pipeline(&s.pipeline[i], &e))) {
                snprintf(why, why_size, "%s", e.localizedDescription.UTF8String);
                return false;
            }
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        if (s.kernel && !kernel(cb, why, why_size)) return false;
        /* a blit cannot be encoded inside a pass */
        for (unsigned i = 0; i < s.draws; i++)
            for (unsigned k = 0; k < MFCS_MAX_TEXTURES; k++) {
                if (s.draw[i].st.fs.textures[k].handle) texture(cb, &s.draw[i].st.fs.textures[k]);
                if (s.draw[i].st.vs.textures[k].handle) texture(cb, &s.draw[i].st.vs.textures[k]);
            }
        unsigned last = 0;
        for (unsigned i = 0; i < s.draws; i++)
            if (s.draw[i].barrier) last = i;
        id<MTLRenderCommandEncoder> r = s.kernel ? nil : begin(cb, true, last == 0);
        for (unsigned i = 0; i < s.draws; i++) {
            if (s.draw[i].barrier) {
                [r endEncoding];
                r = begin(cb, false, i == last);
            }
            const struct mfrp_draw_state *st = &s.draw[i].st;
            const struct mfrp_draw *d = &s.draw[i].d;
            [r setRenderPipelineState:ps[s.draw[i].pipeline]];
            if (s.counts)
                [r setVisibilityResultMode:s.count[i] ? MTLVisibilityResultModeCounting
                                                      : MTLVisibilityResultModeDisabled
                                    offset:s.count[i] ? (s.count[i] - 1) * 8 : 0];
            for (unsigned k = 0; k < MFCS_MAX_BUFFERS; k++) {
                const struct mfcs_buffer *v = &st->vs.buffers[k], *f = &st->fs.buffers[k];
                if (v->bytes && v->attr_stride)
                    [r setVertexBytes:v->bytes length:v->bytes_len attributeStride:v->attr_stride atIndex:k];
                else if (v->bytes)
                    [r setVertexBytes:v->bytes length:v->bytes_len atIndex:k];
                else if (v->handle && v->attr_stride)
                    [r setVertexBuffer:buffers[v->handle]
                                 offset:v->offset
                        attributeStride:v->attr_stride
                                atIndex:k];
                else if (v->handle)
                    [r setVertexBuffer:buffers[v->handle] offset:v->offset atIndex:k];
                if (f->bytes)
                    [r setFragmentBytes:f->bytes length:f->bytes_len atIndex:k];
                else if (f->handle)
                    [r setFragmentBuffer:buffers[f->handle] offset:f->offset atIndex:k];
            }
            for (unsigned k = 0; k < MFCS_MAX_TEXTURES; k++) {
                if (st->fs.textures[k].handle)
                    [r setFragmentTexture:texture(cb, &st->fs.textures[k]) atIndex:k];
                if (st->fs.samplers[k].valid)
                    [r setFragmentSamplerState:sampler(&st->fs.samplers[k]) atIndex:k];
            }
            const double *v = st->viewport;
            [r setViewport:(MTLViewport){v[0], v[1], v[2], v[3], v[4], v[5]}];
            if (st->has_scissor)
                [r setScissorRect:(MTLScissorRect){st->scissor[0], st->scissor[1], st->scissor[2],
                                                   st->scissor[3]}];
            else /* Metal keeps an earlier draw's */
                [r setScissorRect:(MTLScissorRect){0, 0, s.pass.width, s.pass.height}];
            [r setCullMode:st->cull_mode];
            [r setFrontFacingWinding:st->winding];
            [r setTriangleFillMode:st->fill_lines];
            [r setDepthClipMode:st->depth_clamp];
            [r setDepthBias:st->depth_bias slopeScale:st->depth_slope clamp:st->depth_bias_clamp];
            [r setBlendColorRed:st->blend_color[0]
                          green:st->blend_color[1]
                           blue:st->blend_color[2]
                          alpha:st->blend_color[3]];
            if (s.pass.depth.handle || s.pass.stencil.handle) {
                MTLDepthStencilDescriptor *z = [MTLDepthStencilDescriptor new];
                z.depthCompareFunction = st->depth_compare;
                z.depthWriteEnabled = st->depth_write;
                if (st->stencil_enabled) {
                    z.frontFaceStencil = face(&st->stencil_front);
                    z.backFaceStencil = face(&st->stencil_back);
                }
                [r setDepthStencilState:[dev newDepthStencilStateWithDescriptor:z]];
                [r setStencilFrontReferenceValue:st->stencil_ref_front
                              backReferenceValue:st->stencil_ref_back];
            }
            if (d->indexed)
                [r drawIndexedPrimitives:d->primitive
                              indexCount:d->vertex_count
                               indexType:d->index_type
                             indexBuffer:buffers[d->index.handle]
                       indexBufferOffset:d->index.offset +
                                         d->vertex_start * (d->index_type ? 4 : 2)instanceCount
                                        :d->instance_count
                              baseVertex:d->base_vertex
                            baseInstance:d->base_instance];
            else
                [r drawPrimitives:d->primitive
                      vertexStart:d->vertex_start
                      vertexCount:d->vertex_count
                    instanceCount:d->instance_count
                     baseInstance:d->base_instance];
        }
        [r endEncoding];
        id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
        for (unsigned i = 0; i < s.textures; i++)
            copy(b, texture(cb, &s.written[i]), &s.written[i], true);
        [b endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.error) {
            snprintf(why, why_size, "%s", cb.error.localizedDescription.UTF8String);
            return false;
        }
        for (unsigned i = 1; i <= s.memories; i++)
            memcpy(out[i].data, buffers[i].contents, s.memory[i].size);
        return true;
    }
}
