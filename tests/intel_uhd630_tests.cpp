// Issue #2 and SOS-FMMSGD (Intel Gen9/Gen9.5, driver 101.x, Vulkan 1.3.215): an access violation reading 0x298 in a
// host DLL under Scheduler::BeginRendering on the Vulkan recorder thread. Checks that a report names the DLL with its
// base, offset and file version and no path, that the Bug Report scrubber keeps that line, that the newest render pass is
// reported with its attachments, whether the driver was still inside it and the active rendering mode, the Intel Gen9
// device and 101 driver policy, classic render pass completeness/compatibility for color, depth, stencil, MRT, MSAA and
// unbound slots, the UHD 630 capability profile, and the production wiring. No window, GPU, launcher or game.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

extern "C" {
#include "crash_guard.h"
}
#include "dcp_rendering_trace.h"
#include "host_module.h"
#include "log_scrubber.h"
#include "video_core/renderer_vulkan/vk_gpu_compat.h"

#define SOS_STRING_(x) #x
#define SOS_STRING(x) SOS_STRING_(x)

namespace {

int g_checks = 0, g_failures = 0;

void Check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) ++g_failures;
    std::printf("%s %s\n", ok ? "[ok]  " : "[fail]", what.c_str());
}

bool Contains(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

std::string Source(const char* path) {
    std::ifstream in(std::string(SOS_STRING(SOS_SOURCE_DIR)) + "/" + path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in), {}}, unix_text;
    for (const char c : text) {
        if (c != '\r') unix_text += c;
    }
    return unix_text;
}

std::string Lower(std::string text) {
    for (char& c : text) c = char(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return text;
}

// A PE image as the driver's would sit in memory: export name, version resource, timestamp.
constexpr uintptr_t kDriverBase = 0x7ffd029d0000ull;
constexpr uint32_t kDriverSize = 0x700000;

struct SyntheticImage {
    std::vector<uint8_t> bytes = std::vector<uint8_t>(0x3000);
    uintptr_t base = kDriverBase;

    template <typename T> T* At(size_t offset) { return reinterpret_cast<T*>(bytes.data() + offset); }
};

// Memory past the synthetic bytes reads as 'A': other mappings follow a real image, so only the parser's own bounds keep
// it inside the image.
int ReadSynthetic(void* context, uintptr_t address, void* out, size_t size) {
    const auto* image = static_cast<const SyntheticImage*>(context);
    if (address < image->base) return 0;
    auto* bytes = static_cast<uint8_t*>(out);
    for (size_t i = 0; i < size; ++i) {
        const uintptr_t at = address - image->base + i;
        bytes[i] = at < image->bytes.size() ? image->bytes[at] : uint8_t('A');
    }
    return 1;
}

SyntheticImage MakeDriverImage(const char* export_name, bool with_version = true) {
    SyntheticImage image;
    auto* dos = image.At<IMAGE_DOS_HEADER>(0);
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 0x80;
    auto* nt = image.At<IMAGE_NT_HEADERS64>(0x80);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt->FileHeader.TimeDateStamp = 0x62a1b2c3;
    nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
    nt->OptionalHeader.SizeOfImage = kDriverSize;
    nt->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT] = {0x1000, sizeof(IMAGE_EXPORT_DIRECTORY)};
    image.At<IMAGE_EXPORT_DIRECTORY>(0x1000)->Name = 0x1100;
    std::memcpy(image.At<char>(0x1100), export_name, std::strlen(export_name) + 1);
    if (!with_version) return image;

    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE] = {0x2000, 0x400};
    const auto directory = [&](size_t offset, uint16_t ids) {
        auto* dir = image.At<IMAGE_RESOURCE_DIRECTORY>(offset);
        dir->NumberOfIdEntries = ids;
        return reinterpret_cast<IMAGE_RESOURCE_DIRECTORY_ENTRY*>(dir + 1);
    };
    auto* root = directory(0x2000, 2);
    root[0].Name = 3; // RT_ICON first: the walk must look for RT_VERSION, not take the first type
    root[0].OffsetToData = 0x80000000u | 0x1c0;
    root[1].Name = 16;
    root[1].OffsetToData = 0x80000000u | 0x40;
    directory(0x21c0, 0);
    auto* names = directory(0x2040, 1);
    names[0].Name = 1;
    names[0].OffsetToData = 0x80000000u | 0x60;
    auto* languages = directory(0x2060, 1);
    languages[0].Name = 0x409;
    languages[0].OffsetToData = 0x80;
    auto* data = image.At<IMAGE_RESOURCE_DATA_ENTRY>(0x2080);
    data->OffsetToData = 0x2100;
    data->Size = 0x5c;
    uint8_t* info = image.At<uint8_t>(0x2100);
    const uint16_t header[3] = {0x5c, 0x34, 0};
    std::memcpy(info, header, sizeof(header));
    const wchar_t key[] = L"VS_VERSION_INFO";
    std::memcpy(info + 6, key, sizeof(key));
    const uint32_t fixed[4] = {0xFEEF04BDu, 0x10000u, (31u << 16) | 0u, (101u << 16) | 2135u};
    std::memcpy(info + 40, fixed, sizeof(fixed));
    return image;
}

