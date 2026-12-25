// SOS-B8SL6N (Windows, 3840 x 2160, v0.2.0, build 1.01): Unity's graphics heap kept its 1080p size while the render
// targets grew. The production patch on synthetic images of both builds, and the log line of a refused allocation.
// --export prints the site and the 4K size for tests/unicorn_graphics_heap.py.
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

#include "abnormal_termination.h"
#include "game_profile.h"
#include "session_outcome.h"
#include "sos_resolution.h"

#define SOS_STRING_(x) #x
#define SOS_STRING(x) SOS_STRING_(x)

namespace {

int g_checks = 0, g_failures = 0;

void Check(bool ok, const std::string& name) {
    ++g_checks;
    if (ok) return;
    ++g_failures;
    std::printf("  [fail] %s\n", name.c_str());
}

constexpr size_t kImageSize = 0x9ab1000;
constexpr uint32_t kGuestHeapLimitMib = 8192;
constexpr int k720p = 1, k4K = 4;

using Bytes = std::vector<unsigned char>;
using Sites = std::span<const SosResolutionSite>;

uint32_t Le32(const unsigned char* at) {
    uint32_t value;
    std::memcpy(&value, at, 4);
    return value;
}

const SosResolutionSite* HeapSite(Sites sites) {
    const SosResolutionSite* found = nullptr;
    for (const SosResolutionSite& site : sites) {
        if (site.kind != SOS_SITE_GRAPHICS_HEAP) continue;
        if (found) return nullptr;
        found = &site;
    }
    return found;
}

void Restore(Bytes& image, Sites sites) {
    for (const SosResolutionSite& site : sites) std::memcpy(&image[site.offset], site.original, site.length);
}

bool Apply(Bytes& image, Sites sites, const SosRenderTarget& target, std::string* why = nullptr) {
    char error[256] = "";
    const bool applied = sos_apply_render_target(image.data(), image.size(), sites.data(), sites.size(), &target, error, sizeof(error));
    if (why) *why = error;
    return applied;
}

SosRenderTarget Target(int resolution, int aspect = 0) {
    return sos_render_target(&sos_resolutions[resolution], &sos_aspect_ratios[aspect]);
}

void TestSizes(const std::string& name, Sites sites, const SosResolutionSite& heap, Bytes& image) {
    for (int r = 0; r < SOS_RESOLUTION_COUNT; ++r) {
        for (int a = 0; a < SOS_ASPECT_COUNT; ++a) {
            const SosRenderTarget target = Target(r, a);
            const std::string label = name + " " + sos_resolutions[r].key + " " + sos_aspect_ratios[a].key;
            const uint64_t growth = sos_budget_growth(&target);
            Restore(image, sites);
            Check(Apply(image, sites, target), label + ": applies");
            const unsigned char* at = &image[heap.offset];
            const uint64_t pro = uint64_t(Le32(at + 4)) << 20;
            Check(Le32(at) == SOS_GRAPHICS_HEAP_MIB, label + ": the size without Pro mode stays");
            Check(pro == (uint64_t(SOS_GRAPHICS_HEAP_MIB) << 20) + growth, label + ": the Pro mode heap takes exactly what the pool grows");
            Check(pro >> 20 == sos_graphics_heap_mib(&target) && pro >> 20 <= kGuestHeapLimitMib, label + ": the reported size, which the game accepts");
            Check(!std::memcmp(at + 8, heap.original + 8, heap.length - 8u), label + ": the settings after the heap stay");
            Check((growth != 0) == (target.neo && long(target.width) * target.height > 1920L * 1080), label + ": only a larger Pro mode target grows");
        }
    }
    const SosRenderTarget four_k = Target(k4K), native = sos_native_render_target();
    Check(four_k.width == 3840 && four_k.height == 2160 && sos_graphics_heap_mib(&four_k) == 2490, name + ": 2490 MiB at the report's 3840 x 2160");
    Check(sos_graphics_heap_mib(&native) == SOS_GRAPHICS_HEAP_MIB, name + ": native keeps 1920 MiB");
}

void TestRefusals(const std::string& name, Sites sites, const SosResolutionSite& heap, Bytes& image) {
    const SosRenderTarget four_k = Target(k4K), hd = Target(k720p);
    std::string why;
    Restore(image, sites);
    const Bytes pristine = image;
    for (size_t i = 0; i < heap.length; ++i) {
        image[heap.offset + i] ^= 0x40;
        const bool refused = !Apply(image, sites, four_k, &why);
        image[heap.offset + i] ^= 0x40;
        Check(refused && why.find("0x9ab0488") != std::string::npos, name + ": another value in byte " + std::to_string(i) + " of the settings is refused");
    }
    Check(image == pristine, name + ": a refused 4K target writes nothing at any site");

    image[heap.offset + 4] ^= 0x40;
    Check(Apply(image, sites, hd), name + ": 720p does not depend on the heap's size");
    Check(Le32(&image[heap.offset + 4]) == (SOS_GRAPHICS_HEAP_MIB ^ 0x40), name + ": and leaves it as it was");
    Restore(image, sites);

    std::vector<SosResolutionSite> without, wrong(sites.begin(), sites.end()), cut = wrong;
    for (const SosResolutionSite& site : sites)
        if (site.kind != SOS_SITE_GRAPHICS_HEAP) without.push_back(site);
    Check(!Apply(image, without, four_k, &why) && why.find("graphics heap") != std::string::npos && image == pristine,
          name + ": 4K without the heap's site is refused and nothing is written");
    Check(Apply(image, without, hd), name + ": 720p applies without it");
    Restore(image, sites);
    wrong[size_t(&heap - sites.data())].original[4] ^= 1;
    Check(!Apply(image, wrong, four_k) && image == pristine, name + ": a site that does not describe a 1920 MiB heap is refused");
    cut[size_t(&heap - sites.data())].length = 7;
    Check(!Apply(image, cut, four_k) && image == pristine, name + ": a site without both sizes is refused");
    Bytes shorter(image.begin(), image.begin() + heap.offset + 4);
    const Bytes before = shorter;
    Check(!Apply(shorter, sites, four_k) && shorter == before, name + ": an image that ends inside the site is refused");
}

void TestBuilds() {
    const Sites reference = sos::SupportedBuilds()[0].resolution_sites;
    for (const sos::GameBuild& build : sos::SupportedBuilds()) {
        const std::string name = build.label;
        const SosResolutionSite* heap = HeapSite(build.resolution_sites);
        const SosResolutionSite* other = HeapSite(reference);
        Check(heap && other, name + ": one graphics heap site");
        if (!heap || !other) continue;
        Check(heap->offset == other->offset && heap->length == other->length && !std::memcmp(heap->original, other->original, heap->length),
              name + ": the site is the same in 1.00 and 1.01");
        Bytes image(kImageSize, 0xCC);
        TestSizes(name, build.resolution_sites, *heap, image);
        TestRefusals(name, build.resolution_sites, *heap, image);
    }
}

std::string Line(unsigned report, uint64_t offset) {
    char out[256] = "";
    return sos_abnormal_termination_line(out, sizeof(out), 0, report, offset, "guest image+0x14180e8 (eboot.bin+0x14180e8)", 3896ull << 20) ? out : "";
}

void TestReportLine() {
    const std::string line = Line(1, SOS_GRAPHICS_HEAP_REPORT);
    Check(line == "abnormal termination reported (0) by guest image+0x14180e8 (eboot.bin+0x14180e8), direct memory in use 3896 MiB: "
                  "the game's graphics heap is full",
          "a refused graphics allocation is named, with its caller and the memory in use: " + line);
    Check(Line(1, SOS_GRAPHICS_HEAP_REPORT + 1).find("graphics heap") == std::string::npos && Line(1, 0).find("graphics heap") == std::string::npos,
          "another caller is not read as a full heap");
    unsigned lines = 0;
    for (unsigned report = 1; report <= 5000; ++report) lines += !Line(report, SOS_GRAPHICS_HEAP_REPORT).empty();
    Check(lines == SOS_ABNORMAL_TERMINATION_LINES, "a session prints a limited number of lines");
    Check(Line(SOS_ABNORMAL_TERMINATION_LINES, 0).ends_with("later reports are not listed"), "the last one says so");
    char tight[24];
    std::memset(tight, 'x', sizeof(tight));
    Check(sos_abnormal_termination_line(tight, 16, 0, 1, 0, "caller", 0) && tight[15] == 0 && tight[16] == 'x', "a short buffer is not overrun");
}

void TestOutcome() {
    std::string log = "Stage: game running started +9000 ms\nRuntime: first present\n";
    for (unsigned i = 1; i <= 5; ++i) log += "Runtime: SystemService: " + Line(i, SOS_GRAPHICS_HEAP_REPORT) + "\n";
    Check(sos::AnalyzeSessionOutcome(log).key != "crash", "the reports alone are not a crash: the game goes on after them");
    log += "CRASH: access violation (0xc0000005) read at 0x2c, flags 0x0\n  fault address: guest image+0x143e699 (eboot.bin+0x143e699)\n";
    Check(sos::AnalyzeSessionOutcome(log).key == "crash", "the reported fault is a crash while playing, not a start-up or driver failure");
}

void TestLoader() {
    std::ifstream in(SOS_STRING(SOS_SOURCE_DIR) "/src/loader.c", std::ios::binary);
    const std::string loader((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t apply = loader.find("sos_apply_render_target(image, size"), grow = loader.find("runtime_memory_set_direct_extra(sos_budget_growth(&render_target))");
    Check(apply != std::string::npos && grow != std::string::npos && apply < grow, "loader: the pool grows for the target that was applied");
    Check(loader.find("site->kind == SOS_SITE_GRAPHICS_HEAP && sos_budget_growth(target)") != std::string::npos,
          "loader: the written size is a volatile value for the red-zone cache");
}

int Export() {
    const SosRenderTarget four_k = Target(k4K);
    const SosResolutionSite* heap = HeapSite(sos::SupportedBuilds()[0].resolution_sites);
    if (!heap) return 1;
    std::printf("GRAPHICS-HEAP|0x%x:", unsigned(heap->offset));
    for (size_t i = 0; i < heap->length; ++i) std::printf("%02x", heap->original[i]);
    std::printf("|%u\n", unsigned(sos_graphics_heap_mib(&four_k)));
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && !std::strcmp(argv[1], "--export")) return Export();
    TestBuilds();
    TestReportLine();
    TestOutcome();
    TestLoader();
    std::printf("sos_b8sl6n: %d checks, %d failures\n", g_checks, g_failures);
    if (!g_failures) Export();
    return g_failures ? 1 : 0;
}
