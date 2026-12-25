#pragma once

#include "Renderer/RHI/Vulkan/Vulkan.hpp"

#include <cstddef>
#include <vector>

namespace Flux::Vk {
    // Repli des push descriptors : descriptor sets d'un command buffer, pris à la suite et tous rendus d'un coup quand le
    // GPU l'a fini. Pools créés au premier besoin puis gardés (rien par image). Un fil à la fois, comme le command buffer.
    class TransientSets {
        public:
        explicit TransientSets(VkDevice device) : m_device(device) {}
        ~TransientSets();

        TransientSets(const TransientSets&) = delete;
        TransientSets& operator=(const TransientSets&) = delete;

        // Un set de ce layout (textures et buffers, RHI::MaxPushedResources au plus), valable jusqu'à Reset.
        // VK_NULL_HANDLE sur une erreur, signalée au journal.
        VkDescriptorSet Allocate(VkDescriptorSetLayout layout);
        void Reset();
        VkDevice GetDevice() const { return m_device; }

        private:
        VkDevice m_device;
        std::vector<VkDescriptorPool> m_pools;
        std::size_t m_current = 0; // pool en cours ; ceux d'avant sont pleins
    };
}
