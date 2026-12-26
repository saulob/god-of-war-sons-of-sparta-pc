// SPDX-License-Identifier: GPL-2.0-or-later
// The loading indicator on a Vulkan device: the production overlay, swapchain, startup video watch and, on Android, the
// activity's surface and background handling, read back pixel by pixel. No window or activity.
//   startup_overlay_present intro|skip [passes]   (passes: the render pass path of a Vulkan 1.1 device)
#define SOS_ONLINE_OVERLAY_NO_MAIN
#define SOS_OVERLAY_REAL_VULKAN
#include "online_overlay_tests.cpp"

#include <algorithm>
#include <future>
#include <memory>

#include "dcp_background.h"
#include "dcp_startup_watch.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_compat_device.h"
#include "video_core/renderer_vulkan/vk_swapchain.h"
#ifdef __ANDROID__
#include <media/NdkImageReader.h>

#include "aaudio_sink.h"
#include "dcpgpu.h"
#include "game_surface.h"
#include "vulkan_driver.h"
#endif

extern "C" {
#ifdef _WIN32
FILE* sos_stderr_stream(void) { return stdout; }
#endif
void runtime_history_note(const char*, const char*, std::uint64_t) {}
void sos_startup_phase(const char*) {}
void sos_startup_profile_end() {}
#ifdef __ANDROID__
void dcp_log(const char*, ...) {}
void runtime_log_exit_request(const char*, int, std::uintptr_t) {}
void runtime_android_exit(int status) { std::exit(status ? status : 1); }
void dcp_log_block(const char*) {}
// The trophy chime the overlay links; nothing is played here.
DcpAudioSink* dcp_aaudio_open_buffered(int, int, int, char*, size_t) { return nullptr; }
void dcp_aaudio_flush(DcpAudioSink*) {}
void dcp_aaudio_put(DcpAudioSink*, const void*, size_t) {}
int dcp_aaudio_playing(DcpAudioSink*) { return 0; }
int runtime_is_cancelled() { return 0; }
void runtime_pad_android_menu_state(int, std::uint32_t*, std::uint8_t*, std::uint8_t*) {}
void runtime_pad_android_release() {}
void dcp_adpf_set_background(int) {}
int dcp_game_boot_request_exit() { return 0; }
int dcp_game_background_blocked() { return 0; }
int dcpgpu_request_close() { return 0; }
#endif
#if defined(__aarch64__)
void guest_cpu_invalidate_code(std::uint64_t, std::uint64_t) {}
#endif
}

#ifndef __ANDROID__
namespace Frontend {
WindowSDL::WindowSDL(s32 width_, s32 height_, const char*, GraphicsApi) : width{width_}, height{height_} {
    window_info.type = WindowSystemType::Headless;
}
WindowSDL::~WindowSDL() = default;
} // namespace Frontend

namespace Vulkan {
vk::SurfaceKHR CreateSurface(vk::Instance instance, const Frontend::WindowSDL&) {
    const auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
        VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(instance, "vkCreateHeadlessSurfaceEXT"));
    const VkHeadlessSurfaceCreateInfoEXT info{.sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT, .pNext = nullptr, .flags = 0};
    VkSurfaceKHR surface{};
    if (!create || create(instance, &info, nullptr, &surface) != VK_SUCCESS) std::exit(3);
    return surface;
}
} // namespace Vulkan
#endif

namespace {

using Clock = std::chrono::steady_clock;

struct Box {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool Empty() const { return x1 <= x0; }
    int Width() const { return x1 - x0; }
    int Height() const { return y1 - y0; }
};

struct Shot {
    int w = 0, h = 0;
    std::vector<std::uint32_t> px; // R in the low byte

    static bool Lit(std::uint32_t c) { return (c & 0xff) > 8 || ((c >> 8) & 0xff) > 8 || ((c >> 16) & 0xff) > 8; }
    Box Drawn() const {
        Box b{w, h, 0, 0};
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (Lit(px[std::size_t(y) * w + x])) {
                    b = {std::min(b.x0, x), std::min(b.y0, y), std::max(b.x1, x + 1), std::max(b.y1, y + 1)};
                }
            }
        }
        return b.x1 > b.x0 ? b : Box{};
    }
    bool Blank() const { return !px.empty() && Drawn().Empty(); }
    bool SpinnerDot() const {
        return std::any_of(px.begin(), px.end(), [](std::uint32_t c) {
            return (c & 0xff) > 245 && ((c >> 8) & 0xff) > 245 && ((c >> 16) & 0xff) > 245;
        });
    }
    // The indicator panel whole in the top left corner of the picture.
    bool Indicator() const {
        const Box b = Drawn();
        return !b.Empty() && b.x0 < w / 8 && b.y0 < h / 8 && b.x1 < w * 7 / 8 && b.y1 < h / 4 && SpinnerDot();
    }
};

