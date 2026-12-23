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
