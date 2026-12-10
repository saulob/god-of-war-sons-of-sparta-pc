#version 450

layout(location = 0) flat in vec4 value;
layout(location = 0) out vec4 target0;

void main() {
    target0 = value;
}