#ifdef __ANDROID__
// The APK's bundled Turnip through the launcher's loader; an explicit selection never falls back to the system driver.
PFN_vkGetInstanceProcAddr LoadTurnip(const char* dir) {
    dcp_driver_selection selection{};
    selection.request = "turnip";
    selection.hook_dir = std::getenv("SOS_TURNIP_HOOKS");
    selection.bundled.dir = dir;
    selection.bundled.library = std::getenv("SOS_TURNIP_LIBRARY");
    selection.bundled.name = "bundled Turnip";
    selection.bundled.id = std::getenv("SOS_TURNIP_ID");
    selection.bundled.family = "turnip";
    selection.bundled.generations = std::getenv("SOS_TURNIP_GENERATIONS");
    selection.bundled.min_api = std::atoi(std::getenv("SOS_TURNIP_MIN_API"));
    char message[512] = "";
    (void)dcp_vulkan_driver_configure(&selection, message, sizeof(message));
    const auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dcp_vulkan_driver_gipa(message, sizeof(message)));
    if (!gipa) {
        std::printf("[fail] Turnip did not load: %s\n", message);
        std::exit(1);
    }
    return gipa;
}
#endif

struct Gpu {
    vk::detail::DynamicLoader loader;
    Vulkan::Instance info;
    std::unique_ptr<Vulkan::Compat::Runtime> compat;
    vk::CommandPool pool;
    vk::CommandBuffer cmd;
    vk::Fence fence;
    vk::Semaphore unused;
    vk::Buffer readback;
    vk::DeviceMemory readback_memory;
    void* mapped = nullptr;
    std::size_t capacity = 0;
    bool surfaces = false;