std::string Format(const SosHostModule& module, uintptr_t address) {
    char text[256];
    sos_host_module_format(&module, address, text, sizeof(text));
    return text;
}

void TestSyntheticDriverImage() {
    SyntheticImage image = MakeDriverImage("igvk64.dll");
    SosHostModule module{};
    Check(sos_host_module_parse(image.base, ReadSynthetic, &image, &module) == 1, "a 64-bit PE image is read");
    Check(std::string(module.name) == "igvk64.dll", "the DLL is named by its export directory");
    Check(module.base == kDriverBase && module.image_size == kDriverSize && module.timestamp == 0x62a1b2c3,
          "base, image size and link timestamp");
    Check(module.has_version && module.version[0] == 31 && module.version[1] == 0 && module.version[2] == 101 &&
              module.version[3] == 2135,
          "the file version comes from VS_FIXEDFILEINFO (RT_VERSION found after another resource type)");
    const std::string line = Format(module, kDriverBase + 0x5cfab2);
    Check(line == "module=igvk64.dll module_base=0x7ffd029d0000 module_offset=0x5cfab2 module_size=0x700000 "
                  "file_version=31.0.101.2135 timestamp=0x62a1b2c3",
          "issue #2's fault reads as DLL, base, offset, size, file version, timestamp: " + line);

    SyntheticImage pathed = MakeDriverImage("C:\\Users\\chick\\Drivers\\igvk64.dll");
    Check(sos_host_module_parse(pathed.base, ReadSynthetic, &pathed, &module) && std::string(module.name) == "igvk64.dll",
          "a path inside an export name is reduced to the file name");
    SyntheticImage odd = MakeDriverImage("ig vk\"64%.dll");
    Check(sos_host_module_parse(odd.base, ReadSynthetic, &odd, &module) && std::string(module.name) == "ig_vk_64_.dll",
          "characters outside a plain file name are replaced");

    SyntheticImage plain = MakeDriverImage("overlay64.dll", false);
    Check(sos_host_module_parse(plain.base, ReadSynthetic, &plain, &module) && !module.has_version &&
              Contains(Format(module, kDriverBase + 0x10), "file_version=unknown"),
          "a DLL without a version resource says unknown");

    SyntheticImage unnamed = MakeDriverImage("x");
    unnamed.At<IMAGE_EXPORT_DIRECTORY>(0x1000)->Name = kDriverSize + 0x10;
    Check(sos_host_module_parse(unnamed.base, ReadSynthetic, &unnamed, &module) && module.name[0] == 0 &&
              Contains(Format(module, kDriverBase), "module=unnamed "),
          "an export name outside the image is not followed");

    SyntheticImage bad = MakeDriverImage("igvk64.dll");
    bad.At<IMAGE_DOS_HEADER>(0)->e_magic = 0;
    Check(!sos_host_module_parse(bad.base, ReadSynthetic, &bad, &module), "no MZ header: not an image");
    bad = MakeDriverImage("igvk64.dll");
    bad.At<IMAGE_DOS_HEADER>(0)->e_lfanew = 0x7fffffff;
    Check(!sos_host_module_parse(bad.base, ReadSynthetic, &bad, &module), "a far e_lfanew is refused");
    bad = MakeDriverImage("igvk64.dll");
    bad.At<IMAGE_NT_HEADERS64>(0x80)->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR32_MAGIC;
    Check(!sos_host_module_parse(bad.base, ReadSynthetic, &bad, &module), "a 32-bit image is refused");
    bad = MakeDriverImage("igvk64.dll");
    bad.At<IMAGE_RESOURCE_DATA_ENTRY>(0x2080)->OffsetToData = kDriverSize - 4;
    Check(sos_host_module_parse(bad.base, ReadSynthetic, &bad, &module) && !module.has_version,
          "a version resource that leaves the image is ignored, the rest is kept");
}

