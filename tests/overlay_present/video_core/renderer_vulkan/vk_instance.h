// The device the present test creates, behind the accessors the production overlay and swapchain use.
#pragma once

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"
#include "video_core/renderer_vulkan/vk_platform.h"

namespace Vulkan {

class Instance {
public:
    vk::Instance instance;
    vk::PhysicalDevice physical;
    vk::Device device;
    vk::Queue queue;
    u32 family = 0;
    u32 api_version = 0;

    vk::Instance GetInstance() const { return instance; }
    vk::PhysicalDevice GetPhysicalDevice() const { return physical; }
    vk::Device GetDevice() const { return device; }
    vk::Queue GetGraphicsQueue() const { return queue; }
    vk::Queue GetPresentQueue() const { return queue; }
    u32 GetGraphicsQueueFamilyIndex() const { return family; }
    u32 GetPresentQueueFamilyIndex() const { return family; }
    u32 EffectiveApiVersion() const { return api_version; }
};

} // namespace Vulkan