    const char* Create(bool render_passes) {
        auto gipa = loader.getProcAddress<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
#ifdef __ANDROID__
        const char* const turnip = std::getenv("SOS_TURNIP_DIR");
        if (turnip) gipa = LoadTurnip(turnip);
#endif
        if (!gipa) return "no Vulkan loader";
        VULKAN_HPP_DEFAULT_DISPATCHER.init(gipa);
        const u32 loader_version = Vulkan::Compat::LoaderVersion();
        const u32 instance_version = std::min<u32>(loader_version, VK_API_VERSION_1_3);
        std::vector<const char*> wanted;
#ifdef __ANDROID__
        wanted = {VK_KHR_SURFACE_EXTENSION_NAME, "VK_KHR_android_surface"};
        surfaces = true;
#else
        for (const auto& extension : vk::enumerateInstanceExtensionProperties().value) {
            if (!std::strcmp(extension.extensionName, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME)) surfaces = true;
            // ImGui loads the surface functions along with the ones it draws with.
            if (!std::strcmp(extension.extensionName, VK_KHR_SURFACE_EXTENSION_NAME)) wanted.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
        }
        if (surfaces) wanted.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
#endif
        const vk::ApplicationInfo app{.pApplicationName = "sos-startup-overlay-present", .apiVersion = instance_version};
        const auto [instance_result, instance] = vk::createInstance(
            {.pApplicationInfo = &app, .enabledExtensionCount = u32(wanted.size()), .ppEnabledExtensionNames = wanted.data()});
        if (instance_result != vk::Result::eSuccess) return "no Vulkan instance";
        VULKAN_HPP_DEFAULT_DISPATCHER.init(instance);
        info.instance = instance;
        for (const vk::PhysicalDevice physical : instance.enumeratePhysicalDevices().value) {
            if (!info.physical || physical.getProperties().deviceType != vk::PhysicalDeviceType::eCpu) info.physical = physical;
        }
        if (!info.physical) return "no Vulkan device";
#ifdef __ANDROID__
        if (turnip) {
            const auto chain = info.physical.getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDriverProperties>();
            const auto& driver = chain.get<vk::PhysicalDeviceDriverProperties>();
            std::printf("driver %s %s\n", driver.driverName.data(), driver.driverInfo.data());
            if (driver.driverID != vk::DriverId::eMesaTurnip) {
                std::printf("[fail] the loaded driver is not Turnip\n");
                std::exit(1);
            }
        }
#endif
        Vulkan::Compat::Request request{};
        if (render_passes) {
            request.profile = VulkanCompat::Profile::Vulkan11;
            request.overrides = {.render_pass = true, .legacy_sync = true, .descriptor_sets = true};
        }
        const auto decision = Vulkan::Compat::Evaluate(info.physical, loader_version, instance_version, request);
        if (!decision.supported) {
            for (const std::string& missing : decision.missing) std::printf("renderer requirement missing: %s\n", missing.c_str());
#ifdef __ANDROID__
            return "the device cannot run the renderer profile";
#else
            std::printf("this device runs the overlay only; the renderer itself needs more\n");
#endif
        }
        const auto families = info.physical.getQueueFamilyProperties();
        for (u32 i = 0; i < families.size(); ++i) {
            if (families[i].queueFlags & vk::QueueFlagBits::eGraphics) {
                info.family = i;
                break;
            }
        }
        // The profile's extensions the device has; as the renderer does, push descriptors and the swapchain on top.
        const auto available = info.physical.enumerateDeviceExtensionProperties().value;
        std::vector<std::string> wanted_extensions = decision.extensions;
        wanted_extensions.insert(wanted_extensions.end(), {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_SWAPCHAIN_EXTENSION_NAME});
        std::sort(wanted_extensions.begin(), wanted_extensions.end());
        wanted_extensions.erase(std::unique(wanted_extensions.begin(), wanted_extensions.end()), wanted_extensions.end());
        std::vector<const char*> extensions;
        for (const std::string& name : wanted_extensions) {
            if (std::any_of(available.begin(), available.end(), [&](const auto& found) { return name == found.extensionName.data(); })) {
                extensions.push_back(name.c_str());
            }
        }
        vk::PhysicalDeviceFeatures2 base{};
        vk::PhysicalDeviceTimelineSemaphoreFeatures timeline{.timelineSemaphore = true};
        vk::PhysicalDeviceDynamicRenderingFeatures rendering{.dynamicRendering = true};
        vk::PhysicalDeviceSynchronization2Features sync2{.synchronization2 = true};
        void** tail = &base.pNext;
        const auto add = [&](auto& next) {
            *tail = &next;
            tail = &next.pNext;
        };
        const auto features = info.physical.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceTimelineSemaphoreFeatures>();
        if (features.get<vk::PhysicalDeviceTimelineSemaphoreFeatures>().timelineSemaphore) add(timeline);
        if (decision.rendering != VulkanCompat::RenderingPath::RenderPass) add(rendering);
        if (decision.sync != VulkanCompat::SyncPath::Legacy) add(sync2);
        const float priority = 1.0f;
        const vk::DeviceQueueCreateInfo queue{.queueFamilyIndex = info.family, .queueCount = 1, .pQueuePriorities = &priority};
        const auto [device_result, device] = info.physical.createDevice({.pNext = &base,
                                                                        .queueCreateInfoCount = 1,
                                                                        .pQueueCreateInfos = &queue,
                                                                        .enabledExtensionCount = u32(extensions.size()),
                                                                        .ppEnabledExtensionNames = extensions.data()});
        if (device_result != vk::Result::eSuccess) return "no Vulkan device creation";
        VULKAN_HPP_DEFAULT_DISPATCHER.init(device);
        info.device = device;
        info.api_version = decision.api_version;
        compat = std::make_unique<Vulkan::Compat::Runtime>(decision, device, VulkanCompat::Sync::StageSupport{});
#ifndef __ANDROID__
        if (!decision.supported) { // the check also asks for timeline semaphores, which drawing never calls
            const auto uncalled = +[] { std::abort(); };
            auto& d = VULKAN_HPP_DEFAULT_DISPATCHER;
            d.vkGetSemaphoreCounterValueKHR = reinterpret_cast<PFN_vkGetSemaphoreCounterValueKHR>(uncalled);
            d.vkWaitSemaphoresKHR = reinterpret_cast<PFN_vkWaitSemaphoresKHR>(uncalled);
            d.vkSignalSemaphoreKHR = reinterpret_cast<PFN_vkSignalSemaphoreKHR>(uncalled);
        }
#endif
        std::string error;
        if (!compat->Install(&error)) {
            std::printf("[fail] the compatibility layer did not install: %s\n", error.c_str());
            std::exit(1);
        }
        info.queue = device.getQueue(info.family, 0);
        pool = device.createCommandPool({.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer, .queueFamilyIndex = info.family}).value;
        cmd = device.allocateCommandBuffers({.commandPool = pool, .commandBufferCount = 1}).value.front();
        fence = device.createFence({}).value;
        if (render_passes && decision.rendering != VulkanCompat::RenderingPath::RenderPass) return "no render pass profile";
        std::printf("device %s, Vulkan %u.%u profile, %s\n", info.physical.getProperties().deviceName.data(),
                    VK_API_VERSION_MAJOR(info.api_version), VK_API_VERSION_MINOR(info.api_version),
                    decision.rendering == VulkanCompat::RenderingPath::RenderPass ? "render passes" : "dynamic rendering");
        return nullptr;
    }