void TestLoadedDll() {
    const HMODULE kernel = GetModuleHandleA("kernel32.dll");
    const auto function = reinterpret_cast<uintptr_t>(GetProcAddress(kernel, "GetTickCount64"));
    SosHostModule module{};
    Check(kernel && function && sos_host_module_at(function, &module) == 1, "an address in a loaded DLL is found");
    Check(module.base == reinterpret_cast<uintptr_t>(kernel) && Lower(module.name) == "kernel32.dll",
          std::string("the loaded DLL is named and based correctly: ") + module.name);
    Check(module.has_version && module.version[0] >= 6, "the loaded DLL's file version is read from memory");

    std::vector<char> heap(4096);
    Check(!sos_host_module_at(reinterpret_cast<uintptr_t>(heap.data()), &module), "heap memory is no module");
    Check(!sos_host_module_at(0x298, &module), "the fault address of issue #2 is no module");

    char text[512];
    sos_crash_describe_address(text, sizeof(text), function);
    const std::string described = text;
    char offset[32];
    std::snprintf(offset, sizeof(offset), "+0x%llx", static_cast<unsigned long long>(function - module.base));
    Check(Lower(described).rfind("kernel32.dll+", 0) == 0 && Contains(described, offset),
          "a report names the DLL with its offset instead of module+: " + described.substr(0, described.find('\n')));
    Check(Contains(described, "\n  host module: module=") && Contains(described, " module_base=0x") &&
              Contains(described, " module_offset=0x") && Contains(described, " file_version="),
          "and adds the host module line");
    Check(!Contains(described, ":\\") && !Contains(described, "\\Windows"), "with no path");
}

void TestScrubberKeepsModuleLine() {
    sos::PrivateFacts facts;
    facts.user_names = {"chick"};
    facts.machine_names = {"CHICK-PC"};
    const std::string line = "  host module: module=igvk64.dll module_base=0x7ffd029d0000 module_offset=0x5cfab2 "
                             "module_size=0x700000 file_version=31.0.101.2135 timestamp=0x62a1b2c3\n";
    Check(sos::ScrubText(line, facts) == line, "the Bug Report keeps the host module line, file version included");
    const std::string address_like = "  host module: module=overlay64.dll module_base=0x7ffd10000000 "
                                     "module_offset=0x1234 module_size=0x80000 file_version=7.3.4.112 timestamp=0x1\n";
    Check(sos::ScrubText(address_like, facts) == address_like,
          "a file version that looks like an IPv4 address is kept too");
    Check(Contains(sos::ScrubText("peer 10.1.2.3 joined\n", facts), "<ipv4>"), "an address is still scrubbed");
    Check(Contains(sos::ScrubText("remote_api=10.1.2.3\n", facts), "<ipv4>"),
          "only a *_version key exempts a dotted number");
}

