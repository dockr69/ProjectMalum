#version 450
// A block vertex: 32 bytes like Minecraft's. The section's origin comes from the draw's first instance, so direct
// and indirect draws run the same shader.
layout(location = 0) in vec3 position;
layout(location = 1) in vec4 color;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec2 light;
layout(location = 4) in vec4 normal;
layout(set = 0, binding = 0) uniform Frame { mat4 viewProjection; vec4 camera; vec4 fog; vec4 range; } frame;
layout(set = 0, binding = 1) readonly buffer Origins { vec4 origin[]; };
layout(push_constant) uniform Push { uint screen; } push;
layout(location = 0) out vec4 shade;
layout(location = 1) out vec2 at;
layout(location = 2) out float fogging;
void main() {
    if (push.screen != 0u) { // probes: the position is in clip space already
        gl_Position = vec4(position, 1.0);
        shade = color, at = uv, fogging = 0.0;
        return;
    }
    vec3 world = position + origin[gl_InstanceIndex].xyz;
    gl_Position = frame.viewProjection * vec4(world, 1.0);
    float sun = 0.6 + 0.4 * max(dot(normal.xyz, vec3(0.3, 0.9, 0.3)), 0.0);
    shade = vec4(color.rgb * sun * max(light.x, light.y), color.a);
    at = uv;
    fogging = clamp((distance(world.xz, frame.camera.xz) - frame.range.x) / (frame.range.y - frame.range.x), 0.0, 1.0);
}
