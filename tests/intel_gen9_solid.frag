#version 450

layout(push_constant) uniform Push {
    vec4 rect;
    vec4 color;
    float depth;
} push;

layout(location = 0) out vec4 target0;
layout(location = 1) out vec4 target1;

void main() {
    target0 = push.color;
    target1 = push.color.bgra;
}