void TestRenderingTrace() {
    static std::vector<std::string> lines;
    DcpRendering::Tracker trace{[](const char* line) { lines.emplace_back(line); }};
    char text[256];
    trace.Describe(text, sizeof(text));
    Check(std::string(text) == "no vkCmdBeginRendering recorded", "nothing recorded yet");

    const DcpRendering::Shape bound{.colors = 1, .depth = true, .width = 1280, .height = 720, .layers = 1};
    trace.Begin(bound, 8912);
    trace.End();
    Check(lines.empty(), "a fully bound pass logs nothing");
    trace.Describe(text, sizeof(text));
    Check(std::string(text) == "vkCmdBeginRendering #1 returned on thread 8912: colors=1 unbound_colors=0 depth=yes "
                               "stencil=no null_depth_stencil_view=no area=1280x720 layers=1",
          std::string("a returned pass: ") + text);

    // A depth-only pass with its colour slot unbound (CB_COLOR_CONTROL mode Disable).
    const DcpRendering::Shape depth_only{.colors = 2, .unbound_colors = 0x3, .depth = true, .stencil = true,
                                         .width = 1280, .height = 720, .layers = 1};
    trace.Begin(depth_only, 8912);
    trace.Describe(text, sizeof(text));
    Check(trace.InDriver() && std::string(text) == "vkCmdBeginRendering #2 IN PROGRESS on thread 8912: colors=2 "
                                                   "unbound_colors=0x3 depth=yes stencil=yes "
                                                   "null_depth_stencil_view=no area=1280x720 layers=1",
          std::string("a fault inside the driver names the pass it was given: ") + text);
    trace.End();
    trace.Begin(depth_only, 8912);
    trace.End();
    Check(lines.size() == 1 && lines[0] == "Runtime: first rendering pass with an unbound color attachment: colors=2 "
                                           "unbound_colors=0x3 depth=yes stencil=yes null_depth_stencil_view=no "
                                           "area=1280x720 layers=1 backend=dynamic_rendering",
          "the first pass with an unbound colour attachment is logged once");
    DcpRendering::Tracker classic{[](const char* line) { lines.emplace_back(line); }};
    classic.Begin(depth_only, 8912, {}, true);
    classic.End();
    Check(lines.size() >= 2 && lines.back().ends_with(" backend=classic_render_pass"),
          "the unbound attachment diagnostic identifies the actual classic backend");

    const DcpRendering::Shape widest{.colors = 8, .unbound_colors = 0xa5, .depth = true, .stencil = true,
                                     .null_depth_stencil_view = true, .width = 16384, .height = 16384, .layers = 2048};
    const DcpRendering::Shape back = DcpRendering::Unpack(DcpRendering::Pack(widest));
    Check(back.colors == 8 && back.unbound_colors == 0xa5 && back.depth && back.stencil && back.null_depth_stencil_view &&
              back.width == 16384 && back.height == 16384 && back.layers == 2048,
          "the packed shape keeps every field at the device limits");
    char small[16];
    Check(trace.Describe(small, sizeof(small)) == 15 && small[15] == 0, "a short buffer stays terminated");

    DcpRendering::Details details{.command_buffer = 0x1234};
    details.colors[0] = {.format = 37, .layout = 2, .samples = 1, .clear = true};
    trace.Begin({.colors = 1, .width = 1280, .height = 720, .layers = 1}, 8912, details, true);
    char extended[768];
    trace.Describe(extended, sizeof(extended));
    Check(Contains(extended, "vkCmdBeginRenderPass #4 IN PROGRESS") &&
              Contains(extended, "cmd=0x1234 last_completed=vkCmdBeginRendering") &&
              Contains(extended, "c0=[format=37 layout=2 samples=1 load=clear]"),
          "legacy begin records command buffer, attachment and last completed operation");
    trace.End();
    trace.BeginEnd();
    trace.Describe(extended, sizeof(extended));
    Check(Contains(extended, "vkCmdEndRenderPass #4 IN PROGRESS") &&
              Contains(extended, "last_completed=vkCmdBeginRenderPass"),
          "legacy end is reported independently from legacy begin");
    trace.End();
    trace.Describe(extended, sizeof(extended));
    Check(Contains(extended, "vkCmdEndRenderPass #4 returned") &&
              Contains(extended, "last_completed=vkCmdEndRenderPass"),
          "legacy end completion is reported");
}

