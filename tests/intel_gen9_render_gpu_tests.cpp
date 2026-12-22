// Headless Vulkan proof that the legacy Intel path (Classic Render Pass, emulated Gen9 capabilities)
// renders the same pixels as Dynamic Rendering, through the production Instance and
// Scheduler::BeginRendering. No window, swapchain, launcher, game or audio.
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <span>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/info.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/recompiler.h"
#include "shader_recompiler/runtime_info.h"
#include "video_core/renderer_vulkan/vk_gpu_compat.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

#include "shader_recompiler/frontend/fetch_shader.h"
#include "video_core/renderer_vulkan/liverpool_to_vk.h"

#include "video_core/host_shaders/intel_gen9_flat_frag.h"
#include "video_core/host_shaders/intel_gen9_interp_vert.h"
#include "video_core/host_shaders/intel_gen9_quad_vert.h"
#include "video_core/host_shaders/intel_gen9_solid_frag.h"
#include "video_core/host_shaders/intel_gen9_text_frag.h"

extern "C" FILE* sos_stderr_stream(void) {
    return stdout;
}

extern "C" std::uint64_t runtime_disabled_optimizations = 0;
extern "C" void runtime_history_note(const char*, const char*, std::uintptr_t) {}
extern "C" void sos_startup_profile_end(void) {}
extern "C" std::uint64_t runtime_tsc_frequency(void) { return 1'000'000'000; }

namespace {

using Vulkan::RenderState;
namespace GpuCompat = Vulkan::GpuCompat;

int g_checks = 0;
int g_failures = 0;

void Check(bool ok, const std::string& name) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("  [fail] %s\n", name.c_str());
    }
}

template <typename T>
T Expect(vk::ResultValue<T> result, const char* what) {
    if (result.result != vk::Result::eSuccess) {
        std::printf("  [fail] %s: %s\n", what, vk::to_string(result.result).c_str());
        std::exit(1);
    }
    return std::move(result.value);
}

constexpr u32 kSize = 32;
constexpr vk::Format kColor = vk::Format::eR8G8B8A8Unorm;
constexpr vk::Format kDepth = vk::Format::eD32SfloatS8Uint;
constexpr vk::Format kPacked = vk::Format::eB10G11R11UfloatPack32;

struct Push {
    std::array<float, 4> rect;
    std::array<float, 4> color;
    float depth;
};

constexpr std::array<float, 4> kFull{-1.f, -1.f, 1.f, 1.f};
constexpr std::array<float, 4> kLeft{-1.f, -1.f, 0.f, 1.f};
constexpr std::array<float, 4> kRight{0.f, -1.f, 1.f, 1.f};

struct Image {
    vk::Image image;
    vk::DeviceMemory memory;
    vk::ImageView view;
    vk::Format format;
    vk::ImageAspectFlags aspect;
    vk::ImageLayout layout{vk::ImageLayout::eUndefined};
};

struct Draw {
    vk::Pipeline pipeline;
    Push push;
    bool depth_test{};
    bool depth_write{};
    vk::CompareOp depth_op{vk::CompareOp::eAlways};
    bool stencil{};
    vk::CompareOp stencil_op{vk::CompareOp::eAlways};
    vk::StencilOp pass_op{vk::StencilOp::eKeep};
    u32 reference{};
    vk::ImageView texture;
};

class Gpu {
public:
    Vulkan::Instance instance{-1, false};
    Vulkan::Scheduler scheduler{instance, false};

    Gpu() {
        const auto dev = instance.GetDevice();
        modules[0] = Module(INTEL_GEN9_QUAD_VERT);
        modules[1] = Module(INTEL_GEN9_SOLID_FRAG);
        modules[2] = Module(INTEL_GEN9_TEXT_FRAG);
        modules[3] = Module(INTEL_GEN9_INTERP_VERT);
        modules[4] = Module(INTEL_GEN9_FLAT_FRAG);
        const vk::DescriptorSetLayoutBinding binding{
            .binding = 0,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .descriptorCount = 1,
            .stageFlags = vk::ShaderStageFlagBits::eFragment,
        };
        set_layout = Expect(dev.createDescriptorSetLayout({
                                .flags = vk::DescriptorSetLayoutCreateFlagBits::ePushDescriptorKHR,
                                .bindingCount = 1,
                                .pBindings = &binding,
                            }),
                            "descriptor set layout");
        const vk::PushConstantRange range{
            .stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
            .size = sizeof(Push),
        };
        layout = Expect(dev.createPipelineLayout({
                            .setLayoutCount = 1,
                            .pSetLayouts = &set_layout,
                            .pushConstantRangeCount = 1,
                            .pPushConstantRanges = &range,
                        }),
                        "pipeline layout");
        // The recompiler's push data block (shader_recompiler/info.h PushData).
        const vk::PushConstantRange recompiled_range{
            .stageFlags = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
            .size = 128,
        };
        recompiled_layout = Expect(dev.createPipelineLayout({
                                       .pushConstantRangeCount = 1,
                                       .pPushConstantRanges = &recompiled_range,
                                   }),
                                   "recompiled pipeline layout");
        sampler = Expect(dev.createSampler({
                             .magFilter = vk::Filter::eNearest,
                             .minFilter = vk::Filter::eNearest,
                             .addressModeU = vk::SamplerAddressMode::eClampToEdge,
                             .addressModeV = vk::SamplerAddressMode::eClampToEdge,
                             .addressModeW = vk::SamplerAddressMode::eClampToEdge,
                         }),
                         "sampler");
        readback = MakeBuffer(kSize * kSize * 16,vk::BufferUsageFlagBits::eTransferDst |
                                                     vk::BufferUsageFlagBits::eTransferSrc);
    }

    ~Gpu() {
        scheduler.Finish();
        const auto dev = instance.GetDevice();
        static_cast<void>(dev.waitIdle());
        for (auto& [key, pipeline] : pipelines) {
            dev.destroyPipeline(pipeline);
        }
        for (auto& image : images) {
            dev.destroyImageView(image->view);
            dev.destroyImage(image->image);
            dev.freeMemory(image->memory);
        }
        for (const auto module : modules) {
            dev.destroyShaderModule(module);
        }
        for (const auto module : recompiled) {
            dev.destroyShaderModule(module);
        }
        dev.destroyPipelineLayout(recompiled_layout);
        for (const auto& [buffer, memory] : vertex_buffers) {
            dev.destroyBuffer(buffer);
            dev.freeMemory(memory);
        }
        dev.destroyBuffer(readback.first);
        dev.freeMemory(readback.second);
        dev.destroySampler(sampler);
        dev.destroyPipelineLayout(layout);
        dev.destroyDescriptorSetLayout(set_layout);
    }

    vk::ShaderModule Solid() const { return modules[1]; }
    vk::ShaderModule Text() const { return modules[2]; }

    vk::ShaderModule Flat() const { return modules[4]; }

    vk::Buffer VertexBuffer(const void* data, vk::DeviceSize size) {
        const auto dev = instance.GetDevice();
        const auto buffer =
            Expect(dev.createBuffer({.size = size, .usage = vk::BufferUsageFlagBits::eVertexBuffer}),
                   "vertex buffer");
        const auto memory = Allocate(dev.getBufferMemoryRequirements(buffer),
                                     vk::MemoryPropertyFlagBits::eHostVisible |
                                         vk::MemoryPropertyFlagBits::eHostCoherent);
        static_cast<void>(dev.bindBufferMemory(buffer, memory, 0));
        void* mapped_vertices = Expect(dev.mapMemory(memory, 0, size), "map vertices");
        std::memcpy(mapped_vertices, data, size);
        dev.unmapMemory(memory);
        vertex_buffers.emplace_back(buffer, memory);
        return buffer;
    }

