// SPDX-License-Identifier: GPL-2.0-or-later
// The check that Vulkan can run the renderer, and the usable devices' names for the launcher's Graphics card row.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>

#include <fmt/format.h>

#include "common/types.h"
#include "dcp_renderer.h"
#include "dcp_settings.h"
#include "gpu_probe_answer.h"
#include "video_core/renderer_vulkan/vk_compat_device.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_platform.h"

namespace {

struct VulkanProblem {
    std::string cause;
    std::string advice;
};

int MillisecondsSince(std::chrono::steady_clock::time_point& since) {
    const auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - since).count();
    since = now;
    return int(elapsed);
}

// The renderer's own requirements, asked without its assertions, which end the process with no word to the player.
// Each device is judged by the same negotiation the renderer runs (Vulkan 1.3, 1.2 or 1.1 with fallbacks).
// `found` also takes the usable cards' names and how long each step took.
std::optional<VulkanProblem> FindVulkanProblem(const Vulkan::Compat::Request& request,
                                               sos::gpu_probe::Answer* found = nullptr) {
    using namespace Vulkan;
    auto step = std::chrono::steady_clock::now();
    static std::unique_ptr<vk::detail::DynamicLoader> loader;
    if (!loader || !loader->success()) {
        loader = std::make_unique<vk::detail::DynamicLoader>();
    }
    if (!loader->success()) {
        return VulkanProblem{"Vulkan is not installed on this system.",
                             "Install your graphics driver's Vulkan support and try again."};
    }
    VULKAN_HPP_DEFAULT_DISPATCHER.init(loader->getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr"));
    u32 version = VK_API_VERSION_1_0;
    if (VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateInstanceVersion) {
        const auto [result, value] = vk::enumerateInstanceVersion();
        if (result == vk::Result::eSuccess) {
            version = value;
        }
    }
    const u32 major = VK_VERSION_MAJOR(MinimumVulkanApiVersion), minor = VK_VERSION_MINOR(MinimumVulkanApiVersion);
    if (version < MinimumVulkanApiVersion) {
        return VulkanProblem{fmt::format("This system's Vulkan runtime supports only {}.{}, but Vulkan {}.{} or newer "
                                         "is required.",
                                         VK_VERSION_MAJOR(version), VK_VERSION_MINOR(version), major, minor),
                             "Update your graphics driver and Vulkan runtime, and try again."};
    }
    const VulkanProblem no_driver{"No Vulkan graphics driver was found.",
                                  "Install or update your graphics driver and try again."};
    if (found) {
        found->loader_ms = MillisecondsSince(step);
    }
    // Every profile's structures may be queried up to 1.3; each device is then judged at its own version.
    const u32 instance_version = std::min<u32>(version, TargetVulkanApiVersion);
    auto [result, instance] = CreateProbeInstance(instance_version);
    if (found) {
        found->instance_ms = MillisecondsSince(step);
    }
    if (result == vk::Result::eErrorIncompatibleDriver) {
        return no_driver;
    }
    if (result != vk::Result::eSuccess) {
        return VulkanProblem{fmt::format("Vulkan could not be started ({}).", vk::to_string(result)),
                             "Update your graphics driver and try again."};
    }
    const auto [devices_result, devices] = instance->enumeratePhysicalDevices();
    if (devices_result != vk::Result::eSuccess || devices.empty()) {
        return no_driver;
    }
    bool any_usable = false;
    std::string first_missing;
    for (const auto& device : devices) {
        VulkanCompat::DeviceInfo info = Compat::QueryDeviceInfo(device, version, instance_version);
        info.instance_version = VulkanCompat::InstanceApiFor(request.profile, version);
        const VulkanCompat::Decision decision = VulkanCompat::Negotiate(info, request.profile, request.overrides);
        if (!decision.supported) {
            if (first_missing.empty()) {
                first_missing = VulkanCompat::Join(decision.missing);
            }
            continue;
        }
        any_usable = true;
        if (!found) {
            break;
        }
        const auto properties = device.getProperties();
        const std::string name = properties.deviceName.data();
        if (std::ranges::find(found->names, name) == found->names.end()) {
            found->names.push_back(name);
        }
    }
    if (found) {
        found->devices_ms = MillisecondsSince(step);
    }
    if (!any_usable) {
        return VulkanProblem{fmt::format("No graphics card here supports Vulkan {}.{} or newer with the features the "
                                         "game needs{}{}.",
                                         major, minor, first_missing.empty() ? "" : " (missing: ",
                                         first_missing.empty() ? "" : first_missing + ")"),
                             "Update your graphics driver and try again."};
    }
    return std::nullopt;
}

bool g_vulkan_usable = false;

// A success is remembered; a failure is asked again, as the player may install a driver and press Play again.
std::optional<VulkanProblem> CheckVulkan() {
    if (g_vulkan_usable) {
        return std::nullopt;
    }
    auto problem = FindVulkanProblem(Vulkan::Compat::RequestFor(VulkanCompat::Profile::Auto));
    g_vulkan_usable = !problem;
    return problem;
}

} // namespace