void TestUhd630Profile() {
    using namespace Vulkan::GpuCompat;
    // From the issue log: no VK_AMD_shader_explicit_vertex_parameter, no VK_KHR_fragment_shader_barycentric, no
    // VK_AMD_mixed_attachment_samples / VK_NV_framebuffer_mixed_samples, VK_EXT_provoking_vertex enabled.
    const Capabilities uhd630{.vendor_id = 0x8086, .nvidia_proprietary = false, .amd_explicit_vertex_parameter = false,
                              .fragment_shader_barycentric = false, .mixed_depth_samples = false,
                              .provoking_vertex = true};
    const InterpolationRoute route = ChooseInterpolation(uhd630);
    Check(route.interpolation == Interpolation::Fallback && !route.manual_interpolation && route.integer_fix,
          "UHD 630: driver interpolation with the integer fix, no barycentric or AMD path");
    Check(Summary(uhd630) == "GPU: compatibility vendor=0x8086 interpolation=fallback manual_interpolation=off "
                             "integer_fix=on mixed_samples=no provoking_vertex=yes",
          "UHD 630 compatibility line: " + Summary(uhd630));
    const std::uint32_t colors[2] = {1, 1};
    Check(!NeedsMixedSamplesInfo(uhd630.mixed_depth_samples, 1, colors, 2, true, 1),
          "UHD 630: no VkAttachmentSampleCountInfoAMD");
    Check(!PipelineBinariesUsable(false, true, true), "UHD 630 (no VK_KHR_maintenance5): no pipeline binaries");
    Check(!PipelineBinariesUsable(true, false, true) && !PipelineBinariesUsable(true, true, false),
          "an extension without its feature does not enable pipeline binaries");
    Check(PipelineBinariesUsable(true, true, true), "pipeline binaries with maintenance5 and both features");

    constexpr std::uint32_t intel = 0x8086;
    constexpr std::uint32_t v2115 = (101u << 14) | 2115u;
    constexpr std::uint32_t v2135 = (101u << 14) | 2135u;
    constexpr std::uint32_t v2145 = (101u << 14) | 2145u;
    Check(NeedsClassicRenderPass(intel, 0x1912, true, v2115), "HD 530 selects Classic Render Pass on 101.2115");
    Check(NeedsClassicRenderPass(intel, 0x191b, true, v2115), "mobile HD 530 selects the same route");
    Check(NeedsClassicRenderPass(intel, 0x1916, true, v2115), "HD 520 shares the reported fault signature");
    Check(NeedsClassicRenderPass(intel, 0x1902, true, v2115) &&
              NeedsClassicRenderPass(intel, 0x1926, true, v2115) &&
              NeedsClassicRenderPass(intel, 0x1927, true, v2115), "HD 510/540/550 belong to Skylake Gen9");
    Check(NeedsClassicRenderPass(intel, 0x5912, true, v2115) &&
              NeedsClassicRenderPass(intel, 0x591b, true, v2115) &&
              NeedsClassicRenderPass(intel, 0x5916, true, v2145), "HD 610/620/630 belong to Kaby Lake Gen9.5");
    Check(NeedsClassicRenderPass(intel, 0x3e92, true, v2135) &&
              NeedsClassicRenderPass(intel, 0x3e93, true, v2115) &&
              NeedsClassicRenderPass(intel, 0x9b41, true, v2145) &&
              NeedsClassicRenderPass(intel, 0x9bc5, true, v2115), "UHD 610/620/630 cover Coffee and Comet Lake");
    Check(NeedsClassicRenderPass(intel, 0x3184, true, v2115) &&
              NeedsClassicRenderPass(intel, 0x3185, true, v2115), "UHD 600/605 cover Gemini Lake");
    Check(!NeedsClassicRenderPass(intel, 0x1912, false, v2115), "Mesa Intel stays dynamic");
    Check(!NeedsClassicRenderPass(intel, 0x1912, true, 27u << 14), "drivers outside the 101 family stay dynamic");
    Check(!NeedsClassicRenderPass(intel, 0x56a0, true, v2115) &&
              !NeedsClassicRenderPass(intel, 0x9a49, true, v2115),
          "Intel Arc and Iris Xe stay dynamic");
    Check(!NeedsClassicRenderPass(0x10de, 0x1912, true, v2115), "NVIDIA stays dynamic");
    Check(!NeedsClassicRenderPass(0x1002, 0x3e92, true, v2115), "AMD stays dynamic");
    Check(!NeedsClassicRenderPass(0x1002, 0x163f, false, v2115), "Steam Deck stays dynamic");
    Check(!NeedsClassicRenderPass(intel, 0x1234, true, v2115), "an unknown Intel device stays dynamic");
}