    void RecordVertices(vk::Pipeline pipeline, std::array<vk::Buffer, 2> buffers) {
        scheduler.Record([pipeline, buffers, layout = recompiled_layout](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
            cmdbuf.setViewportWithCount(vk::Viewport{0.f, 0.f, float(kSize), float(kSize), 0.f, 1.f});
            cmdbuf.setScissorWithCount(vk::Rect2D{{0, 0}, {kSize, kSize}});
            cmdbuf.setDepthTestEnable(false);
            cmdbuf.setDepthWriteEnable(false);
            cmdbuf.setDepthCompareOp(vk::CompareOp::eAlways);
            cmdbuf.setStencilTestEnable(false);
            cmdbuf.setStencilOp(vk::StencilFaceFlagBits::eFrontAndBack, vk::StencilOp::eKeep,
                                vk::StencilOp::eKeep, vk::StencilOp::eKeep, vk::CompareOp::eAlways);
            cmdbuf.setStencilCompareMask(vk::StencilFaceFlagBits::eFrontAndBack, 0xff);
            cmdbuf.setStencilWriteMask(vk::StencilFaceFlagBits::eFrontAndBack, 0xff);
            cmdbuf.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, 0);
            const std::array<u32, 32> push{};
            cmdbuf.pushConstants(layout,
                                 vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
                                 0, sizeof(push), push.data());
            const std::array<vk::DeviceSize, 2> offsets{};
            cmdbuf.bindVertexBuffers(0, buffers, offsets);
            cmdbuf.draw(3, 1, 0, 0);
        });
    }

    vk::ShaderModule Recompiled(std::span<const u32> spirv) {
        recompiled.push_back(Module(spirv));
        return recompiled.back();
    }

    Image& MakeImage(vk::Format format, u32 width, u32 height) {
        const bool depth = format == kDepth;
        const auto dev = instance.GetDevice();
        auto image = std::make_unique<Image>();
        image->format = format;
        image->aspect = depth ? vk::ImageAspectFlagBits::eDepth | vk::ImageAspectFlagBits::eStencil
                              : vk::ImageAspectFlagBits::eColor;
        image->image = Expect(
            dev.createImage({
                .imageType = vk::ImageType::e2D,
                .format = format,
                .extent = {width, height, 1},
                .mipLevels = 1,
                .arrayLayers = 1,
                .samples = vk::SampleCountFlagBits::e1,
                .tiling = vk::ImageTiling::eOptimal,
                .usage = (depth ? vk::ImageUsageFlagBits::eDepthStencilAttachment
                                : vk::ImageUsageFlagBits::eColorAttachment |
                                      vk::ImageUsageFlagBits::eSampled) |
                         vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst,
            }),
            "image");
        const auto requirements = dev.getImageMemoryRequirements(image->image);
        image->memory = Allocate(requirements, vk::MemoryPropertyFlagBits::eDeviceLocal);
        static_cast<void>(dev.bindImageMemory(image->image, image->memory, 0));
        image->view = Expect(dev.createImageView({
                                 .image = image->image,
                                 .viewType = vk::ImageViewType::e2D,
                                 .format = format,
                                 .subresourceRange = {image->aspect, 0, 1, 0, 1},
                             }),
                             "image view");
        images.push_back(std::move(image));
        return *images.back();
    }

    void Transition(Image& image, vk::ImageLayout layout) {
        scheduler.EndRendering();
        const vk::ImageMemoryBarrier barrier{
            .srcAccessMask = vk::AccessFlagBits::eMemoryWrite,
            .dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite,
            .oldLayout = image.layout,
            .newLayout = layout,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = image.image,
            .subresourceRange = {image.aspect, 0, 1, 0, 1},
        };
        scheduler.Record([barrier](vk::CommandBuffer cmdbuf) {
            cmdbuf.pipelineBarrier(vk::PipelineStageFlagBits::eAllCommands,
                                   vk::PipelineStageFlagBits::eAllCommands, {}, {}, {}, barrier);
        });
        image.layout = layout;
    }

    void Upload(Image& image, const std::vector<u8>& bytes, u32 width, u32 height) {
        Transition(image, vk::ImageLayout::eTransferDstOptimal);
        std::memcpy(mapped(), bytes.data(), bytes.size());
        const vk::BufferImageCopy copy{
            .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
            .imageExtent = {width, height, 1},
        };
        scheduler.Record([buffer = readback.first, target = image.image, copy](vk::CommandBuffer cmdbuf) {
            cmdbuf.copyBufferToImage(buffer, target, vk::ImageLayout::eTransferDstOptimal, copy);
        });
        scheduler.Finish();
    }

    std::vector<u8> Read(Image& image, vk::ImageAspectFlagBits aspect, u32 texel_bytes) {
        const auto back = image.layout;
        Transition(image, vk::ImageLayout::eTransferSrcOptimal);
        const vk::BufferImageCopy copy{
            .imageSubresource = {aspect, 0, 0, 1},
            .imageExtent = {kSize, kSize, 1},
        };
        scheduler.Record([buffer = readback.first, source = image.image, copy](vk::CommandBuffer cmdbuf) {
            cmdbuf.copyImageToBuffer(source, vk::ImageLayout::eTransferSrcOptimal, buffer, copy);
        });
        Transition(image, back);
        scheduler.Finish();
        const auto* data = static_cast<const u8*>(mapped());
        return {data, data + kSize * kSize * texel_bytes};
    }

    vk::Pipeline PipelineFor(const RenderState& state, vk::ShaderModule fragment, bool blend,
                             bool recompiled_fragment = false, bool provoking_last = false,
                             vk::ShaderModule vertex_shader = {},
                             const vk::PipelineVertexInputStateCreateInfo* vertex_fetch = nullptr) {
        std::array<vk::Format, 8> colors{};
        for (u32 i = 0; i < state.num_color_attachments; ++i) {
            const auto& color = state.color_attachments[i];
            colors[i] = color.image_view ? color.format : vk::Format::eUndefined;
        }
        const auto& ds = state.depth_stencil_attachment;
        const std::string key = fmt::format("{}:{}:{}:{}:{}:{}:{}:{}", state.num_color_attachments,
                                            u32(colors[0]), u32(colors[1]), ds.has_depth,
                                            ds.has_stencil, u64(VkShaderModule(fragment)), blend,
                                            provoking_last) +
                                fmt::format(":{}", u64(VkShaderModule(vertex_shader)));
        if (const auto it = pipelines.find(key); it != pipelines.end()) {
            return it->second;
        }
        vk::RenderPass classic_pass;
        if (instance.UsesClassicRenderPass()) {
            GpuCompat::ClassicPass pass{};
            pass.color_count = state.num_color_attachments;
            for (u32 i = 0; i < pass.color_count; ++i) {
                if (colors[i] != vk::Format::eUndefined) {
                    pass.colors[i] = {.format = u32(colors[i]),
                                      .samples = 1,
                                      .layout = GpuCompat::ColorAttachmentOptimal,
                                      .load = GpuCompat::LoadOp::Load,
                                      .store = GpuCompat::StoreOp::Store};
                }
            }
            if (ds.has_depth || ds.has_stencil) {
                pass.depth_stencil = {.format = u32(ds.format),
                                      .samples = 1,
                                      .layout = GpuCompat::DepthStencilAttachmentOptimal,
                                      .load = GpuCompat::LoadOp::Load,
                                      .store = GpuCompat::StoreOp::Store,
                                      .stencil_layout = GpuCompat::DepthStencilAttachmentOptimal,
                                      .stencil_load = GpuCompat::LoadOp::Load,
                                      .stencil_store = GpuCompat::StoreOp::Store,
                                      .depth_aspect = ds.has_depth,
                                      .stencil_aspect = ds.has_stencil};
            }
            classic_pass = instance.GetClassicRenderPass(GpuCompat::ClassicPassCompatibleOnly(pass));
        }
        const vk::PipelineRenderingCreateInfo rendering{
            .colorAttachmentCount = state.num_color_attachments,
            .pColorAttachmentFormats = colors.data(),
            .depthAttachmentFormat = ds.has_depth ? ds.format : vk::Format::eUndefined,
            .stencilAttachmentFormat = ds.has_stencil ? ds.format : vk::Format::eUndefined,
        };
        const std::array stages{
            vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eVertex,
                                              .module = vertex_shader ? vertex_shader
                                                        : recompiled_fragment ? modules[3]
                                                                              : modules[0],
                                              .pName = "main"},
            vk::PipelineShaderStageCreateInfo{.stage = vk::ShaderStageFlagBits::eFragment,
                                              .module = fragment,
                                              .pName = "main"},
        };
        const vk::PipelineVertexInputStateCreateInfo vertex_input{};
        const vk::PipelineInputAssemblyStateCreateInfo assembly{
            .topology = recompiled_fragment ? vk::PrimitiveTopology::eTriangleList
                                            : vk::PrimitiveTopology::eTriangleStrip};
        const vk::PipelineViewportStateCreateInfo viewport{};
        const vk::PipelineRasterizationProvokingVertexStateCreateInfoEXT provoking{
            .provokingVertexMode = provoking_last ? vk::ProvokingVertexModeEXT::eLastVertex
                                                  : vk::ProvokingVertexModeEXT::eFirstVertex,
        };
        const vk::PipelineRasterizationStateCreateInfo raster{
            .pNext = instance.IsProvokingVertexSupported() ? &provoking : nullptr,
            .lineWidth = 1.f,
        };
        const vk::PipelineMultisampleStateCreateInfo multisample{
            .rasterizationSamples = vk::SampleCountFlagBits::e1};
        const vk::PipelineDepthStencilStateCreateInfo depth_stencil{};
        std::array<vk::PipelineColorBlendAttachmentState, 8> attachments{};
        for (auto& attachment : attachments) {
            attachment = {
                .blendEnable = blend,
                .srcColorBlendFactor = vk::BlendFactor::eSrcAlpha,
                .dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
                .colorBlendOp = vk::BlendOp::eAdd,
                .srcAlphaBlendFactor = vk::BlendFactor::eOne,
                .dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
                .alphaBlendOp = vk::BlendOp::eAdd,
                .colorWriteMask = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG |
                                  vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA,
            };
        }
        const vk::PipelineColorBlendStateCreateInfo blending{
            .attachmentCount = state.num_color_attachments,
            .pAttachments = attachments.data(),
        };
        const std::array dynamic_states{
            vk::DynamicState::eViewportWithCount,  vk::DynamicState::eScissorWithCount,
            vk::DynamicState::eDepthTestEnable,    vk::DynamicState::eDepthWriteEnable,
            vk::DynamicState::eDepthCompareOp,     vk::DynamicState::eStencilTestEnable,
            vk::DynamicState::eStencilOp,          vk::DynamicState::eStencilCompareMask,
            vk::DynamicState::eStencilWriteMask,   vk::DynamicState::eStencilReference,
        };
        const vk::PipelineDynamicStateCreateInfo dynamic{
            .dynamicStateCount = u32(dynamic_states.size()),
            .pDynamicStates = dynamic_states.data(),
        };
        const auto pipeline = Expect(instance.GetDevice().createGraphicsPipeline(
                                         {}, {
                                                 .pNext = classic_pass ? nullptr : &rendering,
                                                 .stageCount = u32(stages.size()),
                                                 .pStages = stages.data(),
                                                 .pVertexInputState = vertex_fetch ? vertex_fetch : &vertex_input,
                                                 .pInputAssemblyState = &assembly,
                                                 .pViewportState = &viewport,
                                                 .pRasterizationState = &raster,
                                                 .pMultisampleState = &multisample,
                                                 .pDepthStencilState = &depth_stencil,
                                                 .pColorBlendState = &blending,
                                                 .pDynamicState = &dynamic,
                                                 .layout = recompiled_fragment ? recompiled_layout : layout,
                                                 .renderPass = classic_pass,
                                             }),
                                     "graphics pipeline");
        pipelines.emplace(key, pipeline);
        return pipeline;
    }

    void Record(const Draw& draw) {
        scheduler.Record([draw, layout = layout, sampler = sampler](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, draw.pipeline);
            cmdbuf.setViewportWithCount(vk::Viewport{0.f, 0.f, float(kSize), float(kSize), 0.f, 1.f});
            cmdbuf.setScissorWithCount(vk::Rect2D{{0, 0}, {kSize, kSize}});
            cmdbuf.setDepthTestEnable(draw.depth_test);
            cmdbuf.setDepthWriteEnable(draw.depth_write);
            cmdbuf.setDepthCompareOp(draw.depth_op);
            cmdbuf.setStencilTestEnable(draw.stencil);
            cmdbuf.setStencilOp(vk::StencilFaceFlagBits::eFrontAndBack, vk::StencilOp::eKeep,
                                draw.pass_op, vk::StencilOp::eKeep, draw.stencil_op);
            cmdbuf.setStencilCompareMask(vk::StencilFaceFlagBits::eFrontAndBack, 0xff);
            cmdbuf.setStencilWriteMask(vk::StencilFaceFlagBits::eFrontAndBack, 0xff);
            cmdbuf.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, draw.reference);
            if (draw.texture) {
                const vk::DescriptorImageInfo info{sampler, draw.texture,
                                                   vk::ImageLayout::eShaderReadOnlyOptimal};
                const vk::WriteDescriptorSet write{
                    .dstBinding = 0,
                    .descriptorCount = 1,
                    .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                    .pImageInfo = &info,
                };
                cmdbuf.pushDescriptorSetKHR(vk::PipelineBindPoint::eGraphics, layout, 0, write);
            }
            cmdbuf.pushConstants(layout,
                                 vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
                                 0, sizeof(Push), &draw.push);
            cmdbuf.draw(4, 1, 0, 0);
        });
    }

    void RecordTriangle(vk::Pipeline pipeline) {
        scheduler.Record([pipeline, layout = recompiled_layout](vk::CommandBuffer cmdbuf) {
            cmdbuf.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
            cmdbuf.setViewportWithCount(vk::Viewport{0.f, 0.f, float(kSize), float(kSize), 0.f, 1.f});
            cmdbuf.setScissorWithCount(vk::Rect2D{{0, 0}, {kSize, kSize}});
            cmdbuf.setDepthTestEnable(false);
            cmdbuf.setDepthWriteEnable(false);
            cmdbuf.setDepthCompareOp(vk::CompareOp::eAlways);
            cmdbuf.setStencilTestEnable(false);
            cmdbuf.setStencilOp(vk::StencilFaceFlagBits::eFrontAndBack, vk::StencilOp::eKeep,
                                vk::StencilOp::eKeep, vk::StencilOp::eKeep, vk::CompareOp::eAlways);
            cmdbuf.setStencilCompareMask(vk::StencilFaceFlagBits::eFrontAndBack, 0xff);
            cmdbuf.setStencilWriteMask(vk::StencilFaceFlagBits::eFrontAndBack, 0xff);
            cmdbuf.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, 0);
            const std::array<u32, 32> push{};
            cmdbuf.pushConstants(layout,
                                 vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment,
                                 0, sizeof(push), push.data());
            cmdbuf.draw(3, 1, 0, 0);
        });
    }

