#include <metal_stdlib>
using namespace metal;

struct Vertex {
    float4 position [[attribute(0)]];
    float4 color [[attribute(1)]];
};
struct Varying {
    float4 position [[position]];
    float4 color;
    float2 uv;
};
struct Uniform {
    float4 tint;
    float4 offset;
};
vertex Varying v_plain(Vertex in [[stage_in]]) {
    return {in.position, in.color, in.position.xy * 0.5 + 0.5};
}
struct Table {
    constant float4 *scale [[id(0)]];
    texture2d<float> image [[id(1)]];
    constant float4 *shift [[id(2)]];
};
vertex Varying v_table(Vertex in [[stage_in]], constant Table &t [[buffer(3)]]) {
    return {in.position * t.scale[0], in.color, {0, 0}};
}
fragment float4 f_table(Varying in [[stage_in]], constant Table &t [[buffer(0)]]) {
    return t.image.read(uint2(in.position.xy)) * t.scale[1] + t.shift[0];
}
vertex Varying v_uniform(Vertex in [[stage_in]], constant Uniform &u [[buffer(5)]], uint i [[instance_id]],
                         uint b [[base_instance]], uint v [[vertex_id]]) {
    return {in.position + u.offset * float(i), in.color * u.tint + float4(0, 0, float(b) / 16, float(v) / 64), {0, 0}};
}
struct Instanced {
    float4 position [[attribute(0)]];
    float4 color [[attribute(1)]];
    float4 offset [[attribute(2)]];
    float4 constant_color [[attribute(3)]];
};
vertex Varying v_instanced(Instanced in [[stage_in]]) {
    return {in.position + in.offset, in.color * in.constant_color, {0, 0}};
}
struct Pointed {
    float4 position [[position]];
    float4 color;
    float size [[point_size]];
};
vertex Pointed v_point(Vertex in [[stage_in]]) {
    return {in.position, in.color, 5};
}
fragment float4 f_point(Pointed in [[stage_in]], float2 p [[point_coord]]) {
    return float4(p, in.color.xy);
}
fragment float4 f_color(Varying in [[stage_in]]) {
    return in.color;
}
struct Dual {
    float4 a [[color(0), index(0)]];
    float4 b [[color(0), index(1)]];
};
fragment Dual f_dual(Varying in [[stage_in]]) {
    return {in.color, in.color.wzyx};
}
/* Two bytes of constants, alone and among others */
fragment float4 f_half(Varying in [[stage_in]], constant half &scale [[buffer(5)]], constant half *more [[buffer(0)]]) {
    return float4(scale, more[0], more[1], more[3]);
}
/* As CoreAnimation dithers */
fragment half4 f_noise(Varying in [[stage_in]], constant half &scale [[buffer(5)]],
                       texture2d<half> noise [[texture(9)]]) {
    constexpr sampler s(address::repeat, filter::nearest);
    return half4(0.5h) + (noise.sample(s, in.position.xy / 32) - half4(0.5h)) * scale;
}
/* As CoreAnimation draws letters: bytes of a buffer, at a place computed from values that are the same at every vertex */
struct Letter {
    float2 at, size;
    float first, row;
};
struct LetterOut {
    float4 position [[position]];
    float2 in;
    float first, row, right, bottom;
};
vertex LetterOut v_letter(ushort v [[vertex_id]], ushort i [[instance_id]], constant float2 &target [[buffer(2)]],
                          const device Letter *letters [[buffer(1)]]) {
    const float2 in = select(float2(0), letters[i].size, bool2(!(v & 1), !(v & 2)));
    const float2 p = (letters[i].at + in) / target * 2 - 1;
    return {float4(p.x, -p.y, 0, 1), in, letters[i].first, letters[i].row, letters[i].size.x - 1, letters[i].size.y - 1};
}
fragment half4 f_letter(LetterOut l [[stage_in]], const device uchar *bytes [[buffer(9)]]) {
    const float2 p = min(floor(l.in), float2(l.right, l.bottom));
    return half4(bytes[int(p.y * l.row + p.x + l.first)] / 255.0h);
}
/* The corners of a rectangle and of a smaller one inside it, from the index alone, as RenderBox makes them */
struct Shape {
    packed_float2 x, y, origin;
    float inset[4];
    float aspect;
};
struct ShapeOut {
    float4 position [[position]];
    float2 at;
};
vertex ShapeOut v_shape(constant Shape &s [[buffer(0)]], ushort v [[vertex_id]]) {
    const ushort c = v & 3;
    float2 p(c == 0 || c == 3 ? 0.0f : 1.0f, c > 1 ? 1.0f : 0.0f);
    if (v > 3) {
        const float4 inset(s.inset[0], s.inset[1], s.inset[2], s.inset[3]);
        float2 by = select(float2(inset[c]), -float2(inset[c]), p > 0.5f);
        by.x /= s.aspect;
        p += by;
    }
    return {float4(fma(p.xx, float2(s.x), fma(p.yy, float2(s.y), float2(s.origin))), 0, 1), (p - 0.5f) * float2(s.aspect, 1)};
}
fragment float4 f_shape(ShapeOut in [[stage_in]]) {
    return length(in.at) < 0.5f ? float4(in.at + 0.5f, 0, 1) : float4(0, 0, 1, 1);
}
/* A component that a comparison picks: the index has one bit */
fragment float4 f_picked(ShapeOut in [[stage_in]], constant half4 &pick [[buffer(1)]]) {
    const half2 two = half2(pick.xy) + half2(in.at.yx);
    return float4(two[in.at.x > 0.13f], pick[in.at.y > 0.26f ? 1 : 0], 0, 1);
}
/* Single bytes, read and written by neighbours at the same time */
kernel void k_bytes(uint i [[thread_position_in_grid]], uint l [[thread_index_in_threadgroup]],
                    const device uchar *in [[buffer(0)]], device uchar *out [[buffer(1)]],
                    const device packed_uchar3 *three [[buffer(2)]], device char *sign [[buffer(3)]],
                    threadgroup uchar *shared [[threadgroup(0)]]) {
    shared[l] = in[i * 3 + 1];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    out[i + 1] = shared[l ^ 1] + 1;
    const uchar3 t = three[i];
    sign[i] = char(t.x) - char(t.y ^ t.z);
}
fragment float4 f_uniform(Varying in [[stage_in]], constant Uniform &u [[buffer(0)]]) {
    return in.color * u.tint + u.offset;
}
struct Two {
    float4 a [[color(0)]];
    float4 b [[color(1)]];
};
fragment Two f_two(Varying in [[stage_in]]) {
    return {in.color, float4(in.uv, 0, 1)};
}
fragment float4 f_fetch(Varying in [[stage_in]], float4 before [[color(0)]]) {
    return before.gbra * 0.5 + in.color * 0.5;
}
/* One draw makes a mask, the next one reads it */
struct Mask {
    float4 m [[color(1)]];
};
fragment Mask f_mask(Varying in [[stage_in]]) {
    return {in.color.bgra};
}
fragment float4 f_masked(Varying in [[stage_in]], float4 before [[color(0)]], float4 m [[color(1)]]) {
    return before.gbra * 0.5 + m * in.color * 0.5;
}
struct Deep {
    float4 color [[color(0)]];
    float depth [[depth(any)]];
};
fragment Deep f_depth(Varying in [[stage_in]]) {
    return {in.color, in.uv.x};
}
fragment float4 f_discard(Varying in [[stage_in]]) {
    if (fract(in.uv.x * 8) < 0.5) discard_fragment();
    return in.color;
}
fragment float4 f_facing(Varying in [[stage_in]], bool front [[front_facing]]) {
    return front ? float4(1, 0, 0, 1) : float4(0, 1, 0, 1);
}

