#pragma once

#include <mutex>

namespace Vulkan {

class Scheduler {
public:
    static std::mutex submit_mutex;
};

} // namespace Vulkan
