#include <metal_stdlib>
using namespace metal;

kernel void saxpy(device float *y [[buffer(0)]], const device float *x [[buffer(1)]], constant float &a [[buffer(2)]],
                  uint i [[thread_position_in_grid]]) {
    y[i] = a * x[i] + y[i];
}
kernel void paint(texture2d<float, access::write> out [[texture(0)]], texture2d<float> in [[texture(1)]],
                  uint2 p [[thread_position_in_grid]]) {
    out.write(in.read(p).bgra * 0.5 + float4(float2(p) / 64, 0, 0.5), p);
}
struct Vertex {
    float4 position [[attribute(0)]];
    float2 uv [[attribute(1)]];
};
struct Out {
    float4 position [[position]];
    float2 uv;
};
vertex Out quad_vertex(Vertex v [[stage_in]], constant float4 &move [[buffer(1)]]) {
    return {v.position * float4(move.xy, 1, 1) + float4(move.zw, 0, 0), v.uv};
}
fragment float4 quad_fragment(Out in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]],
                              constant float4 &tint [[buffer(0)]]) {
    return t.sample(s, in.uv) * tint;
}