/* a big triangle without vertex buffers */
vertex Varying v_full(uint i [[vertex_id]]) {
    const float2 p = float2(i == 1 ? 3 : -1, i == 2 ? 3 : -1);
    return {float4(p, 0.5, 1), float4(p * 0.5 + 0.5, 0.25, 1), float2(p.x * 0.5 + 0.5, 0.5 - p.y * 0.5)};
}
struct Probe {
    float2 scale, offset;
    float lod, layer;
};
fragment float4 f_sample(Varying in [[stage_in]], texture2d<float> t [[texture(0)]], sampler q [[sampler(0)]],
                         constant Probe &p [[buffer(0)]]) {
    return t.sample(q, in.uv * p.scale + p.offset);
}
fragment float4 f_sample_inline(Varying in [[stage_in]], texture2d<float> t [[texture(0)]],
                                constant Probe &p [[buffer(0)]]) {
    constexpr sampler q(filter::linear, address::mirrored_repeat);
    return t.sample(q, in.uv * p.scale + p.offset);
}
fragment float4 f_sample_level(Varying in [[stage_in]], texture2d<float> t [[texture(0)]], sampler q [[sampler(0)]],
                               constant Probe &p [[buffer(0)]]) {
    return t.sample(q, in.uv * p.scale + p.offset, level(p.lod));
}
fragment float4 f_sample_array(Varying in [[stage_in]], texture2d_array<float> t [[texture(0)]],
                               sampler q [[sampler(0)]], constant Probe &p [[buffer(0)]]) {
    return t.sample(q, in.uv * p.scale + p.offset, uint(p.layer));
}
fragment float4 f_sample_3d(Varying in [[stage_in]], texture3d<float> t [[texture(0)]], sampler q [[sampler(0)]],
                            constant Probe &p [[buffer(0)]]) {
    return t.sample(q, float3(in.uv * p.scale + p.offset, p.layer));
}
fragment float4 f_sample_cube(Varying in [[stage_in]], texturecube<float> t [[texture(0)]],
                              sampler q [[sampler(0)]], constant Probe &p [[buffer(0)]]) {
    const float2 a = in.uv * 2 - 1;
    return t.sample(q, p.layer < 1 ? float3(1, a) : p.layer < 2 ? float3(a, -1) : float3(a.x, 1, a.y));
}
fragment float4 f_compare(Varying in [[stage_in]], depth2d<float> t [[texture(0)]], sampler q [[sampler(0)]]) {
    return float4(t.sample_compare(q, in.uv, 0.5), t.sample(q, in.uv), 0, 1);
}
fragment float4 f_read(Varying in [[stage_in]], texture2d<float> t [[texture(0)]]) {
    return t.read(uint2(in.position.xy));
}
fragment float4 f_read_uint(Varying in [[stage_in]], texture2d<uint> t [[texture(0)]]) {
    return float4(t.read(uint2(in.position.xy)));
}
fragment float4 f_read_int(Varying in [[stage_in]], texture2d<int> t [[texture(0)]]) {
    return float4(t.read(uint2(in.position.xy)));
}
fragment uint4 f_out_uint(Varying in [[stage_in]]) {
    return uint4(in.position.xyxy) + uint4(1, 2, 3, 4);
}
fragment int4 f_out_int(Varying in [[stage_in]]) {
    return int4(in.position.xyxy) - int4(8, 9, 10, 11);
}
fragment float4 f_write(Varying in [[stage_in]], texture2d<float, access::write> t [[texture(1)]]) {
    const uint2 p = uint2(in.position.xy);
    t.write(in.color.bgra, p);
    return in.color;
}
fragment float4 f_unbound(Varying in [[stage_in]], texture2d<float> t [[texture(3)]], constant float4 &b [[buffer(9)]]) {
    return t.read(uint2(1, 1)) + b + in.color;
}