    u32 MemoryType(u32 bits, vk::MemoryPropertyFlags flags) const {
        const auto memory = info.physical.getMemoryProperties();
        for (u32 i = 0; i < memory.memoryTypeCount; ++i) {
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
        }
        std::exit(4);
    }

    void Reserve(std::size_t bytes) {
        if (bytes <= capacity) return;
        if (readback) {
            info.device.destroyBuffer(readback);
            info.device.freeMemory(readback_memory);
        }
        readback = info.device.createBuffer({.size = bytes, .usage = vk::BufferUsageFlagBits::eTransferDst}).value;
        const auto needs = info.device.getBufferMemoryRequirements(readback);
        readback_memory = info.device
                              .allocateMemory({.allocationSize = needs.size,
                                               .memoryTypeIndex = MemoryType(needs.memoryTypeBits, vk::MemoryPropertyFlagBits::eHostVisible |
                                                                                                       vk::MemoryPropertyFlagBits::eHostCoherent)})
                              .value;
        (void)info.device.bindBufferMemory(readback, readback_memory, 0);
        mapped = info.device.mapMemory(readback_memory, 0, VK_WHOLE_SIZE).value;
        capacity = bytes;
    }

    // Black, then the overlay as the presenter draws it, then the pixels into the readback buffer.
    void Record(vk::Image image, vk::ImageView view, vk::Extent2D extent, vk::Extent2D display, u32 transform,
                vk::ImageLayout final_layout) {
        Reserve(std::size_t(extent.width) * extent.height * 4);
        (void)cmd.begin(vk::CommandBufferBeginInfo{.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        const vk::ImageSubresourceRange range{.aspectMask = vk::ImageAspectFlagBits::eColor, .levelCount = 1, .layerCount = 1};
        const auto barrier = [&](vk::ImageLayout from, vk::ImageLayout to) {
            cmd.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands, vk::PipelineStageFlagBits::eAllCommands, {}, {}, {},
                                vk::ImageMemoryBarrier{.srcAccessMask = vk::AccessFlagBits::eMemoryWrite,
                                                       .dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
                                                       .oldLayout = from,
                                                       .newLayout = to,
                                                       .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                       .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                                       .image = image,
                                                       .subresourceRange = range});
        };
        barrier(vk::ImageLayout::eUndefined, vk::ImageLayout::eTransferDstOptimal);
        cmd.clearColorImage(image, vk::ImageLayout::eTransferDstOptimal,
                            vk::ClearColorValue{std::array<float, 4>{0.0f, 0.0f, 0.0f, 1.0f}}, range);
        barrier(vk::ImageLayout::eTransferDstOptimal, vk::ImageLayout::eColorAttachmentOptimal);
        if (DcpOverlay::Visible()) DcpOverlay::Render(cmd, view, extent, display, transform);
        barrier(vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eTransferSrcOptimal);
        cmd.copyImageToBuffer(image, vk::ImageLayout::eTransferSrcOptimal, readback,
                              vk::BufferImageCopy{.imageSubresource = {.aspectMask = vk::ImageAspectFlagBits::eColor, .layerCount = 1},
                                                  .imageExtent = {extent.width, extent.height, 1}});
        barrier(vk::ImageLayout::eTransferSrcOptimal, final_layout);
        (void)cmd.end();
    }

    Shot Read(vk::Extent2D extent, vk::Format format) const {
        Shot shot{int(extent.width), int(extent.height), {}};
        const auto* data = static_cast<const std::uint32_t*>(mapped);
        shot.px.assign(data, data + std::size_t(extent.width) * extent.height);
        if (format == vk::Format::eB8G8R8A8Unorm) {
            for (auto& c : shot.px) c = (c & 0xff00ff00u) | ((c & 0xff) << 16) | ((c >> 16) & 0xff);
        }
        return shot;
    }

    void Wait() {
        (void)info.device.waitForFences(fence, true, 5'000'000'000ull);
        (void)info.device.resetFences(fence);
    }

    // An image of no swapchain, for a pre-rotation a headless surface never reports.
    Shot Offscreen(vk::Extent2D extent, vk::Extent2D display, u32 transform) {
        const vk::Format format = vk::Format::eR8G8B8A8Unorm;
        const vk::Image image =
            info.device
                .createImage({.imageType = vk::ImageType::e2D,
                              .format = format,
                              .extent = {extent.width, extent.height, 1},
                              .mipLevels = 1,
                              .arrayLayers = 1,
                              .usage = vk::ImageUsageFlagBits::eColorAttachment | vk::ImageUsageFlagBits::eTransferSrc |
                                       vk::ImageUsageFlagBits::eTransferDst})
                .value;
        const auto needs = info.device.getImageMemoryRequirements(image);
        const vk::DeviceMemory memory =
            info.device
                .allocateMemory({.allocationSize = needs.size,
                                 .memoryTypeIndex = MemoryType(needs.memoryTypeBits, vk::MemoryPropertyFlagBits::eDeviceLocal)})
                .value;
        (void)info.device.bindImageMemory(image, memory, 0);
        const vk::ImageView view =
            info.device
                .createImageView({.image = image,
                                  .viewType = vk::ImageViewType::e2D,
                                  .format = format,
                                  .subresourceRange = {.aspectMask = vk::ImageAspectFlagBits::eColor, .levelCount = 1, .layerCount = 1}})
                .value;
        Record(image, view, extent, display, transform, vk::ImageLayout::eGeneral);
        (void)info.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd}, fence);
        Wait();
        const Shot shot = Read(extent, format);
        info.device.destroyImageView(view);
        info.device.destroyImage(image);
        info.device.freeMemory(memory);
        return shot;
    }
};

