// SOS-BXG9UT: the real shader recompiler (GCN -> IR -> SPIR-V) on the interpolation route of each GPU family, with every
// module checked by spirv-val. The Intel Arc 140T (ARL, Mesa ANV on Xe KMD) of the report has neither
// VK_AMD_shader_explicit_vertex_parameter nor VK_KHR_fragment_shader_barycentric (and no shaderFloat64): its fragment
// shaders take the driver-interpolation fallback, which no development or Steam Deck run ever compiled (RTX 4070: native
// barycentrics with manual interpolation; Steam Deck: AMD explicit). Checked here, headless and without a GPU:
//  - a smooth + flat + integer-truncation pixel shader is valid SPIR-V on every route;
//  - the fallback module uses no barycentric or AMD explicit-vertex capability, extension, built-in or decoration that the
//    device does not expose, decorates the flat input Flat, and carries the interpolated-integer fix;
//  - a P10 V_INTERP_MOV_F32 of a smooth attribute is valid on the AMD and barycentric routes, and on the fallback it stops
//    with status 23 naming the shader, after draining the session log (exit flush), never silently.
// The interpolation fixtures run under WSL. The packed vertex fixtures also run on Windows.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif
#include <vector>

#include <spirv/unified1/spirv.hpp11>
#include "common/device_lost.h"
#include "dcp_first_ops.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/fetch_shader.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/specialization.h"
#include "video_core/renderer_vulkan/vk_gpu_compat.h"

// The runtime's optimization toggles (src/runtime_memory.c in the game): none disabled.
extern "C" std::uint64_t runtime_disabled_optimizations;
std::uint64_t runtime_disabled_optimizations = 0;

#ifdef _WIN32
extern "C" FILE* sos_stderr_stream() { return stdout; }
#endif

namespace DcpFirstOps {
Tracker& Global() noexcept {
    static Tracker tracker{};
    return tracker;
}
} // namespace DcpFirstOps

namespace {

int g_checks = 0, g_failures = 0;
std::string g_work;

void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("[fail] %s\n", what.c_str());
    } else {
        std::printf("[ok]   %s\n", what.c_str());
    }
    std::fflush(stdout);
}

bool Has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

// --- Sea Islands encodings (GCN 1.1, the PS4's ISA) ---
constexpr u32 Vintrp(u32 op, u32 vdst, u32 attr, u32 chan, u32 vsrc) {
    return (0x32u << 26) | (vdst << 18) | (op << 16) | (attr << 10) | (chan << 8) | vsrc;
}
constexpr u32 InterpP1(u32 vdst, u32 attr, u32 chan, u32 i_vgpr) { return Vintrp(0, vdst, attr, chan, i_vgpr); }
constexpr u32 InterpP2(u32 vdst, u32 attr, u32 chan, u32 j_vgpr) { return Vintrp(1, vdst, attr, chan, j_vgpr); }
// selector: 0 = P10, 1 = P20, 2 = P0
constexpr u32 InterpMov(u32 vdst, u32 attr, u32 chan, u32 selector) { return Vintrp(2, vdst, attr, chan, selector); }
constexpr u32 Vop1(u32 op, u32 vdst, u32 src_vgpr) { return (0x3Fu << 25) | (vdst << 17) | (op << 9) | (256 + src_vgpr); }
constexpr u32 CvtF32U32(u32 vdst, u32 src) { return Vop1(6, vdst, src); }
constexpr u32 CvtU32F32(u32 vdst, u32 src) { return Vop1(7, vdst, src); }
constexpr u32 ExpMrt0Word0 = (0x3Eu << 26) | (1u << 12) | (1u << 11) | (0u << 4) | 0xFu; // mrt0, xyzw, done, vm
constexpr u32 ExpVgprs(u32 a, u32 b, u32 c, u32 d) { return a | (b << 8) | (c << 16) | (d << 24); }
// target 12 = pos0, 32 = param0; xyzw
constexpr u32 ExpWord0(u32 target, bool done) { return (0x3Eu << 26) | (done ? 1u << 11 : 0u) | (target << 4) | 0xFu; }
constexpr u32 SMovVccHi = 0xBEEB03FFu; // s_mov_b32 vcc_hi, literal (every PS4 shader starts with it)
constexpr u32 SEndPgm = 0xBF810000u;

