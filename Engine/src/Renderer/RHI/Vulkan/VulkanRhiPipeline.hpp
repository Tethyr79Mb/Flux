#pragma once

// RHI::Pipeline sur un Vk::Pipeline.

#include "Flux/Renderer/RHI/Pipeline.hpp"
#include "Renderer/RHI/Vulkan/VulkanPipeline.hpp"

#include <cstdint>
#include <utility>

namespace Flux::Vk {
    // Le layout « pushed » d'un pipeline (BindGroupLayoutDesc::pushed) : ce qu'il faut à CommandList::PushResources.
    struct PushedLayout
    {
        VkDescriptorSetLayout layout = VK_NULL_HANDLE; // VK_NULL_HANDLE : le pipeline n'en a pas
        std::uint32_t index = 0;
        std::uint32_t bindingCount = 0;
    };

    class RhiPipeline final : public RHI::Pipeline {
        public:
        RhiPipeline(Vk::Pipeline pipeline, const PushedLayout& pushed) : m_pipeline(std::move(pipeline)), m_pushed(pushed) {}
        const Vk::Pipeline& Get() const { return m_pipeline; }
        const PushedLayout& GetPushedLayout() const { return m_pushed; }

        private:
        Vk::Pipeline m_pipeline;
        PushedLayout m_pushed;
    };
}
