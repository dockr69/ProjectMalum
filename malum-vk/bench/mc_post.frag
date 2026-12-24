#version 450
// The last full-screen pass: five taps and a vignette.
layout(set = 0, binding = 0) uniform sampler2D scene;
layout(location = 0) out vec4 result;
void main() {
    vec2 size = vec2(textureSize(scene, 0)), uv = gl_FragCoord.xy / size, texel = 1.0 / size;
    vec3 c = texture(scene, uv).rgb * 0.6 + (texture(scene, uv + vec2(texel.x, 0.0)).rgb
           + texture(scene, uv - vec2(texel.x, 0.0)).rgb + texture(scene, uv + vec2(0.0, texel.y)).rgb
           + texture(scene, uv - vec2(0.0, texel.y)).rgb) * 0.1;
    vec2 d = uv - 0.5;
    result = vec4(c * (1.0 - 0.3 * dot(d, d)), 1.0);
}
