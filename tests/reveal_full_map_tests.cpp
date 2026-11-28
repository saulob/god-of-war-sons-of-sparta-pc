#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string_view>
#include <vector>

#include "build_images.h"
#include "controller_prompts.h"
#include "game_profile.h"
#include "sos_cheat_patch.h"
#include "sos_hermes_unlock.h"
#include "sos_pit_unlock.h"
#include "sos_reveal_full_map.h"
#include "sos_reveal_map_points.h"
#include "sos_skip_intro.h"

namespace {

constexpr std::string_view kEnabled = "enabled";
constexpr std::string_view kFingerprintMismatch = "unavailable (build fingerprint mismatch)";
constexpr std::string_view kInstructionMismatch = "unavailable (original map instruction differs)";

constexpr struct {
    const char* key;
    uint64_t size;
    std::array<size_t, 3> offsets;
    size_t last_method;
    size_t valid_tile;
    std::array<size_t, 5> point_hooks;
} kBuilds[] = {
    {"CUSA57767-1.00", 168044704, {0x4da65c8, 0x4dbfaba, 0x4f84480}, 0x4f841f0, 0x4d987f0,
     {0x4c2a840, 0x4c2b180, 0x4d8af40, 0x47dc0b9, 0x47dc1b9}},
    {"CUSA57767-1.01", 168046032, {0x4dade58, 0x4dc736a, 0x4f8c5e0}, 0x4f8c350, 0x4da0080,
     {0x4c31090, 0x4c319d0, 0x4d924d0, 0x47e1349, 0x47e1449}},
};

int checks = 0;
int failures = 0;

bool Check(bool ok, const char* message) {
    ++checks;
    if (!ok) {
        ++failures;
        std::printf("  [fail] %s\n", message);
    }
    return ok;
}

std::vector<uint8_t> ReadImage(const std::filesystem::path& path, uint64_t size) {
    std::ifstream file(path, std::ios::binary);
    char magic[8];
    uint64_t mapped_size;
    if (!file.read(magic, sizeof(magic)) || std::memcmp(magic, "SOSBOOT1", sizeof(magic)) != 0 ||
        !file.read(reinterpret_cast<char*>(&mapped_size), sizeof(mapped_size)) || mapped_size != size)
        return {};
    file.seekg(-static_cast<std::streamoff>(size), std::ios::end);
    if (file.tellg() < 16) return {};
    std::vector<uint8_t> image(size + SOS_SKIP_INTRO_STUB_BYTES + SOS_PROMPT_HOOK_STUB_BYTES + SOS_REVEAL_MAP_POINT_STUB_BYTES);
    if (!file.read(reinterpret_cast<char*>(image.data()), static_cast<std::streamsize>(size))) return {};
    return image;
}

void TestPointHooks(const auto& build, std::vector<uint8_t>& image, std::vector<uint8_t>& expected) {
    const size_t start = image.size() - SOS_REVEAL_MAP_POINT_STUB_BYTES;
    const auto install = [&](uint8_t* stub, size_t capacity) {
        return std::string_view(sos_reveal_map_points_install(image.data(), build.size, build.key, stub, capacity));
    };
    expected = image;
    Check(install(image.data(), SOS_REVEAL_MAP_POINT_STUB_BYTES) == "unavailable (stub space)" &&
          install(image.data() + start, SOS_REVEAL_MAP_POINT_STUB_BYTES - 1) == "unavailable (stub space)" &&
          image == expected, "marker hooks refuse overlapping or short stub space without touching the image");
    const size_t last = build.point_hooks.back();
    image[last] ^= 1;
    const auto refused = install(image.data() + start, SOS_REVEAL_MAP_POINT_STUB_BYTES);
    const bool foreign = image[last] == (expected[last] ^ 1);
    image[last] = expected[last];
    Check(refused == "unavailable (marker fingerprint mismatch)" && foreign && image == expected,
          "a conflicting marker instruction leaves all hooks and the existing terrain patch untouched");

    if (!Check(install(image.data() + start, SOS_REVEAL_MAP_POINT_STUB_BYTES) == "enabled",
               "all marker hooks install on the real image after the terrain patch")) return;
    for (size_t i = 0; i < build.point_hooks.size(); ++i) {
        const size_t site = build.point_hooks[i], stub = start + i * SOS_CHEAT_STUB_SIZE;
        const auto rel = static_cast<int32_t>(static_cast<int64_t>(stub) - static_cast<int64_t>(site) - 5);
        expected[site] = 0xe9;
        std::memcpy(expected.data() + site + 1, &rel, sizeof(rel));
        if (i < 3) expected[site + 5] = 0xcc;
        Check(image[stub] == 0x48, "marker hook has a prepared red-zone-preserving stub");
    }
    Check(std::equal(expected.begin(), expected.begin() + start, image.begin()),
          "marker install changes only the five verified instructions");
}

void TestBuild(const auto& build, const char* other_key) {
    const auto boot = sos_test::ReportImage(SOS_SOURCE_DIR, build.key, "Reveal Full Map instructions and patch interactions");
    sos_test::ReportContract(build.key, "Off and unsupported images do not require game data");
    Check(std::string_view(sos_reveal_full_map_apply(nullptr, 0, build.key, false)) == "off", "Off does not access the image");
    Check(sos_reveal_full_map_apply(nullptr, build.size, build.key, true) == kFingerprintMismatch, "On needs a mapped image");
    if (!boot.found()) return;
    const auto original = ReadImage(boot.path, build.size);
    if (!Check(!original.empty(), "read the verified build's boot image")) return;
    auto image = original;
    const auto apply = [&](bool enabled = true) {
        return std::string_view(sos_reveal_full_map_apply(image.data(), build.size, build.key, enabled));
    };
    Check(apply(false) == "off" && image == original, "Off leaves the whole image unchanged");
    Check(sos_reveal_full_map_apply(image.data(), build.size, other_key, true) == kFingerprintMismatch &&
          sos_reveal_full_map_apply(image.data(), build.size - 1, build.key, true) == kFingerprintMismatch &&
          image == original, "wrong build and image size are refused without writes");

    const size_t last = build.offsets.back();
    image[last] ^= 1;
    const auto instruction_result = apply();
    const bool preserved_instruction = image[last] == (original[last] ^ 1);
    image[last] = original[last];
    Check(instruction_result == kInstructionMismatch && preserved_instruction && image == original,
          "an incompatible third instruction leaves every edit and the conflicting byte untouched");

    image[build.last_method] ^= 1;
    const auto fingerprint_result = apply();
    const bool preserved_context = image[build.last_method] == (original[build.last_method] ^ 1);
    image[build.last_method] = original[build.last_method];
    Check(fingerprint_result == kFingerprintMismatch && preserved_context && image == original,
          "a third method fingerprint mismatch leaves every edit and the conflicting byte untouched");
    image[build.valid_tile] ^= 1;
    const auto tile_result = apply();
    const bool preserved_target = image[build.valid_tile] == (original[build.valid_tile] ^ 1);
    image[build.valid_tile] = original[build.valid_tile];
    Check(tile_result == kFingerprintMismatch && preserved_target && image == original,
          "an unrecognized tile validation method leaves the image untouched");

    char message[240];
    Check(sos_controller_prompts_apply(image.data(), build.size, build.key, SOS_PROMPTS_XBOX, message, sizeof(message)) ==
              SOS_PROMPTS_XBOX, "Xbox controller prompts apply before Reveal Full Map");
    Check(sos_skip_intro_apply(image.data(), build.size, build.key, image.data() + build.size, SOS_SKIP_INTRO_STUB_BYTES,
                               message, sizeof(message)), "Skip Intro applies before Reveal Full Map");
    Check(sos_hermes_unlock_apply(image.data(), build.size, build.key, message, sizeof(message)),
          "Hermes Mode early unlock applies before Reveal Full Map");

    auto expected = image;
    constexpr uint8_t cover[] = {0x31, 0xd2, 0x90, 0x90};
    constexpr uint8_t report[] = {0xb8, 0x01, 0, 0, 0};
    const auto relative = static_cast<int32_t>(static_cast<int64_t>(build.valid_tile) - static_cast<int64_t>(last) - 5);
    std::copy(std::begin(cover), std::end(cover), expected.begin() + build.offsets[0]);
    std::copy(std::begin(report), std::end(report), expected.begin() + build.offsets[1]);
    expected[last] = 0xe9;
    std::memcpy(expected.data() + last + 1, &relative, sizeof(relative));
    Check(apply() == kEnabled && image == expected, "On applies only the three presentation instructions");
    Check(sos_pit_unlock_verify(image.data(), build.size, sos_pit_unlock_site(build.key), nullptr),
          "The Pit early unlock still verifies after Reveal Full Map");
    const SosCheatBuild* cheats = sos_cheat_build(build.key);
    for (int i = 0; i < SOS_CHEAT_SITE_COUNT; ++i) {
        Check(sos_cheat_site_verify(image.data(), build.size, cheats, i, nullptr),
              "the F10 cheat method and its instruction still verify after Reveal Full Map");
    }
    const auto profiles = sos::SupportedBuilds();
    const auto profile = std::find_if(profiles.begin(), profiles.end(), [&](const auto& candidate) {
        return std::string_view(candidate.folder) == build.key;
    });
    if (Check(profile != profiles.end() && !profile->resolution_sites.empty(), "the build has resolution and Ultrawide patch sites")) {
        for (const auto& site : profile->resolution_sites) {
            Check(std::memcmp(image.data() + site.offset, site.original, site.length) == 0,
                  "a resolution or Ultrawide instruction retains its original bytes");
        }
    }
    Check(apply() == kInstructionMismatch && image == expected, "a second installation preserves the patched image");

    image = original;
    const SosPromptHook* prompt = sos_controller_prompts_hook(build.key);
    uint8_t* stub = image.data() + build.size + SOS_SKIP_INTRO_STUB_BYTES;
    if (Check(prompt && sos_prompt_hook_install(image.data(), build.size, build.key, stub, SOS_PROMPT_HOOK_STUB_BYTES,
                                               message, sizeof(message)), "Automatic controller prompts install on a separate image")) {
        const auto* hook = image.data() + prompt->method;
        const std::vector<uint8_t> installed(hook, hook + prompt->length);
        Check(apply() == kEnabled && std::equal(installed.begin(), installed.end(), hook),
              "Reveal Full Map preserves the installed Automatic controller prompt hook");
        TestPointHooks(build, image, expected);
    }
}

} // namespace

int main() {
    Check(std::string_view(sos_reveal_full_map_apply(nullptr, 0, nullptr, true)) == "unavailable (unsupported build)",
          "unknown build is unavailable");
    TestBuild(kBuilds[0], kBuilds[1].key);
    TestBuild(kBuilds[1], kBuilds[0].key);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