// v0/v1: I/J of the perspective centre. attr0 smooth (x, y), attr1 flat; v5 is an integer carried as a float and
// truncated (the instanced-object pattern of the interpolated-integer fix).
std::vector<u32> SmoothFlatIntegerShader() {
    return {SMovVccHi, 0,
            InterpP1(2, 0, 0, 0), InterpP2(2, 0, 0, 1),
            InterpP1(3, 0, 1, 0), InterpP2(3, 0, 1, 1),
            InterpMov(4, 1, 0, 2),
            InterpP1(5, 2, 0, 0), InterpP2(5, 2, 0, 1),
            CvtU32F32(5, 5), CvtF32U32(5, 5),
            ExpMrt0Word0, ExpVgprs(2, 3, 4, 5),
            SEndPgm};
}

// The edge of a smooth attribute as a value (P1 - P0): needs per-vertex attributes.
std::vector<u32> PerVertexEdgeShader() {
    return {SMovVccHi, 0,
            InterpP1(2, 0, 0, 0), InterpP2(2, 0, 0, 1),
            InterpMov(3, 0, 0, 0),
            InterpMov(4, 0, 0, 2),
            InterpMov(5, 0, 0, 1),
            ExpMrt0Word0, ExpVgprs(2, 3, 4, 5),
            SEndPgm};
}

struct Route {
    const char* name;
    Vulkan::GpuCompat::Capabilities caps;
    bool float64;
    u32 subgroup;
};

Shader::Profile MakeProfile(const Route& route) {
    const auto interpolation = Vulkan::GpuCompat::ChooseInterpolation(route.caps);
    Shader::Profile profile{};
    profile.max_viewport_width = 16384;
    profile.max_viewport_height = 16384;
    profile.max_shared_memory_size = 65536;
    profile.max_geometry_output_vertices = 256;
    profile.max_geometry_total_output_components = 1024;
    profile.supported_spirv = 0x00010600;
    profile.subgroup_size = route.subgroup;
    profile.support_int8 = true;
    profile.support_int16 = true;
    profile.support_int64 = true;
    profile.support_float16 = true;
    profile.support_float64 = route.float64;
    profile.supports_amd_shader_explicit_vertex_parameter = route.caps.amd_explicit_vertex_parameter;
    profile.supports_fragment_shader_barycentric = route.caps.fragment_shader_barycentric;
    profile.needs_manual_interpolation = interpolation.manual_interpolation;
    profile.needs_integer_interpolation_fix = interpolation.integer_fix;
    profile.supports_shader_stencil_export = true;
    return profile;
}

Shader::RuntimeInfo FragmentRuntime() {
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(Shader::HwStage::Fragment, Shader::SwStage::Fragment);
    runtime.hw.fs.en_flags.persp_center_ena = 1;
    runtime.hw.fs.addr_flags.persp_center_ena = 1;
    runtime.hw.fs.num_inputs = 3;
    runtime.hw.fs.inputs[0].param_index = 0;
    runtime.hw.fs.inputs[1].param_index = 1;
    runtime.hw.fs.inputs[1].is_flat = 1;
    runtime.hw.fs.inputs[2].param_index = 2;
    auto& mrt0 = runtime.hw.fs.color_buffers[0];
    mrt0.data_format = AmdGpu::DataFormat::Format32_32_32_32;
    mrt0.num_format = AmdGpu::NumberFormat::Float;
    mrt0.export_format = AmdGpu::ShaderExportFormat::ABGR_32;
    mrt0.swizzle = {AmdGpu::CompSwizzle::Red, AmdGpu::CompSwizzle::Green, AmdGpu::CompSwizzle::Blue,
                    AmdGpu::CompSwizzle::Alpha};
    runtime.hw.fs.mrt0_export_format = AmdGpu::ShaderExportFormat::ABGR_32;
    runtime.props.num_input_vgprs = 2;
    runtime.props.num_allocated_vgprs = 8;
    return runtime;
}

Shader::RuntimeInfo VertexRuntime() {
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(Shader::HwStage::Vertex, Shader::SwStage::Vertex);
    runtime.props.num_allocated_vgprs = 8;
    return runtime;
}

Shader::RuntimeInfo ComputeRuntime() {
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(Shader::HwStage::Compute, Shader::SwStage::Compute);
    runtime.hw.cs.workgroup_size = {64, 1, 1};
    runtime.props.num_allocated_vgprs = 8;
    return runtime;
}

// v0 is the vertex index: one parameter (interpolated by the pixel shaders above) and the position.
std::vector<u32> VertexShader() {
    return {SMovVccHi, 0, CvtF32U32(1, 0), ExpWord0(32, false), ExpVgprs(1, 1, 1, 1), ExpWord0(12, true),
            ExpVgprs(1, 1, 1, 1), SEndPgm};
}

std::vector<u32> ComputeShader() {
    return {SMovVccHi, 0, CvtF32U32(1, 0), SEndPgm};
}