void TestClassicPasses() {
    using namespace Vulkan::GpuCompat;
    const auto color = [](std::uint32_t format, std::uint32_t samples, LoadOp load = LoadOp::Load) {
        return ClassicAttachment{.format = format, .samples = samples, .layout = ColorAttachmentOptimal,
                                 .load = load, .store = StoreOp::Store};
    };
    const auto depth = [](std::uint32_t format, std::uint32_t samples, bool stencil) {
        return ClassicAttachment{.format = format, .samples = samples, .layout = DepthStencilAttachmentOptimal,
                                 .load = LoadOp::Clear, .store = StoreOp::Store,
                                 .stencil_layout = DepthStencilAttachmentOptimal,
                                 .stencil_load = stencil ? LoadOp::Clear : LoadOp::DontCare,
                                 .stencil_store = stencil ? StoreOp::Store : StoreOp::DontCare,
                                 .depth_aspect = true, .stencil_aspect = stencil};
    };

    // SOS-FMMSGD: color-only, one attachment, no depth/stencil, 1280x720, one layer.
    ClassicPass report_pass{};
    report_pass.color_count = 1;
    report_pass.colors[0] = color(37, 1, LoadOp::Clear);
    Check(ClassicPassComplete(report_pass), "SOS-FMMSGD color-only pass is representable");
    const ClassicPass compatible = ClassicPassCompatibleOnly(report_pass);
    Check(ClassicPassCompatible(report_pass, compatible), "load/layout differences do not break compatibility");
    Check(!ClassicPassCompatible(report_pass, ClassicPass{}), "an unbound slot is not compatible with a bound one");

    ClassicPass depth_only{};
    depth_only.depth_stencil = depth(126, 1, false);
    Check(ClassicPassComplete(depth_only), "depth-only pass is representable");

    ClassicPass stencil_only{};
    stencil_only.depth_stencil = depth(126, 1, true);
    stencil_only.depth_stencil.depth_aspect = false;
    Check(ClassicPassComplete(stencil_only), "stencil-only pass is representable");

    auto inactive_stencil = depth(130, 1, false);
    PreserveCombinedDepthStencil(inactive_stencil);
    Check(inactive_stencil.load == LoadOp::Clear && inactive_stencil.store == StoreOp::Store &&
              inactive_stencil.stencil_load == LoadOp::Load &&
              inactive_stencil.stencil_store == StoreOp::Store && !inactive_stencil.stencil_aspect,
          "a classic depth clear preserves stencil on a combined image");
    auto inactive_depth = depth(130, 1, true);
    inactive_depth.depth_aspect = false;
    inactive_depth.load = LoadOp::DontCare;
    inactive_depth.store = StoreOp::DontCare;
    PreserveCombinedDepthStencil(inactive_depth);
    Check(inactive_depth.load == LoadOp::Load && inactive_depth.store == StoreOp::Store &&
              inactive_depth.stencil_load == LoadOp::Clear &&
              inactive_depth.stencil_store == StoreOp::Store && !inactive_depth.depth_aspect,
          "a classic stencil clear preserves depth on a combined image");

    ClassicPass color_depth_stencil{};
    color_depth_stencil.color_count = 2;
    color_depth_stencil.colors[0] = color(37, 1);
    color_depth_stencil.colors[1] = color(44, 1);
    color_depth_stencil.depth_stencil = depth(126, 1, true);
    Check(ClassicPassComplete(color_depth_stencil), "two colours with depth and stencil are representable");

    ClassicPass msaa{};
    msaa.color_count = 1;
    msaa.colors[0] = color(37, 4);
    Check(ClassicPassComplete(msaa), "a 4x colour attachment is representable");

    ClassicPass missing_format{};
    missing_format.color_count = 1;
    Check(ClassicPassComplete(missing_format), "an unbound color slot with no view is legal");
    missing_format.colors[0] = color(37, 0);
    Check(!ClassicPassComplete(missing_format), "a bound slot without samples is refused");
    ClassicPass too_many{};
    too_many.color_count = MaxClassicColorAttachments + 1;
    Check(!ClassicPassComplete(too_many), "more than eight colours are refused");

    ClassicPass format_mismatch = report_pass;
    format_mismatch.colors[0].format = 44;
    ClassicPass sample_mismatch = report_pass;
    sample_mismatch.colors[0].samples = 4;
    Check(!ClassicPassCompatible(report_pass, format_mismatch), "format mismatch is incompatible");
    Check(!ClassicPassCompatible(report_pass, sample_mismatch), "sample-count mismatch is incompatible");

    ClassicPass gap{};
    gap.color_count = 5;
    gap.colors[1] = color(37, 1);
    gap.colors[3] = color(44, 1);
    gap.depth_stencil = depth(130, 1, true);
    Check(ClassicPassComplete(gap) && ClassicPassCompatible(gap, ClassicPassCompatibleOnly(gap)),
          "an unbound slot inside an MRT mask compacts to VK_ATTACHMENT_UNUSED");
    const auto indices = MapClassicAttachments(gap);
    Check(indices.colors[0] == UnusedClassicAttachment && indices.colors[1] == 0 &&
              indices.colors[2] == UnusedClassicAttachment && indices.colors[3] == 1 &&
              indices.colors[4] == UnusedClassicAttachment && indices.depth_stencil == 2 &&
              indices.count == 3,
          "MRT holes retain their shader locations and share framebuffer and clear indices");
    gap.colors = {};
    const auto unbound = MapClassicAttachments(gap);
    Check(unbound.colors[0] == UnusedClassicAttachment && unbound.depth_stencil == 0 &&
              unbound.count == 1,
          "when every color slot is unbound the depth stencil view and clear are at index zero");
}

void TestRenderingMode() {
    DcpRendering::SetMode("classic_render_pass");
    DcpRendering::Tracker trace{[](const char*) {}};
    trace.Begin({.colors = 1, .width = 1280, .height = 720, .layers = 1}, 8912);
    trace.End();
    char text[256];
    trace.Describe(text, sizeof(text));
    Check(std::string(text).find("rendering_mode=classic_render_pass") != std::string::npos,
          std::string("the crash summary names the active renderer: ") + text);
    DcpRendering::SetMode(nullptr);
    trace.Describe(text, sizeof(text));
    Check(std::string(text).find("rendering_mode=") == std::string::npos,
          "no mode is printed when none was selected");
}