private:
    vk::ShaderModule Module(std::span<const u32> code) {
        return Expect(instance.GetDevice().createShaderModule(
                          {.codeSize = code.size_bytes(), .pCode = code.data()}),
                      "shader module");
    }

    vk::DeviceMemory Allocate(const vk::MemoryRequirements& requirements,
                              vk::MemoryPropertyFlags wanted) {
        const auto properties = instance.GetPhysicalDevice().getMemoryProperties();
        for (u32 i = 0; i < properties.memoryTypeCount; ++i) {
            if ((requirements.memoryTypeBits & (1u << i)) &&
                (properties.memoryTypes[i].propertyFlags & wanted) == wanted) {
                return Expect(instance.GetDevice().allocateMemory(
                                  {.allocationSize = requirements.size, .memoryTypeIndex = i}),
                              "memory");
            }
        }
        std::printf("  [fail] no memory type\n");
        std::exit(1);
    }

    std::pair<vk::Buffer, vk::DeviceMemory> MakeBuffer(vk::DeviceSize size,
                                                       vk::BufferUsageFlags usage) {
        const auto dev = instance.GetDevice();
        const auto buffer = Expect(dev.createBuffer({.size = size, .usage = usage}), "buffer");
        const auto memory = Allocate(dev.getBufferMemoryRequirements(buffer),
                                     vk::MemoryPropertyFlagBits::eHostVisible |
                                         vk::MemoryPropertyFlagBits::eHostCoherent);
        static_cast<void>(dev.bindBufferMemory(buffer, memory, 0));
        mapped_memory = Expect(dev.mapMemory(memory, 0, size), "map");
        return {buffer, memory};
    }

    void* mapped() const { return mapped_memory; }

    std::array<vk::ShaderModule, 5> modules{};
    std::vector<std::pair<vk::Buffer, vk::DeviceMemory>> vertex_buffers;
    std::vector<vk::ShaderModule> recompiled;
    vk::DescriptorSetLayout set_layout;
    vk::PipelineLayout layout;
    vk::PipelineLayout recompiled_layout;
    vk::Sampler sampler;
    std::pair<vk::Buffer, vk::DeviceMemory> readback;
    void* mapped_memory{};
    std::vector<std::unique_ptr<Image>> images;
    std::map<std::string, vk::Pipeline> pipelines;
};