std::vector<u32> CompileStage(const std::vector<u32>& code, u64 hash, const Shader::Profile& profile,
                              Shader::RuntimeInfo runtime) {
    Shader::Pools pools;
    Shader::Info info{};
    info.hw_stage = runtime.hw_stage;
    info.sw_stage = runtime.sw_stage;
    info.pgm_hash = hash;
    info.pgm_base = reinterpret_cast<VAddr>(code.data());
    const auto program = Shader::TranslateProgram(std::span<const u32>{code}, pools, info, runtime, profile);
    Shader::Backend::Bindings bindings{};
    return Shader::Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings);
}

std::vector<u32> Compile(const std::vector<u32>& code, u64 hash, const Shader::Profile& profile) {
    return CompileStage(code, hash, profile, FragmentRuntime());
}

void TestPackedVertexInputs() {
    const std::vector<u32> code{SMovVccHi, 0, 0xBE802102u, ExpWord0(12, true),
                                ExpVgprs(4, 5, 6, 7), SEndPgm};
    auto runtime = VertexRuntime();
    Shader::Info info{};
    info.hw_stage = runtime.hw_stage;
    info.sw_stage = runtime.sw_stage;
    info.pgm_base = reinterpret_cast<VAddr>(code.data());
    info.pgm_hash = 0x5090000000000001ull;

    Shader::Gcn::FetchShaderSnapshot snapshot{.info = &info, .fetch = Shader::Gcn::FetchShaderData{}};
    snapshot.fetch->attributes.push_back({.semantic = 0, .dest_vgpr = 4, .num_elements = 4});
    AmdGpu::Buffer sharp{};
    sharp.base_address = 16;
    sharp.stride = 20;
    sharp.num_records = 3;
    sharp.num_format = u32(AmdGpu::NumberFormat::Float);
    sharp.dst_sel_x = u32(AmdGpu::CompSwizzle::Red);
    sharp.dst_sel_y = u32(AmdGpu::CompSwizzle::Green);
    sharp.dst_sel_z = u32(AmdGpu::CompSwizzle::Blue);
    sharp.dst_sel_w = u32(AmdGpu::CompSwizzle::Alpha);
    snapshot.buffers.push_back(sharp);
    Shader::Gcn::ScopedFetchShaderSnapshot use_snapshot{snapshot};

    Shader::Profile fallback{};
    fallback.supported_spirv = 0x00010600;
    fallback.unpack_packed_float_vertex_input = true;
    Shader::Pools pools;
    const auto compile = [&](const Shader::Profile& profile, AmdGpu::DataFormat format,
                             const char* name, bool expect_decode) {
        snapshot.buffers[0].data_format = u32(format);
        const auto program = Shader::TranslateProgram(code, pools, info, runtime, profile);
        const Shader::StageSpecialization spec{info, runtime, profile, {}};
        Check(spec.vs_attribs.size() == 1 &&
                  spec.vs_attribs[0].unpack_packed_float == expect_decode,
              std::string(name) + " specializes on packed decoding");
        Shader::Backend::Bindings bindings{};
        const auto words = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings);
        unsigned extracts = 0;
        bool requires_float16 = false;
        for (size_t i = 5; i < words.size();) {
            const u32 count = words[i] >> 16;
            if (!count || count > words.size() - i) break;
            const auto opcode = spv::Op(words[i] & 0xffffu);
            extracts += opcode == spv::Op::OpBitFieldUExtract;
            requires_float16 |= opcode == spv::Op::OpCapability && count == 2 &&
                                words[i + 1] == u32(spv::Capability::Float16);
            i += count;
        }
        Check(!words.empty() && extracts == (expect_decode ? 3u : 0u) && !requires_float16,
              std::string(name) + " has the expected vertex decode without Float16");
        std::ofstream out(std::filesystem::path(g_work) / (std::string(name) + ".spv"),
                          std::ios::binary);
        out.write(reinterpret_cast<const char*>(words.data()),
                  std::streamsize(words.size() * sizeof(u32)));
        Check(bool(out), std::string(name) + " wrote SPIR-V");
        return spec.vs_attribs;
    };
    auto native = fallback;
    native.unpack_packed_float_vertex_input = false;
    const auto packed = AmdGpu::DataFormat::Format10_11_11;
    const auto decoded = compile(fallback, packed, "packed_fallback", true);
    const auto ordinary = compile(fallback, AmdGpu::DataFormat::Format32_32_32, "ordinary_float",
                                  false);
    Check(decoded != ordinary, "same numeric class cannot reuse the packed shader permutation");
    compile(fallback, AmdGpu::DataFormat::Format11_11_10, "packed_remapped", true);
    compile(native, packed, "packed_native", false);
}