#ifdef __ANDROID__
// The activity's surface: a real ANativeWindow whose pictures this program receives as the display would.
struct Surface {
    AImageReader* reader = nullptr;
    ANativeWindow* window = nullptr;
    Surface(int width, int height) {
        if (AImageReader_newWithUsage(width, height, AIMAGE_FORMAT_RGBA_8888, AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, 5, &reader) != AMEDIA_OK ||
            AImageReader_getWindow(reader, &window) != AMEDIA_OK) {
            std::exit(5);
        }
    }
    ~Surface() { AImageReader_delete(reader); }
    Shot Latest() {
        AImage* image = nullptr;
        for (int i = 0; i < 200 && AImageReader_acquireLatestImage(reader, &image) != AMEDIA_OK; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (!image) return {};
        std::int32_t width = 0, height = 0, stride = 0;
        std::uint8_t* data = nullptr;
        int length = 0;
        AImage_getWidth(image, &width);
        AImage_getHeight(image, &height);
        AImage_getPlaneRowStride(image, 0, &stride);
        AImage_getPlaneData(image, 0, &data, &length);
        Shot shot{width, height, std::vector<std::uint32_t>(std::size_t(width) * height)};
        for (int y = 0; y < height; ++y) std::memcpy(shot.px.data() + std::size_t(y) * width, data + std::size_t(y) * stride, std::size_t(width) * 4);
        AImage_delete(image);
        return shot;
    }
};
#endif

// What Presenter::Present and the VideoOut redraw do around the production swapchain.
struct Screen {
    Gpu& gpu;
    Frontend::WindowSDL& window;
    Vulkan::Swapchain* swapchain;
    DcpPresent::PresentGate gate{};
    Shot shot{};
    int offscreen_width = 1280, offscreen_height = 720;