extern "C" int dcp_check_vulkan(char* cause, size_t cause_size, char* advice, size_t advice_size) {
    const auto problem = CheckVulkan();
    if (!problem) {
        return 1;
    }
    std::printf("Graphics: %s %s\n", problem->cause.c_str(), problem->advice.c_str());
    std::snprintf(cause, cause_size, "%s", problem->cause.c_str());
    std::snprintf(advice, advice_size, "%s", problem->advice.c_str());
    return 0;
}

// SOS_VULKAN_PROFILE or SOS_VULKAN_FALLBACKS asked for something this system cannot run while automatic negotiation
// can: the renderer starts on Vulkan to report the forced level instead of switching to another renderer.
extern "C" int dcp_vulkan_profile_blocks(void) {
    const Vulkan::Compat::Request forced = Vulkan::Compat::RequestFor(VulkanCompat::Profile::Auto);
    if (!forced.development || !FindVulkanProblem(forced)) {
        return 0;
    }
    return FindVulkanProblem(Vulkan::Compat::Request{}) ? 0 : 1;
}

// The launcher's probe process already asked: the UI thread does not load the driver to ask again.
extern "C" void dcp_accept_vulkan_probe(void) {
    g_vulkan_usable = true;
}

extern "C" int dcp_gpu_probe_child(const char* token) {
    const std::filesystem::path file = sos::gpu_probe::ResultFile(token ? token : "");
    if (file.empty()) {
        return 2;
    }
    sos::gpu_probe::Answer answer;
    const auto problem = FindVulkanProblem(Vulkan::Compat::RequestFor(VulkanCompat::Profile::Auto), &answer);
    answer.usable = !problem;
    if (problem) {
        answer.names.clear();
        answer.cause = problem->cause;
        answer.advice = problem->advice;
    }
    std::filesystem::path part = file;
    part += ".part";
    {
        std::ofstream out(part, std::ios::binary | std::ios::trunc);
        out << sos::gpu_probe::FormatAnswer(answer);
        if (!out.flush()) {
            return 2;
        }
    }
    std::error_code ec;
    std::filesystem::rename(part, file, ec);
    return ec ? 2 : 0;
}

// Vulkan stops the start only when the player's Renderer setting needs it.
extern "C" int dcp_check_renderer(const char* settings_file, char* cause, size_t cause_size,
                                  char* advice, size_t advice_size) {
    DcpSettings::Values values;
    DcpSettings::Read(settings_file ? settings_file : "", values);
    switch (DcpRenderer::Choice(values.renderer.load())) {
    case DcpRenderer::OpenGL:
    case DcpRenderer::Direct3D11:
        return 1;
    case DcpRenderer::Auto:
        dcp_check_vulkan(cause, cause_size, advice, advice_size);
        return 1;
    default:
        return dcp_check_vulkan(cause, cause_size, advice, advice_size);
    }
}