/* one attribute in every format, as three types */
template <typename T> struct Attribute {
    T value [[attribute(0)]];
};
struct Value {
    float4 position [[position]];
    float4 value [[flat]];
};
static float4 strip(uint i) {
    return float4(i & 1 ? 1 : -1, i & 2 ? 1 : -1, 0, 1);
}
vertex Value v_attribute_float(Attribute<float4> in [[stage_in]], uint i [[vertex_id]]) {
    return {strip(i), in.value};
}
vertex Value v_attribute_uint(Attribute<uint4> in [[stage_in]], uint i [[vertex_id]]) {
    return {strip(i), float4(in.value)};
}
vertex Value v_attribute_int(Attribute<int4> in [[stage_in]], uint i [[vertex_id]]) {
    return {strip(i), float4(in.value)};
}
fragment float4 f_value(Value in [[stage_in]]) {
    return in.value;
}
vertex void v_store(uint i [[vertex_id]], device float4 *out [[buffer(1)]], constant float4 *in [[buffer(0)]]) {
    out[i] = in[i].wzyx * 2;
}

struct Total {
    uint3 grid, group, threads;
};
kernel void k_ids(device uint4 *out [[buffer(0)]], constant uint &width [[buffer(1)]], uint3 g [[thread_position_in_grid]],
                  uint3 l [[thread_position_in_threadgroup]], uint3 t [[threadgroup_position_in_grid]],
                  uint i [[thread_index_in_threadgroup]], uint3 n [[threads_per_threadgroup]],
                  uint3 all [[threads_per_grid]], uint3 groups [[threadgroups_per_grid]]) {
    const uint at = (g.z * all.y + g.y) * width + g.x;
    out[at] = uint4(g.x | g.y << 8 | g.z << 16, l.x | l.y << 8 | t.x << 16 | t.y << 24, i | n.x << 8 | n.y << 16,
                    all.x | all.y << 8 | groups.x << 16 | groups.y << 24);
}
kernel void k_image(texture2d<float> in [[texture(0)]], texture2d<float, access::write> out [[texture(1)]],
                    sampler q [[sampler(0)]], uint2 g [[thread_position_in_grid]]) {
    out.write(in.sample(q, (float2(g) + 0.25) / 32, level(0)).bgra, g);
}
kernel void k_both(texture2d<float, access::read_write> t [[texture(2)]], uint2 g [[thread_position_in_grid]]) {
    t.write(t.read(g) * 0.5, g);
}
kernel void k_atomic(device atomic_uint *count [[buffer(0)]], constant uint *in [[buffer(1)]],
                     threadgroup uint *mine [[threadgroup(0)]], uint g [[thread_position_in_grid]],
                     uint l [[thread_index_in_threadgroup]]) {
    mine[l] = in[g];
    threadgroup_barrier(mem_flags::mem_threadgroup);
    atomic_fetch_add_explicit(&count[mine[l ^ 1] & 7], 1, memory_order_relaxed);
    atomic_fetch_max_explicit(&count[8], mine[l], memory_order_relaxed);
}
struct Pixel {
    half4 color;
    float2 more;
};
kernel void k_imageblock(imageblock<Pixel> b, texture2d<half, access::write> out [[texture(1)]],
                         ushort2 l [[thread_position_in_threadgroup]], uint2 g [[thread_position_in_grid]],
                         uint2 t [[threadgroup_position_in_grid]]) {
    b.data(l)->color = half4(half2(g) / 32, half2(l) / 16);
    threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
    if (all(l == 0)) out.write(b.slice(b.data(l)->color), t * 16);
}