Vulkan::RenderAttachment ColorTarget(const Image& image, std::array<float, 4> clear = {},
                                     bool is_clear = false) {
    Vulkan::RenderAttachment attachment{};
    attachment.image_view = image.view;
    attachment.image_layout = image.layout;
    for (u32 i = 0; i < 4; ++i) {
        attachment.clear_value[i] = std::bit_cast<u32>(clear[i]);
    }
    attachment.is_clear = is_clear;
    attachment.format = image.format;
    attachment.samples = vk::SampleCountFlagBits::e1;
    return attachment;
}

Vulkan::RenderAttachment DepthTarget(const Image& image, bool depth, bool stencil,
                                     float depth_clear = -1.f, int stencil_clear = -1) {
    Vulkan::RenderAttachment attachment{};
    attachment.image_view = image.view;
    attachment.image_layout = image.layout;
    attachment.has_depth = depth;
    attachment.has_stencil = stencil;
    attachment.depth_clear = depth_clear >= 0.f;
    attachment.stencil_clear = stencil_clear >= 0;
    attachment.clear_value[0] = attachment.depth_clear ? std::bit_cast<u32>(depth_clear) : 0u;
    attachment.clear_value[1] = attachment.stencil_clear ? u32(stencil_clear) : 0u;
    attachment.format = image.format;
    attachment.samples = vk::SampleCountFlagBits::e1;
    return attachment;
}

RenderState State(u32 colors) {
    RenderState state{};
    state.width = kSize;
    state.height = kSize;
    state.num_layers = 1;
    state.num_color_attachments = u16(colors);
    return state;
}

u32 Rgba(const std::vector<u8>& pixels, u32 x, u32 y) {
    u32 value;
    std::memcpy(&value, pixels.data() + (y * kSize + x) * 4, 4);
    return value;
}

constexpr u32 Pack(u32 r, u32 g, u32 b, u32 a) {
    return r | g << 8 | b << 16 | a << 24;
}

struct Results {
    std::map<std::string, std::vector<u8>> pixels;
};

// Sea Islands encodings (GCN 1.1, the PS4's ISA).
constexpr u32 Vintrp(u32 op, u32 vdst, u32 attr, u32 chan, u32 vsrc) {
    return (0x32u << 26) | (vdst << 18) | (op << 16) | (attr << 10) | (chan << 8) | vsrc;
}
constexpr u32 InterpP1(u32 vdst, u32 attr, u32 chan, u32 i) { return Vintrp(0, vdst, attr, chan, i); }
constexpr u32 InterpP2(u32 vdst, u32 attr, u32 chan, u32 j) { return Vintrp(1, vdst, attr, chan, j); }
constexpr u32 InterpMov(u32 vdst, u32 attr, u32 chan, u32 selector) { return Vintrp(2, vdst, attr, chan, selector); }
constexpr u32 Vop1(u32 op, u32 vdst, u32 src) { return (0x3Fu << 25) | (vdst << 17) | (op << 9) | (256 + src); }
constexpr u32 CvtF32U32(u32 vdst, u32 src) { return Vop1(6, vdst, src); }
constexpr u32 CvtU32F32(u32 vdst, u32 src) { return Vop1(7, vdst, src); }
constexpr u32 ExpMrt0 = (0x3Eu << 26) | (1u << 12) | (1u << 11) | 0xFu;
constexpr u32 ExpVgprs(u32 a, u32 b, u32 c, u32 d) { return a | (b << 8) | (c << 16) | (d << 24); }
constexpr u32 SMovVccHi = 0xBEEB03FFu;
constexpr u32 SEndPgm = 0xBF810000u;

// Input VGPRs: v0/v1 perspective centre I/J, v2/v3 perspective centroid, v4/v5 linear centre.
// Params (intel_gen9_interp.vert): 0 smooth (u, v, -, alpha), 1 flat ids, 2 linear, 3 integer 7.0.
constexpr u32 kPersp = 0, kCentroid = 2, kLinear = 4;

struct InterpolationShader {
    const char* name;
    std::vector<u32> code;
    bool per_vertex;
};