void TestWiring() {
    const std::string scheduler = Source("gpu/shadps4/video_core/renderer_vulkan/vk_scheduler.cpp");
    const size_t begin = scheduler.find("trace.Begin(RenderingShape(info), Common::GpuTrace::CurrentThreadId(),");
    const size_t call = scheduler.find("cmdbuf.beginRendering(info);", begin);
    const size_t end = scheduler.find("trace.End();", call);
    Check(begin != std::string::npos && call != std::string::npos && end != std::string::npos &&
              call - begin < 180 && end - call < 60,
          "every replayed vkCmdBeginRendering is bracketed by the rendering trace");
    Check(Contains(scheduler, "if (!info.pColorAttachments[i].imageView) {\n            shape.unbound_colors |= 1u << i;"),
          "unbound colour attachments are the ones with a null image view");
    Check(Contains(scheduler, "if (instance.UsesClassicRenderPass())") &&
              Contains(scheduler, "const auto desc = DescribeClassicPass(new_state);") &&
              Contains(scheduler, "GpuCompat::ClassicPassComplete(desc)") &&
              Contains(scheduler, "DeferOperation(") &&
              Contains(scheduler, "cmdbuf.beginRenderPass(info, vk::SubpassContents::eInline);") &&
              Contains(scheduler, "cmdbuf.endRenderPass();"),
          "every representable guest pass uses Classic Render Pass, pairs begin/end and defers framebuffer destruction");
    Check(Contains(scheduler, "clearValueCount = indices.count,") &&
              Contains(scheduler, "views[indices.colors[i]]") &&
              Contains(scheduler, "clears[indices.depth_stencil]") &&
              Contains(scheduler, "GpuCompat::PreserveCombinedDepthStencil(pass.depth_stencil);"),
          "classic clear values cover every bound attachment in framebuffer order");
    Check(Contains(scheduler, "GPU compatibility: Classic Render Pass cannot represent this pass"),
          "an unrepresentable pass is named, not silently sent to the driver");

    const std::string pipeline = Source("gpu/shadps4/video_core/renderer_vulkan/vk_graphics_pipeline.cpp");
    Check(Contains(pipeline, "if (instance.UsesClassicRenderPass())") &&
              Contains(pipeline, "GpuCompat::ClassicPassComplete(pass)") &&
              Contains(pipeline, "classic_pass = instance.GetClassicRenderPass(") &&
              Contains(pipeline, ".pNext = classic_pass ? nullptr : &pipeline_rendering_ci,") &&
              Contains(pipeline, ".renderPass = classic_pass,"),
          "guest pipelines use the classic pass for colour, depth, stencil and MRT state");

    const std::string blit = Source("gpu/shadps4/video_core/texture_cache/blit_helper.cpp");
    Check(Contains(blit, "Vulkan::GpuCompat::ClassicPass pass{};") &&
              Contains(blit, ".renderPass = classic_pass,"),
          "texture-cache blit pipelines are created for the same classic pass as their draw");

    const std::string scene = Source("gpu/shadps4/video_core/renderer_vulkan/vk_scene_resolution.cpp");
    Check(Contains(scene, "if (instance.UsesClassicRenderPass())") &&
              Contains(scene, ".renderPass = classic_pass,") &&
              Contains(scene, "cmd.beginRenderPass("),
          "the depth/stencil scene resample uses the same classic pass");

    const std::string instance = Source("gpu/shadps4/video_core/renderer_vulkan/vk_instance.cpp");
    Check(Contains(instance, "GpuCompat::NeedsClassicRenderPass(") &&
              Contains(instance, "GPU compatibility: Classic Render Pass enabled") &&
              Contains(instance, "DcpRendering::SetMode(classic_render_pass ? \"classic_render_pass\"") &&
              Contains(instance, "createRenderPass2Unique") &&
              Contains(instance, ".attachment = indices.colors[i],"),
          "the device selects the classic path before the first pass and records it in crash diagnostics");

    const std::string guard = Source("src/crash_guard.c");
    size_t uses = 0;
    for (size_t at = guard.find("put_host_module(&text, (uintptr_t)c->Rip);"); at != std::string::npos;
         at = guard.find("put_host_module(&text, (uintptr_t)c->Rip);", at + 1))
        ++uses;
    Check(uses == 2, "both the CRASH report and the first-chance line name the host module of rip");

    const std::string loader = Source("src/loader.c");
    Check(Contains(loader, "fprintf(stderr, \"  rendering: %s\\n\", rendering);") &&
              Contains(loader, "\"Crash: rendering: %s\\n\""),
          "the Windows and Linux crash reports print the newest rendering pass");
    Check(Contains(loader, "    if (gpu_enabled) dcpgpu_crash_trace(\"crash\");\n}"),
          "the Windows crash report prints the GPU trace");

    const std::string thread = Source("gpu/shadps4/common/thread.cpp");
    const size_t windows = thread.find("SetThreadDescription(GetCurrentThread(), UTF8ToUTF16W(name).data());");
    Check(windows != std::string::npos && thread.find("sos_thread_label_set(name);", windows) - windows < 120,
          "host threads such as dcp:VkRecorder are named in crash reports");

    Check(Contains(instance, "GpuCompat::PipelineBinariesUsable("), "the device uses the tested pipeline-binary rule");
    Check(Contains(instance, "GpuCompat::NeedsClassicRenderPass(") &&
              Contains(instance, "return Compat::Evaluate(physical, loader_version, instance_version, request).supported;"),
          "device selection checks the required features and the Intel Gen9 driver policy");
    Check(Contains(instance, "reported.vertex_input_dynamic.vertexInputDynamicState &&") &&
              Contains(instance, ".attachmentFeedbackLoopLayout &&") &&
              Contains(instance, ".attachmentFeedbackLoopDynamicState &&"),
          "optional rendering features are checked before enabling their extensions");
    Check(Contains(Source("CMakeLists.txt"), "src/crash_guard.c src/host_module.c"), "the game links host_module.c");
}

} // namespace

