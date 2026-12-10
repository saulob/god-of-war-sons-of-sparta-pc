#version 450

// One screen-covering triangle whose vertices have different W, so perspective-correct and linear
// interpolation differ. The values match Interpolation* in intel_gen9_render_gpu_tests.cpp.
layout(location = 0) out vec4 smooth_uv_alpha;
layout(location = 1) out vec4 flat_ids;
layout(location = 2) out vec4 linear_value;
layout(location = 3) out vec4 integer_value;

const vec2 kNdc[3] = vec2[](vec2(-1.0, -1.0), vec2(3.0, -1.0), vec2(-1.0, 3.0));
const float kW[3] = float[](1.0, 2.0, 4.0);
const vec4 kUvAlpha[3] = vec4[](vec4(0.0, 0.0, 0.0, 1.0), vec4(1.0, 0.0, 0.0, 0.0), vec4(0.0, 1.0, 0.0, 0.5));
const vec4 kFlat[3] = vec4[](vec4(10.0, 100.0, 0.0, 0.0), vec4(20.0, 200.0, 0.0, 0.0), vec4(30.0, 300.0, 0.0, 0.0));
const float kLinear[3] = float[](0.0, 64.0, 32.0);

void main() {
    const int i = gl_VertexIndex;
    gl_Position = vec4(kNdc[i] * kW[i], 0.0, kW[i]);
    smooth_uv_alpha = kUvAlpha[i];
    flat_ids = kFlat[i];
    linear_value = vec4(kLinear[i]);
    integer_value = vec4(7.0);
}
