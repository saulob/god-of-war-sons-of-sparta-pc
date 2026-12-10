// SPDX-License-Identifier: GPL-2.0-or-later
// dcp: the attachments of the newest render pass, the active rendering mode and whether the driver is still inside it,
// for crash reports.
// Lock-free, readable by the fault handler on the crashing thread. No Vulkan headers (tests/intel_uhd630_tests.cpp).
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace DcpRendering {

struct Shape {
    std::uint32_t colors{};         // colorAttachmentCount
    std::uint32_t unbound_colors{}; // bit i: pColorAttachments[i].imageView is VK_NULL_HANDLE
    bool depth{};
    bool stencil{};
    bool null_depth_stencil_view{};
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t layers{};
};

struct Attachment {
    std::uint32_t format{};
    std::uint32_t layout{};
    std::uint32_t samples{};
    bool clear{};
};

struct Details {
    std::uintptr_t command_buffer{};
    std::array<Attachment, 8> colors{};
    Attachment depth{};
    Attachment stencil{};
};

inline std::atomic<const char*>& ModeName() noexcept {
    static std::atomic<const char*> mode{nullptr};
    return mode;
}

inline void SetMode(const char* mode) noexcept {
    ModeName().store(mode, std::memory_order_relaxed);
}

constexpr std::uint64_t Pack(const Shape& s) noexcept {
    return std::uint64_t(s.colors & 0xf) | std::uint64_t(s.unbound_colors & 0xff) << 4 | std::uint64_t(s.depth) << 12 |
           std::uint64_t(s.stencil) << 13 | std::uint64_t(s.null_depth_stencil_view) << 14 |
           std::uint64_t(s.width & 0xffff) << 16 | std::uint64_t(s.height & 0xffff) << 32 |
           std::uint64_t(s.layers & 0xffff) << 48;
}

constexpr Shape Unpack(std::uint64_t v) noexcept {
    return {std::uint32_t(v & 0xf),           std::uint32_t(v >> 4 & 0xff),      bool(v >> 12 & 1),
            bool(v >> 13 & 1),                bool(v >> 14 & 1),                 std::uint32_t(v >> 16 & 0xffff),
            std::uint32_t(v >> 32 & 0xffff), std::uint32_t(v >> 48 & 0xffff)};
}

inline int FormatShape(char* out, std::size_t size, const Shape& s) noexcept {
    return std::snprintf(out, size, "colors=%u unbound_colors=%#x depth=%s stencil=%s null_depth_stencil_view=%s area=%ux%u layers=%u",
                         s.colors, s.unbound_colors, s.depth ? "yes" : "no", s.stencil ? "yes" : "no",
                         s.null_depth_stencil_view ? "yes" : "no", s.width, s.height, s.layers);
}

class Tracker {
public:
    using Print = void (*)(const char* line);

    constexpr explicit Tracker(Print print_ = nullptr) : print{print_} {}

    // Log which backend records the first pass with an unbound color attachment.
    void Begin(const Shape& shape, std::uint32_t thread, const Details& details = {},
               bool legacy = false) noexcept {
        packed.store(Pack(shape), std::memory_order_relaxed);
        owner.store(thread, std::memory_order_relaxed);
        command_buffer.store(details.command_buffer, std::memory_order_relaxed);
        for (std::size_t i = 0; i < shape.colors && i < colors.size(); ++i) {
            colors[i].Store(details.colors[i]);
        }
        depth.Store(details.depth);
        stencil.Store(details.stencil);
        operation.store(legacy ? Operation::BeginRenderPass : Operation::BeginRendering,
                        std::memory_order_relaxed);
        count.fetch_add(1, std::memory_order_relaxed);
        in_driver.store(true, std::memory_order_release);
        if (shape.unbound_colors && !logged_unbound.exchange(true, std::memory_order_relaxed)) {
            char line[256];
            int used = std::snprintf(line, sizeof(line), "Runtime: first rendering pass with an unbound color attachment: ");
            if (used > 0 && std::size_t(used) < sizeof(line)) {
                FormatShape(line + used, sizeof(line) - std::size_t(used), shape);
                const auto end = std::strlen(line);
                std::snprintf(line + end, sizeof(line) - end, " backend=%s",
                              legacy ? "classic_render_pass" : "dynamic_rendering");
            }
            Emit(line);
        }
    }

    void BeginEnd() noexcept {
        const auto op = operation.load(std::memory_order_relaxed);
        operation.store(op == Operation::BeginRenderPass ? Operation::EndRenderPass
                                                         : Operation::EndRendering,
                        std::memory_order_relaxed);
        in_driver.store(true, std::memory_order_release);
    }

    void End() noexcept {
        completed.store(operation.load(std::memory_order_relaxed), std::memory_order_relaxed);
        in_driver.store(false, std::memory_order_release);
    }

    // "vkCmdBeginRendering #12 IN PROGRESS on thread 8912: colors=2 unbound_colors=0x1 ...", always NUL-terminated.
    std::size_t Describe(char* out, std::size_t size) const noexcept {
        if (!out || !size) {
            return 0;
        }
        out[0] = '\0';
        const bool inside = in_driver.load(std::memory_order_acquire);
        const std::uint64_t number = count.load(std::memory_order_relaxed);
        int used = 0;
        if (!number) {
            used = std::snprintf(out, size, "no vkCmdBeginRendering recorded");
        } else {
            const auto op = operation.load(std::memory_order_relaxed);
            const auto shape = Unpack(packed.load(std::memory_order_relaxed));
            used = std::snprintf(out, size, "%s #%llu %s thread %u: ", Name(op),
                                 static_cast<unsigned long long>(number),
                                 inside ? "IN PROGRESS on" : "returned on", owner.load(std::memory_order_relaxed));
            if (used > 0 && std::size_t(used) < size) {
                used += FormatShape(out + used, size - std::size_t(used), shape);
            }
            const auto cmd = command_buffer.load(std::memory_order_relaxed);
            if (cmd && used > 0 && std::size_t(used) < size) {
                used += std::snprintf(out + used, size - std::size_t(used),
                                      " cmd=0x%llx last_completed=%s",
                                      static_cast<unsigned long long>(cmd),
                                      Name(completed.load(std::memory_order_relaxed)));
                const auto append = [&](const char* name, const AtomicAttachment& stored) {
                    const auto attachment = stored.Load();
                    if (attachment.samples && used > 0 && std::size_t(used) < size) {
                        used += std::snprintf(out + used, size - std::size_t(used),
                                              " %s=[format=%u layout=%u samples=%u load=%s]", name,
                                              attachment.format, attachment.layout, attachment.samples,
                                              attachment.clear ? "clear" : "load");
                    }
                };
                for (std::size_t i = 0; i < shape.colors && i < colors.size(); ++i) {
                    char name[] = {'c', static_cast<char>('0' + i), '\0'};
                    append(name, colors[i]);
                }
                if (shape.depth) append("depth", depth);
                if (shape.stencil) append("stencil", stencil);
            }
        }
        if (const char* mode = ModeName().load(std::memory_order_relaxed);
            mode && used > 0 && std::size_t(used) < size) {
            std::snprintf(out + used, size - std::size_t(used), " rendering_mode=%s", mode);
        }
        std::size_t length = 0;
        while (length + 1 < size && out[length]) {
            ++length;
        }
        return length;
    }

    [[nodiscard]] bool InDriver() const noexcept {
        return in_driver.load(std::memory_order_acquire);
    }

private:
    enum class Operation { None, BeginRendering, EndRendering, BeginRenderPass, EndRenderPass };

    static const char* Name(Operation op) noexcept {
        switch (op) {
        case Operation::BeginRendering: return "vkCmdBeginRendering";
        case Operation::EndRendering: return "vkCmdEndRendering";
        case Operation::BeginRenderPass: return "vkCmdBeginRenderPass";
        case Operation::EndRenderPass: return "vkCmdEndRenderPass";
        case Operation::None: return "none";
        }
        return "none";
    }

    struct AtomicAttachment {
        void Store(Attachment attachment) noexcept {
            format_layout.store(std::uint64_t(attachment.layout) << 32 | attachment.format,
                                std::memory_order_relaxed);
            samples_clear.store(attachment.samples << 1 | attachment.clear, std::memory_order_relaxed);
        }

        Attachment Load() const noexcept {
            const auto pair = format_layout.load(std::memory_order_relaxed);
            const auto state = samples_clear.load(std::memory_order_relaxed);
            return {std::uint32_t(pair), std::uint32_t(pair >> 32), state >> 1, bool(state & 1)};
        }

        std::atomic<std::uint64_t> format_layout{};
        std::atomic<std::uint32_t> samples_clear{};
    };

    void Emit(const char* line) const noexcept {
        if (print) {
            print(line);
        } else {
            std::printf("%s\n", line);
            std::fflush(stdout);
        }
    }

    Print print;
    std::atomic<std::uint64_t> packed{};
    std::atomic<std::uint64_t> count{};
    std::atomic<std::uint32_t> owner{};
    std::atomic<std::uintptr_t> command_buffer{};
    std::array<AtomicAttachment, 8> colors{};
    AtomicAttachment depth{};
    AtomicAttachment stencil{};
    std::atomic<Operation> operation{};
    std::atomic<Operation> completed{};
    std::atomic<bool> in_driver{};
    std::atomic<bool> logged_unbound{};
};

// The process-wide tracker (gpu/shim/dcp_startup_watch.cpp).
Tracker& Global() noexcept;

} // namespace DcpRendering