void TestIntelGen9Emulation() {
    using namespace Vulkan::GpuCompat;
    Check(EmulatesIntelGen9("intel-gen9"), "SOS_EMULATE_GPU=intel-gen9 selects the Intel Gen9 profile");
    Check(!EmulatesIntelGen9(nullptr) && !EmulatesIntelGen9("") && !EmulatesIntelGen9("intel") &&
              !EmulatesIntelGen9("intel-gen9x") && !EmulatesIntelGen9("INTEL-GEN9"),
          "an unset or other SOS_EMULATE_GPU value keeps the real device");
    for (const char* name : {"VK_KHR_swapchain", "VK_KHR_push_descriptor", "VK_EXT_vertex_input_dynamic_state",
                             "VK_EXT_provoking_vertex", "VK_EXT_robustness2"}) {
        Check(IntelGen9HasExtension(name), std::string("the Intel Gen9 profile keeps ") + name);
    }
    for (const char* name : {"VK_KHR_fragment_shader_barycentric", "VK_AMD_shader_explicit_vertex_parameter",
                             "VK_EXT_extended_dynamic_state3", "VK_EXT_attachment_feedback_loop_layout",
                             "VK_KHR_pipeline_binary", "VK_KHR_maintenance5", "VK_NV_framebuffer_mixed_samples",
                             "VK_AMD_mixed_attachment_samples"}) {
        Check(!IntelGen9HasExtension(name), std::string("the Intel Gen9 profile drops ") + name);
    }
    using namespace FormatFeature;
    Check((IntelGen9MissingFeatures(15) & (SampledImage | ColorAttachment)) == (SampledImage | ColorAttachment),
          "R8Srgb cannot be sampled or rendered (R8Unorm fallback)");
    Check(IntelGen9MissingFeatures(122) == VertexBuffer, "B10G11R11 loses only its vertex buffer support");
    Check(IntelGen9MissingFeatures(128) == DepthStencilAttachment, "D16UnormS8Uint cannot be a depth attachment");
    Check(!IntelGen9MissingFeatures(37) && !IntelGen9MissingFeatures(126) && !IntelGen9MissingFeatures(129) &&
              !IntelGen9MissingFeatures(130),
          "R8G8B8A8Unorm, D32Sfloat, D24UnormS8Uint and D32SfloatS8Uint keep every feature");
}

int main() {
    TestSyntheticDriverImage();
    TestLoadedDll();
    TestScrubberKeepsModuleLine();
    TestRenderingTrace();
    TestUhd630Profile();
    TestClassicPasses();
    TestRenderingMode();
    TestIntelGen9Emulation();
    TestWiring();
    std::printf("intel-uhd630: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