std::vector<InterpolationShader> InterpolationShaders() {
    return {
        {"uv, flat P0, alpha",
         {SMovVccHi, 0, InterpP1(8, 0, 0, kPersp), InterpP2(8, 0, 0, kPersp + 1),
          InterpP1(9, 0, 1, kPersp), InterpP2(9, 0, 1, kPersp + 1), InterpMov(10, 1, 0, 2),
          InterpP1(11, 0, 3, kPersp), InterpP2(11, 0, 3, kPersp + 1), ExpMrt0, ExpVgprs(8, 9, 10, 11),
          SEndPgm},
         false},
        {"linear, centroid, integer, flat",
         {SMovVccHi, 0, InterpP1(8, 2, 0, kLinear), InterpP2(8, 2, 0, kLinear + 1),
          InterpP1(9, 0, 0, kCentroid), InterpP2(9, 0, 0, kCentroid + 1), InterpP1(10, 3, 0, kPersp),
          InterpP2(10, 3, 0, kPersp + 1), CvtU32F32(10, 10), CvtF32U32(10, 10), InterpMov(11, 1, 1, 2),
          ExpMrt0, ExpVgprs(8, 9, 10, 11), SEndPgm},
         false},
        {"P10, P20, P0 of alpha, smooth v",
         {SMovVccHi, 0, InterpMov(8, 0, 3, 0), InterpMov(9, 0, 3, 1), InterpMov(10, 0, 3, 2),
          InterpP1(11, 0, 1, kPersp), InterpP2(11, 0, 1, kPersp + 1), ExpMrt0, ExpVgprs(8, 9, 10, 11),
          SEndPgm},
         true},
    };
}

Shader::RuntimeInfo InterpolationRuntime() {
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(Shader::HwStage::Fragment, Shader::SwStage::Fragment);
    auto& fs = runtime.hw.fs;
    for (auto* flags : {&fs.en_flags, &fs.addr_flags}) {
        flags->persp_center_ena = 1;
        flags->persp_centroid_ena = 1;
        flags->linear_center_ena = 1;
    }
    fs.num_inputs = 4;
    for (u32 i = 0; i < fs.num_inputs; ++i) {
        fs.inputs[i].param_index = u16(i);
    }
    fs.inputs[1].is_flat = 1;
    auto& mrt0 = fs.color_buffers[0];
    mrt0.data_format = AmdGpu::DataFormat::Format32_32_32_32;
    mrt0.num_format = AmdGpu::NumberFormat::Float;
    mrt0.export_format = AmdGpu::ShaderExportFormat::ABGR_32;
    mrt0.swizzle = {AmdGpu::CompSwizzle::Red, AmdGpu::CompSwizzle::Green, AmdGpu::CompSwizzle::Blue,
                    AmdGpu::CompSwizzle::Alpha};
    fs.mrt0_export_format = AmdGpu::ShaderExportFormat::ABGR_32;
    runtime.props.num_allocated_vgprs = 16;
    return runtime;
}

// The interpolation fields of PipelineCache's profile, from the same capabilities.
Shader::Profile InterpolationProfile(const Vulkan::Instance& instance, const GpuCompat::Capabilities& caps) {
    const auto route = GpuCompat::ChooseInterpolation(caps);
    Shader::Profile profile{};
    profile.max_viewport_width = instance.GetMaxViewportWidth();
    profile.max_viewport_height = instance.GetMaxViewportHeight();
    profile.max_shared_memory_size = instance.MaxComputeSharedMemorySize();
    profile.supported_spirv = 0x00010600;
    profile.subgroup_size = instance.SubgroupSize();
    profile.support_int8 = instance.IsShaderInt8Supported();
    profile.support_int16 = instance.IsShaderInt16Supported();
    profile.support_int64 = instance.IsShaderInt64Supported();
    profile.support_float16 = instance.IsShaderFloat16Supported();
    profile.support_float64 = instance.IsShaderFloat64Supported();
    profile.supports_amd_shader_explicit_vertex_parameter = caps.amd_explicit_vertex_parameter;
    profile.supports_fragment_shader_barycentric = caps.fragment_shader_barycentric;
    profile.needs_manual_interpolation = route.manual_interpolation;
    profile.needs_integer_interpolation_fix = route.integer_fix;
    return profile;
}

std::vector<u32> Recompile(const std::vector<u32>& code, u64 hash, const Shader::Profile& profile) {
    auto runtime = InterpolationRuntime();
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

// Vulkan's interpolation of intel_gen9_interp.vert at a pixel centre: screen-space (linear) and
// perspective-correct weights of the three vertices.
struct Weights {
    std::array<float, 3> linear;
    std::array<float, 3> persp;
};

Weights WeightsAt(u32 x, u32 y) {
    // Screen positions (0,0), (64,0), (0,64) with W 1, 2, 4.
    const double b1 = (x + 0.5) / 64.0, b2 = (y + 0.5) / 64.0, b0 = 1.0 - b1 - b2;
    const double q0 = b0, q1 = b1 / 2.0, q2 = b2 / 4.0, sum = q0 + q1 + q2;
    return {{float(b0), float(b1), float(b2)}, {float(q0 / sum), float(q1 / sum), float(q2 / sum)}};
}

std::array<float, 4> Expected(u32 shader, u32 x, u32 y, bool provoking_last) {
    const auto w = WeightsAt(x, y);
    const u32 provoking = provoking_last ? 2 : 0;
    switch (shader) {
    case 0:
        return {w.persp[1], w.persp[2], 10.f + 10.f * provoking, w.persp[0] + 0.5f * w.persp[2]};
    case 1:
        return {64.f * w.linear[1] + 32.f * w.linear[2], w.persp[1], 7.f, 100.f + 100.f * provoking};
    default:
        return {-1.f, -0.5f, 1.f, w.persp[2]};
    }
}

std::array<float, 4> Texel(const std::vector<u8>& pixels, u32 x, u32 y) {
    std::array<float, 4> value;
    std::memcpy(value.data(), pixels.data() + (y * kSize + x) * 16, 16);
    return value;
}

bool Near(float got, float want) {
    return std::abs(got - want) <= 2e-4f * std::max(1.f, std::abs(want));
}

// Renders each recompiled pixel shader and checks every pixel against Vulkan's interpolation rules.
// Returns the pixels by scene.
std::map<std::string, std::vector<u8>> RunInterpolation(Gpu& gpu, const Shader::Profile& profile,
                                                        const std::string& route, bool per_vertex_route) {
    std::map<std::string, std::vector<u8>> out;
    const auto shaders = InterpolationShaders();
    for (u32 s = 0; s < shaders.size(); ++s) {
        const auto& shader = shaders[s];
        if (shader.per_vertex && !per_vertex_route) {
            continue;
        }
        const auto spirv = Recompile(shader.code, 0x1A7E000000000000ull + s, profile);
        const auto module = gpu.Recompiled(spirv);
        for (const bool last : {false, true}) {
            if (shader.per_vertex && last) {
                continue;
            }
            auto& target = gpu.MakeImage(vk::Format::eR32G32B32A32Sfloat, kSize, kSize);
            gpu.Transition(target, vk::ImageLayout::eColorAttachmentOptimal);
            auto state = State(1);
            state.color_attachments[0] = ColorTarget(target, {-1.f, -1.f, -1.f, -1.f}, true);
            gpu.scheduler.BeginRendering(state);
            gpu.RecordTriangle(gpu.PipelineFor(state, module, false, true, last));
            gpu.scheduler.EndRendering();
            const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 16);
            std::string first_bad;
            for (u32 y = 0; y < kSize && first_bad.empty(); ++y) {
                for (u32 x = 0; x < kSize && first_bad.empty(); ++x) {
                    const auto got = Texel(pixels, x, y);
                    const auto want = Expected(s, x, y, last);
                    for (u32 c = 0; c < 4; ++c) {
                        const bool exact = (s == 0 && c == 2) || (s == 1 && c >= 2);
                        if (exact ? got[c] != want[c] : !Near(got[c], want[c])) {
                            first_bad = fmt::format(" (pixel {},{} channel {}: {} instead of {})", x, y,
                                                    c, got[c], want[c]);
                            break;
                        }
                    }
                }
            }
            const std::string scene =
                fmt::format("{}, provoking {}", shader.name, last ? "last" : "first");
            Check(first_bad.empty(), route + ": " + scene + first_bad);
            out[scene] = pixels;
        }
    }
    return out;
}

