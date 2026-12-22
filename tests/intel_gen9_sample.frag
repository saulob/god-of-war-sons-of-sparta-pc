#version 450

layout(set = 0, binding = 0) uniform sampler2D atlas;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 target0;

void main() {
    target0 = texture(atlas, uv);
}
