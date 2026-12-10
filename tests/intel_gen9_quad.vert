#version 450

layout(push_constant) uniform Push {
    vec4 rect;
    vec4 color;
    float depth;
} push;

layout(location = 0) out vec2 uv;

void main() {
    const vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    uv = corner;
    gl_Position = vec4(mix(push.rect.xy, push.rect.zw, corner), push.depth, 1.0);
}