constexpr u32 ExpWord0(u32 target, bool done) {
    return (0x3Eu << 26) | (done ? 1u << 11 : 0u) | (target << 4) | 0xFu;
}

// R 1.5 and G 0.375 (11-bit, 5-bit exponent, 6-bit mantissa), B 6.0 (10-bit, 5-bit mantissa).
constexpr u32 kPackedVertex = 992u | 864u << 11 | 560u << 22;
constexpr std::array<float, 4> kPackedDecoded{1.5f, 0.375f, 6.f, 1.f};

AmdGpu::Buffer VertexSharp(AmdGpu::DataFormat format, u32 stride) {
    AmdGpu::Buffer sharp{};
    sharp.base_address = 16;
    sharp.stride = stride;
    sharp.num_records = 3;
    sharp.data_format = u32(format);
    sharp.num_format = u32(AmdGpu::NumberFormat::Float);
    sharp.dst_sel_x = u32(AmdGpu::CompSwizzle::Red);
    sharp.dst_sel_y = u32(AmdGpu::CompSwizzle::Green);
    sharp.dst_sel_z = u32(AmdGpu::CompSwizzle::Blue);
    sharp.dst_sel_w = u32(AmdGpu::CompSwizzle::Alpha);
    return sharp;
}

// A guest vertex shader whose fetch reads a B10G11R11 attribute (semantic 0) and a float4 position
// (semantic 1), exported as param 0 and the position, rendered with the production vertex input
// format rule. Returns the target's pixels.
std::vector<u8> RunPackedVertex(Gpu& gpu, const char* mode) {
    auto& instance = gpu.instance;
    auto profile = InterpolationProfile(instance, instance.GetGpuCapabilities());
    profile.unpack_packed_float_vertex_input =
        !instance.IsFormatSupported(kPacked, vk::FormatFeatureFlagBits2::eVertexBuffer);
    const std::vector<u32> code{SMovVccHi,         0, 0xBE802102u, ExpWord0(32, false), ExpVgprs(4, 5, 6, 7),
                                ExpWord0(12, true), ExpVgprs(8, 9, 10, 11), SEndPgm};
    Shader::RuntimeInfo runtime{};
    runtime.Initialize(Shader::HwStage::Vertex, Shader::SwStage::Vertex);
    runtime.props.num_allocated_vgprs = 16;
    Shader::Info info{};
    info.hw_stage = runtime.hw_stage;
    info.sw_stage = runtime.sw_stage;
    info.pgm_hash = 0x1A7E100000000000ull;
    info.pgm_base = reinterpret_cast<VAddr>(code.data());
    Shader::Gcn::FetchShaderSnapshot snapshot{.info = &info, .fetch = Shader::Gcn::FetchShaderData{}};
    snapshot.fetch->attributes.push_back({.semantic = 0, .dest_vgpr = 4, .num_elements = 4, .dword_offset = 0});
    snapshot.fetch->attributes.push_back({.semantic = 1, .dest_vgpr = 8, .num_elements = 4, .dword_offset = 4});
    snapshot.buffers = {VertexSharp(AmdGpu::DataFormat::Format10_11_11, 4),
                        VertexSharp(AmdGpu::DataFormat::Format32_32_32_32, 16)};
    std::vector<u32> spirv;
    {
        Shader::Gcn::ScopedFetchShaderSnapshot use_snapshot{snapshot};
        Shader::Pools pools;
        const auto program = Shader::TranslateProgram(std::span<const u32>{code}, pools, info, runtime, profile);
        Shader::Backend::Bindings bindings{};
        spirv = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime, program, bindings);
    }
    std::array<vk::VertexInputAttributeDescription, 2> attributes{};
    std::array<vk::VertexInputBindingDescription, 2> bindings{};
    for (u32 i = 0; i < 2; ++i) {
        const auto& sharp = snapshot.buffers[i];
        attributes[i] = {
            .location = i,
            .binding = i,
            .format = Vulkan::LiverpoolToVK::VertexInputFormat(
                Vulkan::LiverpoolToVK::SurfaceFormat(sharp.GetDataFmt(), sharp.GetNumberFmt()),
                profile.unpack_packed_float_vertex_input),
        };
        bindings[i] = {.binding = i, .stride = sharp.GetStride()};
    }
    const vk::PipelineVertexInputStateCreateInfo fetch{
        .vertexBindingDescriptionCount = 2,
        .pVertexBindingDescriptions = bindings.data(),
        .vertexAttributeDescriptionCount = 2,
        .pVertexAttributeDescriptions = attributes.data(),
    };
    const std::array<u32, 3> packed{kPackedVertex, kPackedVertex, kPackedVertex};
    const std::array<float, 12> positions{-1.f, -1.f, 0.f, 1.f, 3.f, -1.f, 0.f, 1.f, -1.f, 3.f, 0.f, 1.f};
    const std::array buffers{gpu.VertexBuffer(packed.data(), sizeof(packed)),
                             gpu.VertexBuffer(positions.data(), sizeof(positions))};

    auto& target = gpu.MakeImage(vk::Format::eR32G32B32A32Sfloat, kSize, kSize);
    gpu.Transition(target, vk::ImageLayout::eColorAttachmentOptimal);
    auto state = State(1);
    state.color_attachments[0] = ColorTarget(target, {-1.f, -1.f, -1.f, -1.f}, true);
    gpu.scheduler.BeginRendering(state);
    gpu.RecordVertices(gpu.PipelineFor(state, gpu.Flat(), false, true, false, gpu.Recompiled(spirv), &fetch),
                       buffers);
    gpu.scheduler.EndRendering();
    const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 16);
    bool ok = true;
    for (u32 y = 0; y < kSize && ok; ++y) {
        for (u32 x = 0; x < kSize && ok; ++x) {
            ok = Texel(pixels, x, y) == kPackedDecoded;
        }
    }
    const auto seen = Texel(pixels, 5, 5);
    Check(ok, fmt::format("{}: B10G11R11 vertex attribute {} reaches the pixel as 1.5, 0.375, 6, 1 (got {}, {}, {}, {})",
                          mode, profile.unpack_packed_float_vertex_input ? "decoded in the shader" : "fetched natively",
                          seen[0], seen[1], seen[2], seen[3]));
    return pixels;
}

bool SameWithin(const std::vector<u8>& a, const std::vector<u8>& b) {
    for (u32 y = 0; y < kSize; ++y) {
        for (u32 x = 0; x < kSize; ++x) {
            const auto l = Texel(a, x, y), r = Texel(b, x, y);
            for (u32 c = 0; c < 4; ++c) {
                if (!Near(l[c], r[c])) {
                    return false;
                }
            }
        }
    }
    return true;
}