    bool Present(bool title_frame = false) {
        if (!swapchain) {
            const vk::Extent2D size{u32(offscreen_width), u32(offscreen_height)};
            shot = gpu.Offscreen(size, size, DcpPresent::kTransformIdentity);
            sos_startup_overlay_presented(1, title_frame);
            return true;
        }
#ifdef __ANDROID__
        window.PollEvents();
        if (swapchain->SurfaceReplaced()) swapchain->ReleaseSurface();
#endif
        const bool check = gate.Suspended() || swapchain->NeedsRecreation();
        const auto step = gate.Update({window.Visibility(), u32(std::max(window.GetWidth(), 0)), u32(std::max(window.GetHeight(), 0)),
                                       check && !swapchain->SurfaceHasArea()});
        if (step.recreate) swapchain->RequestRecreation();
        if (!step.present) return false;
#ifdef __ANDROID__
        const bool resized = window.GetWidth() != swapchain->GetWidth() || window.GetHeight() != swapchain->GetHeight();
#else
        const bool resized = false; // Resize() recreates
#endif
        if ((resized || swapchain->NeedsRecreation()) && !swapchain->Recreate(Width(), Height())) return false;
        if (!swapchain->AcquireNextImage()) return false;
        const vk::Extent2D extent = swapchain->GetExtent();
        gpu.Record(swapchain->Image(), swapchain->ImageView(), extent, swapchain->GetDisplayExtent(),
                   static_cast<u32>(swapchain->GetTransform()), vk::ImageLayout::ePresentSrcKHR);
        const vk::Semaphore wait = swapchain->GetImageAcquiredSemaphore();
        const vk::Semaphore signal = swapchain->GetPresentReadySemaphore();
        const vk::PipelineStageFlags stage = vk::PipelineStageFlagBits::eAllCommands;
        (void)gpu.info.queue.submit(vk::SubmitInfo{.waitSemaphoreCount = 1,
                                                   .pWaitSemaphores = &wait,
                                                   .pWaitDstStageMask = &stage,
                                                   .commandBufferCount = 1,
                                                   .pCommandBuffers = &gpu.cmd,
                                                   .signalSemaphoreCount = 1,
                                                   .pSignalSemaphores = &signal},
                                    gpu.fence);
        const bool presented = swapchain->Present();
        gpu.Wait();
        sos_startup_overlay_presented(presented, title_frame);
        shot = gpu.Read(extent, swapchain->GetSurfaceFormat().format);
        return presented;
    }

    int Width() const { return swapchain ? window.GetWidth() : offscreen_width; }
    int Height() const { return swapchain ? window.GetHeight() : offscreen_height; }