#ifndef _WIN32
int Run(const std::string& command, std::string* output) {
    const std::string out_file = g_work + "/cmd.txt";
    const int status = std::system((command + " > '" + out_file + "' 2>&1").c_str());
    if (output) {
        std::ifstream in(out_file);
        std::stringstream text;
        text << in.rdbuf();
        *output = text.str();
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

struct Module {
    bool valid = false;
    std::string text;
    std::string errors;
};

Module Validate(const std::vector<u32>& words, const std::string& name) {
    Module module;
    const std::string path = g_work + "/" + name + ".spv";
    {
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(words.data()), std::streamsize(words.size() * sizeof(u32)));
    }
    module.valid = !words.empty() && Run("spirv-val --target-env vulkan1.3 '" + path + "'", &module.errors) == 0;
    Run("spirv-dis --raw-id '" + path + "'", &module.text);
    return module;
}

const Route kRoutes[] = {
    {"Steam Deck (RADV, AMD explicit vertex parameter)",
     {.vendor_id = 0x1002, .amd_explicit_vertex_parameter = true, .mixed_depth_samples = true, .provoking_vertex = true},
     true, 64},
    {"NVIDIA RTX (native barycentrics, manual interpolation)",
     {.vendor_id = 0x10de, .nvidia_proprietary = true, .fragment_shader_barycentric = true, .mixed_depth_samples = true,
      .provoking_vertex = true},
     true, 32},
    {"Intel Xe2 ANV (native barycentrics, driver interpolation)",
     {.vendor_id = 0x8086, .fragment_shader_barycentric = true, .provoking_vertex = true}, false, 32},
    // SOS-BXG9UT: no AMD explicit, no KHR barycentrics, no mixed samples, provoking vertex; also no shaderFloat64.
    // Issue #6 is the same device: tests/intel_arc_linux_tests.cpp derives these capabilities from its log.
    {"Intel Arc 140T ARL (fallback, SOS-BXG9UT, issue #6)", {.vendor_id = 0x8086, .provoking_vertex = true}, false, 32},
};
constexpr size_t FallbackRoute = 3;

const char* const kNotOnArl[] = {"FragmentBarycentricKHR", "SPV_KHR_fragment_shader_barycentric", "BaryCoordKHR",
                                 "BaryCoordNoPerspKHR", "PerVertexKHR", "SPV_AMD_shader_explicit_vertex_parameter",
                                 "ExplicitInterpAMD", "InterpolateAtVertexAMD", "BaryCoordSmoothAMD",
                                 "BaryCoordPullModelAMD", "Float64"};

void TestVertexAndComputeOnEveryRoute() {
    for (size_t r = 0; r < std::size(kRoutes); ++r) {
        const Route& route = kRoutes[r];
        const auto profile = MakeProfile(route);
        const Module vertex =
            Validate(CompileStage(VertexShader(), 0x5070000000000001ull + r, profile, VertexRuntime()), "vs_" + std::to_string(r));
        Check(vertex.valid && Has(vertex.text, "OpEntryPoint Vertex"),
              std::string(route.name) + ": vertex shader passes spirv-val" + (vertex.valid ? "" : ("\n" + vertex.errors)));
        const Module compute = Validate(CompileStage(ComputeShader(), 0x5080000000000001ull + r, profile, ComputeRuntime()),
                                        "cs_" + std::to_string(r));
        Check(compute.valid && Has(compute.text, "OpEntryPoint GLCompute") && Has(compute.text, "LocalSize 64 1 1"),
              std::string(route.name) + ": compute shader passes spirv-val" + (compute.valid ? "" : ("\n" + compute.errors)));
        if (r == FallbackRoute) {
            for (const char* banned : kNotOnArl) {
                Check(!Has(vertex.text, banned) && !Has(compute.text, banned),
                      std::string("ARL vertex and compute modules have no ") + banned);
            }
        }
    }
}

void TestSmoothFlatIntegerOnEveryRoute() {
    const auto code = SmoothFlatIntegerShader();
    for (size_t r = 0; r < std::size(kRoutes); ++r) {
        const Route& route = kRoutes[r];
        const auto profile = MakeProfile(route);
        const auto words = Compile(code, 0x5050000000000001ull + r, profile);
        const Module module = Validate(words, "smooth_flat_" + std::to_string(r));
        Check(module.valid, std::string(route.name) + ": smooth/flat/integer pixel shader passes spirv-val" +
                                (module.valid ? "" : ("\n" + module.errors)));
        const bool fix = Vulkan::GpuCompat::ChooseInterpolation(route.caps).integer_fix;
        // 1 + 2^-16 (shader_recompiler/ir/passes/interpolated_integer.h)
        const bool nudged = Has(module.text, "1.00001526");
        Check(nudged == fix, std::string(route.name) + ": interpolated-integer fix " + (fix ? "applied" : "absent"));
        if (r == FallbackRoute) {
            for (const char* banned : kNotOnArl) {
                Check(!Has(module.text, banned),
                      std::string("fallback module has no ") + banned + " (the ARL device lacks it)");
            }
            Check(Has(module.text, "Decorate") && Has(module.text, " Flat"),
                  "fallback: the flat input is decorated Flat (driver flat interpolation, provoking vertex)");
        }
    }
}

void TestPerVertexEdgeNeedsPerVertexRoutes() {
    const auto code = PerVertexEdgeShader();
    for (size_t r = 0; r < FallbackRoute; ++r) {
        const auto words = Compile(code, 0x5060000000000001ull + r, MakeProfile(kRoutes[r]));
        const Module module = Validate(words, "edge_" + std::to_string(r));
        Check(module.valid, std::string(kRoutes[r].name) + ": a P10/P20 V_INTERP_MOV_F32 compiles to valid SPIR-V" +
                                (module.valid ? "" : ("\n" + module.errors)));
    }
}

// The fallback cannot express P10/P20: it stops, with status 23, after naming the shader and draining the log.
int EdgeChild() {
    Common::DeviceLost::Global().SetExitFlush([] {
        std::fputs("Test: exit flush ran\n", stderr);
        std::fflush(stderr);
    });
    (void)Compile(PerVertexEdgeShader(), 0x00000000BADC0DE5ull, MakeProfile(kRoutes[FallbackRoute]));
    return 3;
}

void TestFallbackStopsWithAName(const std::string& self) {
    std::string output;
    const int status = Run("'" + self + "' --edge-child", &output);
    Check(status == 23, "fallback: a P10 V_INTERP_MOV_F32 of a smooth attribute ends with status 23 (" +
                            std::to_string(status) + ")");
    Check(Has(output, "V_INTERP_MOV_F32 P10 of smooth attribute 0 in shader 0x00000000badc0de5 needs per-vertex attributes"),
          "fallback: the stop names the instruction, the attribute and the shader");
    const size_t stop = output.find("STOP: GPU library assertion failed");
    const size_t flushed = output.find("Test: exit flush ran");
    Check(stop != std::string::npos && flushed != std::string::npos && stop < flushed,
          "fallback: the session log is drained after the stop line");
    Check(Has(output, "GPU trace: summary: GPU assertion failed; last event: compile fragment shader 0x00000000badc0de5"),
          "fallback: the GPU trace names the shader being compiled");
    Check(Has(output, "Runtime: first shader translation started: fragment shader 0x00000000badc0de5"),
          "fallback: the first-operation line names the shader in translation");
}
#endif

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    if (argc != 2 || !std::filesystem::is_directory(argv[1])) return 2;
    g_work = argv[1];
    TestPackedVertexInputs();
#else
    const std::string self = argc > 0 ? argv[0] : "interpolation_fallback_spirv_tests";
    if (argc == 2 && std::string{argv[1]} == "--edge-child") {
        return EdgeChild();
    }
    char work[] = "/tmp/sos-interp-XXXXXX";
    if (!mkdtemp(work)) return 2;
    g_work = work;
    std::string version;
    if (Run("spirv-val --version", &version) != 0) {
        std::printf("spirv-val is not installed: not applicable\n");
        return 77;
    }
    TestSmoothFlatIntegerOnEveryRoute();
    TestVertexAndComputeOnEveryRoute();
    TestPerVertexEdgeNeedsPerVertexRoutes();
    TestFallbackStopsWithAName(self);
    TestPackedVertexInputs();
    for (const char* name : {"packed_fallback", "ordinary_float", "packed_remapped", "packed_native"}) {
        std::string errors;
        Check(Run("spirv-val --target-env vulkan1.3 '" + g_work + "/" + name + ".spv'", &errors) == 0,
              std::string(name) + " passes spirv-val\n" + errors);
    }
    for (const auto& entry : std::filesystem::directory_iterator(g_work)) {
        if (!std::filesystem::is_regular_file(entry.symlink_status())) return 2;
        std::filesystem::remove(entry.path());
    }
    std::filesystem::remove(g_work);
#endif
    std::printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