void Run(Gpu& gpu, const char* mode, Results& out) {
    auto& sched = gpu.scheduler;
    const auto color_layout = vk::ImageLayout::eColorAttachmentOptimal;
    const auto depth_layout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
    const auto name = [&](const char* what) { return std::string(mode) + ": " + what; };

    // Text: an R8 font atlas, alpha-blended over a cleared target.
    {
        auto& atlas = gpu.MakeImage(vk::Format::eR8Unorm, 8, 8);
        std::vector<u8> glyphs(64);
        for (u32 y = 0; y < 8; ++y) {
            for (u32 x = 0; x < 8; ++x) {
                glyphs[y * 8 + x] = ((x >> 1) + (y >> 1)) & 1 ? 255 : 0;
            }
        }
        gpu.Upload(atlas, glyphs, 8, 8);
        gpu.Transition(atlas, vk::ImageLayout::eShaderReadOnlyOptimal);
        auto& target = gpu.MakeImage(kColor, kSize, kSize);
        gpu.Transition(target, color_layout);
        auto state = State(1);
        state.color_attachments[0] = ColorTarget(target, {0.f, 0.f, 1.f, 1.f}, true);
        sched.BeginRendering(state);
        gpu.Record({.pipeline = gpu.PipelineFor(state, gpu.Text(), true),
                    .push = {kFull, {1.f, 1.f, 0.f, 1.f}, 0.f},
                    .texture = atlas.view});
        sched.EndRendering();
        const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 4);
        bool ok = true;
        for (u32 y = 0; y < kSize && ok; ++y) {
            for (u32 x = 0; x < kSize && ok; ++x) {
                const bool ink = glyphs[(y / 4) * 8 + x / 4] != 0;
                ok = Rgba(pixels, x, y) == (ink ? Pack(255, 255, 0, 255) : Pack(0, 0, 255, 255));
            }
        }
        Check(ok, name("alpha-blended R8 font atlas text"));
        out.pixels["text"] = pixels;
    }

    // MRT hole: slot 0 unbound, slot 1 cleared and drawn, depth/stencil cleared.
    {
        auto& target = gpu.MakeImage(kColor, kSize, kSize);
        auto& ds = gpu.MakeImage(kDepth, kSize, kSize);
        gpu.Transition(target, color_layout);
        gpu.Transition(ds, depth_layout);
        auto state = State(2);
        state.color_attachments[1] = ColorTarget(target, {0.2f, 0.4f, 0.6f, 1.f}, true);
        state.depth_stencil_attachment = DepthTarget(ds, true, true, 0.25f, 7);
        sched.BeginRendering(state);
        gpu.Record({.pipeline = gpu.PipelineFor(state, gpu.Solid(), false),
                    .push = {kLeft, {1.f, 0.f, 0.2f, 0.4f}, 0.f}});
        sched.EndRendering();
        const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 4);
        const auto depth = gpu.Read(ds, vk::ImageAspectFlagBits::eDepth, 4);
        const auto stencil = gpu.Read(ds, vk::ImageAspectFlagBits::eStencil, 1);
        float d;
        std::memcpy(&d, depth.data(), 4);
        Check(Rgba(pixels, 24, 5) == Pack(51, 102, 153, 255), name("MRT hole: slot 1 clear value"));
        Check(Rgba(pixels, 4, 5) == Pack(51, 0, 255, 102), name("MRT hole: output 1 lands in slot 1"));
        Check(d == 0.25f, name("MRT hole: depth clear value"));
        Check(stencil[0] == 7, name("MRT hole: stencil clear value"));
        out.pixels["mrt"] = pixels;
    }

    // Stencil written, then a depth-only pass on the same D32S8 image, then a stencil + depth test.
    {
        auto& target = gpu.MakeImage(kColor, kSize, kSize);
        auto& ds = gpu.MakeImage(kDepth, kSize, kSize);
        gpu.Transition(target, color_layout);
        gpu.Transition(ds, depth_layout);
        auto mask = State(1);
        mask.depth_stencil_attachment = DepthTarget(ds, true, true, 1.f, 0);
        sched.BeginRendering(mask);
        gpu.Record({.pipeline = gpu.PipelineFor(mask, gpu.Solid(), false),
                    .push = {kLeft, {}, 0.f},
                    .stencil = true,
                    .pass_op = vk::StencilOp::eReplace,
                    .reference = 1});
        sched.EndRendering();
        auto depth_only = State(0);
        depth_only.depth_stencil_attachment = DepthTarget(ds, true, false);
        sched.BeginRendering(depth_only);
        gpu.Record({.pipeline = gpu.PipelineFor(depth_only, gpu.Solid(), false),
                    .push = {kFull, {}, 0.5f},
                    .depth_test = true,
                    .depth_write = true});
        sched.EndRendering();
        auto masked = State(1);
        masked.color_attachments[0] = ColorTarget(target, {0.f, 0.f, 0.f, 1.f}, true);
        masked.depth_stencil_attachment = DepthTarget(ds, true, true);
        sched.BeginRendering(masked);
        gpu.Record({.pipeline = gpu.PipelineFor(masked, gpu.Solid(), false),
                    .push = {kFull, {1.f, 0.f, 0.f, 1.f}, 0.5f},
                    .depth_test = true,
                    .depth_op = vk::CompareOp::eEqual,
                    .stencil = true,
                    .stencil_op = vk::CompareOp::eEqual,
                    .reference = 1});
        sched.EndRendering();
        const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 4);
        Check(Rgba(pixels, 4, 16) == Pack(255, 0, 0, 255),
              name("stencil mask survives a depth-only pass"));
        Check(Rgba(pixels, 28, 16) == Pack(0, 0, 0, 255), name("stencil mask keeps its outside"));
        out.pixels["stencil-after-depth"] = pixels;
    }

    // Depth written, then a stencil-only pass on the same image, then a depth + stencil test.
    {
        auto& target = gpu.MakeImage(kColor, kSize, kSize);
        auto& ds = gpu.MakeImage(kDepth, kSize, kSize);
        gpu.Transition(target, color_layout);
        gpu.Transition(ds, depth_layout);
        auto depth_pass = State(0);
        depth_pass.depth_stencil_attachment = DepthTarget(ds, true, true, 1.f, 0);
        sched.BeginRendering(depth_pass);
        gpu.Record({.pipeline = gpu.PipelineFor(depth_pass, gpu.Solid(), false),
                    .push = {kFull, {}, 0.25f},
                    .depth_test = true,
                    .depth_write = true});
        sched.EndRendering();
        auto stencil_only = State(0);
        stencil_only.depth_stencil_attachment = DepthTarget(ds, false, true);
        sched.BeginRendering(stencil_only);
        gpu.Record({.pipeline = gpu.PipelineFor(stencil_only, gpu.Solid(), false),
                    .push = {kRight, {}, 0.f},
                    .stencil = true,
                    .pass_op = vk::StencilOp::eReplace,
                    .reference = 2});
        sched.EndRendering();
        auto tested = State(1);
        tested.color_attachments[0] = ColorTarget(target, {0.f, 0.f, 0.f, 1.f}, true);
        tested.depth_stencil_attachment = DepthTarget(ds, true, true);
        sched.BeginRendering(tested);
        gpu.Record({.pipeline = gpu.PipelineFor(tested, gpu.Solid(), false),
                    .push = {kFull, {0.f, 1.f, 0.f, 1.f}, 0.25f},
                    .depth_test = true,
                    .depth_op = vk::CompareOp::eEqual,
                    .stencil = true,
                    .stencil_op = vk::CompareOp::eEqual,
                    .reference = 2});
        sched.EndRendering();
        const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 4);
        Check(Rgba(pixels, 28, 16) == Pack(0, 255, 0, 255),
              name("depth survives a stencil-only pass"));
        Check(Rgba(pixels, 4, 16) == Pack(0, 0, 0, 255), name("depth test keeps the unmasked half"));
        out.pixels["depth-after-stencil"] = pixels;
    }

    // Content preserved between two passes on the same target.
    {
        auto& target = gpu.MakeImage(kColor, kSize, kSize);
        gpu.Transition(target, color_layout);
        auto first = State(1);
        first.color_attachments[0] = ColorTarget(target, {0.f, 0.f, 0.f, 1.f}, true);
        sched.BeginRendering(first);
        gpu.Record({.pipeline = gpu.PipelineFor(first, gpu.Solid(), false),
                    .push = {kLeft, {1.f, 1.f, 1.f, 1.f}, 0.f}});
        sched.EndRendering();
        auto second = State(1);
        second.color_attachments[0] = ColorTarget(target);
        sched.BeginRendering(second);
        gpu.Record({.pipeline = gpu.PipelineFor(second, gpu.Solid(), false),
                    .push = {kRight, {0.6f, 0.6f, 0.6f, 1.f}, 0.f}});
        sched.EndRendering();
        const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 4);
        Check(Rgba(pixels, 4, 16) == Pack(255, 255, 255, 255), name("first pass kept by the second"));
        Check(Rgba(pixels, 28, 16) == Pack(153, 153, 153, 255), name("second pass drawn"));
        out.pixels["preserve"] = pixels;
    }

    // B10G11R11 render target, the HDR format both Intel logs create pipelines for.
    {
        auto& target = gpu.MakeImage(kPacked, kSize, kSize);
        gpu.Transition(target, color_layout);
        auto state = State(1);
        state.color_attachments[0] = ColorTarget(target, {0.f, 0.f, 0.f, 0.f}, true);
        sched.BeginRendering(state);
        gpu.Record({.pipeline = gpu.PipelineFor(state, gpu.Solid(), false),
                    .push = {kLeft, {0.5f, 0.25f, 2.f, 1.f}, 0.f}});
        sched.EndRendering();
        const auto pixels = gpu.Read(target, vk::ImageAspectFlagBits::eColor, 4);
        Check(Rgba(pixels, 4, 16) == (896u | 832u << 11 | 512u << 22),
              name("B10G11R11 color attachment value"));
        Check(Rgba(pixels, 28, 16) == 0u, name("B10G11R11 clear value"));
        out.pixels["packed"] = pixels;
    }
}

