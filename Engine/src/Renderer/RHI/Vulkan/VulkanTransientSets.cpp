#include "Renderer/RHI/Vulkan/VulkanTransientSets.hpp"

#include "Flux/Renderer/RHI/BindGroup.hpp"

#include <array>

namespace Flux::Vk {
    namespace {
        // Une passe plein écran prend un set : un pool suffit à presque tous les command buffers.
        constexpr std::uint32_t SetsPerPool = 64;
        // Par type et par pool ; au moins MaxPushedResources, pour qu'un pool neuf suffise toujours à un set.
        constexpr std::uint32_t DescriptorsPerType = 4 * SetsPerPool;
        static_assert(DescriptorsPerType >= RHI::MaxPushedResources);
    }

    TransientSets::~TransientSets() {
        for (VkDescriptorPool pool : m_pools) {
            vkDestroyDescriptorPool(m_device, pool, nullptr);
        }
    }

    VkDescriptorSet TransientSets::Allocate(VkDescriptorSetLayout layout) {
        for (;; ++m_current) {
            const bool fresh = m_current == m_pools.size();
            if (fresh) {
                constexpr std::array sizes{VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, DescriptorsPerType},
                                           VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, DescriptorsPerType},
                                           VkDescriptorPoolSize{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, DescriptorsPerType}};
                VkDescriptorPoolCreateInfo poolInfo{};
                poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
                poolInfo.maxSets = SetsPerPool;
                poolInfo.poolSizeCount = static_cast<std::uint32_t>(sizes.size());
                poolInfo.pPoolSizes = sizes.data();
                VkDescriptorPool pool = VK_NULL_HANDLE;
                if (!Check(vkCreateDescriptorPool(m_device, &poolInfo, nullptr, &pool), "vkCreateDescriptorPool")) {
                    return VK_NULL_HANDLE;
                }
                m_pools.push_back(pool);
            }
            VkDescriptorSetAllocateInfo allocateInfo{};
            allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            allocateInfo.descriptorPool = m_pools[m_current];
            allocateInfo.descriptorSetCount = 1;
            allocateInfo.pSetLayouts = &layout;
            VkDescriptorSet set = VK_NULL_HANDLE;
            const VkResult result = vkAllocateDescriptorSets(m_device, &allocateInfo, &set);
            if (result == VK_SUCCESS) {
                return set;
            }
            // Pool plein : le suivant. Toute autre erreur, ou un pool neuf qui refuse, ne s'arrangera pas en insistant.
            if (fresh || (result != VK_ERROR_OUT_OF_POOL_MEMORY && result != VK_ERROR_FRAGMENTED_POOL)) {
                Check(result, "vkAllocateDescriptorSets");
                return VK_NULL_HANDLE;
            }
        }
    }

    void TransientSets::Reset() {
        for (std::size_t i = 0; i < m_pools.size() && i <= m_current; ++i) {
            vkResetDescriptorPool(m_device, m_pools[i], 0);
        }
        m_current = 0;
    }
}