    struct Stall {
        int due = 0, presented = 0, without_indicator = 0, longest_miss = 0;
        std::chrono::duration<double, std::milli> cost{};
        bool Shown() const { return presented > 0 && without_indicator == 0 && longest_miss <= 1; }
    };
    // No new game frame for `vblanks`: the redraws of videoout/driver.cpp, asked at every vblank of a display of `hz`.
    // The time is simulated, so the redraws asked for do not depend on how fast this device draws and reads back.
    Stall WithoutFrames(int hz, int vblanks) {
        const auto period = std::chrono::nanoseconds(1'000'000'000 / hz);
        Clock::duration now{}, last{};
        Stall stall;
        int missed = 0;
        const auto start = Clock::now();
        for (int vblank = 0; vblank < vblanks; ++vblank) {
            now += period;
            if (DcpBackground::Paused() ||
                !DcpPresent::RedrawsLiveOverlay(true, DcpOverlay::CapturesInput() || sos_startup_overlay_visible(), now - last)) {
                continue;
            }
            last = now;
            ++stall.due;
            if (Present()) {
                ++stall.presented;
                stall.without_indicator += !shot.Indicator();
                missed = 0;
            } else {
                stall.longest_miss = std::max(stall.longest_miss, ++missed); // a recreated swapchain may miss one
            }
        }
        stall.cost = Clock::now() - start;
        return stall;
    }

    bool Animates() {
        if (!Present()) return false;
        const Shot before = shot;
        std::this_thread::sleep_for(std::chrono::milliseconds(230));
        if (!Present() || before.px.size() != shot.px.size()) return false;
        const Box panel = before.Drawn();
        int inside = 0, outside = 0;
        for (int y = 0; y < before.h; ++y) {
            for (int x = 0; x < before.w; ++x) {
                const std::size_t at = std::size_t(y) * before.w + x;
                if (before.px[at] != shot.px[at]) ++(x >= panel.x0 && x < panel.x1 && y >= panel.y0 && y < panel.y1 ? inside : outside);
            }
        }
        return inside > 0 && outside == 0;
    }
};

const char* g_mode = "";

void Expect(bool ok, const std::string& what) {
    Check(ok, (std::string(g_mode) + ": " + what).c_str());
}

void ExpectIndicator(Screen& screen, const std::string& when) {
    const bool shown = screen.Present() && screen.shot.Indicator();
    const Box box = screen.shot.Drawn();
    Expect(shown, "the indicator is on screen " + when + " (drawn " + std::to_string(box.x0) + "," + std::to_string(box.y0) + " to " +
                      std::to_string(box.x1) + "," + std::to_string(box.y1) + " of " + std::to_string(screen.shot.w) + "x" +
                      std::to_string(screen.shot.h) + ")");
}

void ExpectNothing(Screen& screen, const std::string& when) {
    Expect(screen.Present() && screen.shot.Blank(), "nothing is drawn " + when);
}

int Run(bool skip_intro, bool render_passes) {
    g_mode = skip_intro ? "Skip Intro on" : "Skip Intro off";
    Gpu gpu;
    if (const char* why = gpu.Create(render_passes)) {
        std::printf("SKIPPED: %s\n", why);
        return 77;
    }
#ifdef __ANDROID__
    auto first = std::make_unique<Surface>(1280, 720);
    Expect(dcp_game_surface_set(first->window) == 0, "the activity publishes its surface");
#endif
    Frontend::WindowSDL window{1280, 720, "startup overlay", Frontend::GraphicsApi::Vulkan};
    std::unique_ptr<Vulkan::Swapchain> swapchain;
    if (gpu.surfaces) swapchain = std::make_unique<Vulkan::Swapchain>(gpu.info, window);
    Screen screen{gpu, window, swapchain.get()};
    DcpOverlay::Init(gpu.info, swapchain ? swapchain->GetSurfaceFormat().format : vk::Format::eR8G8B8A8Unorm,
                     swapchain ? 3u : 2u);
    sos::SetUiLanguage("en", "", "");

    ExpectNothing(screen, "before the game starts loading");
    sos_startup_overlay_follow_title();
    sos_startup_overlay_begin(skip_intro);
    ExpectIndicator(screen, "while the game loads");
    Expect(DcpOverlay::Visible(), "the presenter is told to draw");
    for (const int hz : {60, 240}) {
        const Screen::Stall load = screen.WithoutFrames(hz, hz);
        const std::string display = " (" + std::to_string(hz) + " Hz, " + std::to_string(load.due) + " asked, " +
                                    std::to_string(load.presented) + " presented)";
        Expect(load.due == 60, "a second of loading without a game frame asks for 60 redraws, whatever the display" + display);
        Expect(load.Shown(), "every one of them presents the indicator" + display);
        std::printf("info: %.1f ms per redraw and read back on this device, not judged\n", load.cost.count() / std::max(load.due, 1));
    }
    Expect(screen.Animates(), "the spinner moves without a new game frame");
    const Box english = screen.shot.Drawn();

    // The production video watch: a source, its first frame, its end.
    static const int video = 0;
    dcpgpu_startup_video_source(&video);
    dcpgpu_startup_video_frame(&video);
    if (skip_intro) {
        ExpectIndicator(screen, "over the video frames of a skipped intro");
    } else {
        ExpectNothing(screen, "over the intro video");
        Expect(screen.WithoutFrames(60, 60).due == 0, "the video is not redrawn for the indicator");
    }
    sos_startup_overlay_scene();
    if (!skip_intro) ExpectNothing(screen, "when the menu scene loads under the video");
    dcpgpu_startup_video_ended(&video);
    ExpectIndicator(screen, "while the main menu loads after the video");

    sos::SetUiLanguage(sos::kUiLanguagePortugueseBrazil, "", "");
    ExpectIndicator(screen, "in Portuguese");
    Expect(screen.shot.Drawn().Width() != english.Width(), "the text follows the selected language");
    sos::SetUiLanguage("en", "", "");

    {
        const vk::Extent2D display{1280, 720}, image{720, 1280};
        const Shot upright = gpu.Offscreen(display, display, DcpPresent::kTransformIdentity);
        const Shot turned = gpu.Offscreen(image, display, DcpPresent::kTransformRotate90);
        const Box u = upright.Drawn(), t = turned.Drawn();
        const auto a = DcpPresent::OrientPoint({float(u.x0), float(u.y0)}, {1280, 720}, DcpPresent::kTransformRotate90);
        const auto b = DcpPresent::OrientPoint({float(u.x1), float(u.y1)}, {1280, 720}, DcpPresent::kTransformRotate90);
        Expect(!t.Empty() && std::abs(t.x0 - int(std::min(a.x, b.x))) <= 2 && std::abs(t.y0 - int(std::min(a.y, b.y))) <= 2 &&
                   std::abs(t.x1 - int(std::max(a.x, b.x))) <= 2 && std::abs(t.y1 - int(std::max(a.y, b.y))) <= 2,
               "a pre-rotated image gets the indicator turned with the picture");
    }

    // Other sizes, aspects and orientations; on Android each is a surface the activity replaced.
    const int sizes[][2] = {{2400, 1080}, {1080, 2400}, {3440, 1440}, {1280, 720}};
#ifdef __ANDROID__
    std::unique_ptr<Surface> surface = std::move(first);
    const auto publish = [&](ANativeWindow* next) {
        auto change = std::async(std::launch::async, [next] { return dcp_game_surface_set(next); });
        while (change.wait_for(std::chrono::milliseconds(2)) != std::future_status::ready) screen.Present();
        return change.get() == 0;
    };
    Expect(screen.Present(), "a frame reaches the surface");
    Expect(surface->Latest().Indicator(), "the display receives the indicator");

    // Pause and resume.
    dcp_game_set_background(1);
    Expect(screen.WithoutFrames(60, 60).due == 0, "a paused game screen redraws nothing");
    dcp_game_set_background(0);
    const Screen::Stall resumed = screen.WithoutFrames(60, 30);
    Expect(resumed.due == 30 && resumed.Shown(), "the indicator is redrawn again after resume");

    Expect(publish(nullptr), "the renderer lets a destroyed surface go in time");
    Expect(!screen.Present() && !screen.Present(), "nothing is presented without a surface");
    for (const auto& size : sizes) {
        auto next = std::make_unique<Surface>(size[0], size[1]);
        Expect(publish(next->window), "the renderer takes a new surface");
        surface = std::move(next);
        const std::string name = std::to_string(size[0]) + "x" + std::to_string(size[1]);
        screen.Present();
        ExpectIndicator(screen, "on a recreated " + name + " surface");
        const Shot seen = surface->Latest();
        Expect(seen.w == size[0] && seen.h == size[1] && seen.Indicator(), "the display receives it at " + name);
        Expect(screen.Animates(), "it still moves on the " + name + " surface");
    }
#else
    for (const auto& size : sizes) {
        screen.offscreen_width = size[0];
        screen.offscreen_height = size[1];
        if (swapchain) Expect(swapchain->Recreate(size[0], size[1]), "the swapchain is recreated");
        const std::string name = std::to_string(size[0]) + "x" + std::to_string(size[1]);
        ExpectIndicator(screen, "at " + name);
        Expect(screen.shot.w == size[0] && screen.shot.h == size[1], "the picture is " + name);
        Expect(screen.Animates(), "it still moves at " + name);
    }
#endif

    sos_startup_overlay_title_menu();
    if (skip_intro) {
        ExpectIndicator(screen, "until the skipped intro claims the title");
        sos_startup_overlay_ready();
    }
    ExpectIndicator(screen, "until a title frame is presented");
    Expect(screen.Present(true), "the title frame is presented");
    ExpectNothing(screen, "at the main menu");
    Expect(screen.WithoutFrames(60, 60).due == 0 && !DcpOverlay::Visible(), "nothing is redrawn after the load");

    // Gameplay: videos, scenes, menus and a new surface never bring it back.
    static const int cutscene = 0;
    dcpgpu_startup_video_source(&cutscene);
    dcpgpu_startup_video_frame(&cutscene);
    dcpgpu_startup_video_ended(&cutscene);
    sos_startup_overlay_scene();
    sos_startup_overlay_title_menu();
    sos_startup_overlay_ready();
    ExpectNothing(screen, "during gameplay");
#ifdef __ANDROID__
    Expect(publish(nullptr), "the surface goes away during gameplay");
    auto last = std::make_unique<Surface>(1920, 1080);
    Expect(publish(last->window), "and comes back");
    screen.Present();
    ExpectNothing(screen, "on the surface recreated during gameplay");
    Expect(last->Latest().Blank(), "the display receives no indicator during gameplay");
#endif
    std::printf("swapchain: %s\n", swapchain ? "exercised" : "not available on this driver (not tested here)");
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool skip = argc > 1 && !std::strcmp(argv[1], "skip");
    const int code = Run(skip, argc > 2 && !std::strcmp(argv[2], "passes"));
    if (code) return code;
    std::printf("startup overlay presentation (%s): %d checks, %d failures\n", skip ? "skip" : "intro", checks, failures);
    std::fflush(stdout);
    std::_Exit(failures ? 1 : 0);
}