void SetEmulation(bool on) {
#ifdef _WIN32
    _putenv_s("SOS_EMULATE_GPU", on ? "intel-gen9" : "");
#else
    if (on) {
        setenv("SOS_EMULATE_GPU", "intel-gen9", 1);
    } else {
        unsetenv("SOS_EMULATE_GPU");
    }
#endif
}

bool HasExtension(const Vulkan::Instance& instance, std::string_view name) {
    for (const auto& extension : instance.GetAvailableExtensions()) {
        if (extension == name) {
            return true;
        }
    }
    return false;
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Results dynamic_results;
    Results classic_results;
    {
        SetEmulation(false);
        Gpu gpu;
        std::printf("  device: %s\n", std::string(gpu.instance.GetModelName()).c_str());
        Check(!gpu.instance.UsesClassicRenderPass(), "the native device keeps Dynamic Rendering");
        Run(gpu, "dynamic rendering", dynamic_results);

        const auto caps = gpu.instance.GetGpuCapabilities();
        const bool per_vertex = caps.fragment_shader_barycentric || caps.amd_explicit_vertex_parameter;
        const auto native = RunInterpolation(gpu, InterpolationProfile(gpu.instance, caps),
                                             "native interpolation route", per_vertex);
        const GpuCompat::Capabilities intel{.vendor_id = 0x8086, .provoking_vertex = true};
        const auto fallback = RunInterpolation(gpu, InterpolationProfile(gpu.instance, intel),
                                               "fallback interpolation on the native device", false);
        for (const auto& [scene, pixels] : fallback) {
            Check(SameWithin(pixels, native.at(scene)),
                  "fallback interpolation matches the native route: " + scene);
            dynamic_results.pixels["interpolation " + scene] = pixels;
        }
        dynamic_results.pixels["packed vertex"] = RunPackedVertex(gpu, "native device");
    }
    {
        SetEmulation(true);
        Gpu gpu;
        const auto& instance = gpu.instance;
        Check(instance.UsesClassicRenderPass(), "the Intel Gen9 profile selects Classic Render Pass");
        Check(!instance.IsVertexInputDynamicState() &&
                  instance.GetVertexInputMode() == Vulkan::VertexInputRoute::Mode::Fixed,
              "the Intel Gen9 profile keeps vertex formats and strides in the pipeline");
        Check(!HasExtension(instance, "VK_KHR_fragment_shader_barycentric") &&
                  !HasExtension(instance, "VK_AMD_shader_explicit_vertex_parameter"),
              "the Intel Gen9 profile has no barycentric extension (fallback interpolation)");
        Check(!HasExtension(instance, "VK_EXT_extended_dynamic_state3") &&
                  !instance.IsAttachmentFeedbackLoopLayoutSupported(),
              "the Intel Gen9 profile has no dynamic state 3 or feedback loop layout");
        Check(!instance.IsFormatSupported(kPacked, vk::FormatFeatureFlagBits2::eVertexBuffer) &&
                  instance.IsFormatSupported(kPacked, vk::FormatFeatureFlagBits2::eColorAttachment),
              "the Intel Gen9 profile has B10G11R11 attachments without vertex fetch");
        Check(instance.GetSupportedFormat(vk::Format::eR8Srgb,
                                          vk::FormatFeatureFlagBits2::eSampledImage) ==
                  vk::Format::eR8Unorm,
              "the Intel Gen9 profile samples R8 sRGB through R8 UNORM");
        Check(instance.GetSupportedFormat(vk::Format::eD16UnormS8Uint,
                                          vk::FormatFeatureFlagBits2::eDepthStencilAttachment) !=
                  vk::Format::eD16UnormS8Uint,
              "the Intel Gen9 profile replaces D16S8 attachments");
        Run(gpu, "classic render pass", classic_results);
        const auto caps = instance.GetGpuCapabilities();
        const auto route = GpuCompat::ChooseInterpolation(caps);
        Check(route.interpolation == GpuCompat::Interpolation::Fallback && route.integer_fix &&
                  !route.manual_interpolation && caps.provoking_vertex,
              "the Intel Gen9 profile takes driver interpolation with the integer fix and provoking vertex");
        for (const auto& [scene, pixels] :
             RunInterpolation(gpu, InterpolationProfile(instance, caps), "Intel Gen9 profile", false)) {
            classic_results.pixels["interpolation " + scene] = pixels;
        }
        classic_results.pixels["packed vertex"] = RunPackedVertex(gpu, "Intel Gen9 profile");
        SetEmulation(false);
    }
    for (const auto& [scene, pixels] : dynamic_results.pixels) {
        Check(classic_results.pixels[scene] == pixels,
              "classic render pass matches dynamic rendering: " + scene);
    }
    std::printf("intel-gen9 render: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
