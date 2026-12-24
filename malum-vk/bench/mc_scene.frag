#version 450
layout(constant_id = 0) const bool CUTOUT = false;
layout(set = 0, binding = 0) uniform Frame { mat4 viewProjection; vec4 camera; vec4 fog; vec4 range; } frame;
layout(set = 0, binding = 2) uniform sampler2D atlas;
layout(location = 0) in vec4 shade;
layout(location = 1) in vec2 at;
layout(location = 2) in float fogging;
layout(location = 0) out vec4 result;
void main() {
    vec4 c = texture(atlas, at) * shade;
    if (CUTOUT && c.a < 0.5) discard;
    result = vec4(mix(c.rgb, frame.fog.rgb, fogging), c.a);
}
