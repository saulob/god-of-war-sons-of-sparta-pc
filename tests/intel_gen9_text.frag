#version 450

layout(push_constant) uniform Push {
    vec4 rect;
    vec4 color;
    float depth;
} push;

layout(set = 0, binding = 0) uniform sampler2D atlas;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 target0;

void main() {
    target0 = vec4(push.color.rgb, push.color.a * texture(atlas, uv).r);
}
