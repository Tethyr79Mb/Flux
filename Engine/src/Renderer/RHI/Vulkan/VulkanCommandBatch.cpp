#include "Renderer/RHI/Vulkan/VulkanCommandBatch.hpp"

#include "Renderer/RHI/Vulkan/VulkanDevice.hpp"
#include "Renderer/RHI/Vulkan/VulkanTimestamps.hpp"

#include <utility>

namespace Flux::Vk {
    CommandBatch::~CommandBatch() {
        for (const std::vector<Slot>* slots : {&m_slots, &m_secondarySlots, &m_asyncSlots}) {
            for (const Slot& slot : *slots) {
                vkDestroyCommandPool(m_device.GetHandle(), slot.pool, nullptr);
            }
        }
    }

    bool CommandBatch::Reserve(std::vector<Slot>& slots, std::uint32_t count, VkCommandBufferLevel level, std::uint32_t family) {
        const VkDevice device = m_device.GetHandle();
        while (slots.size() < count) {
            Slot slot;
            VkCommandPoolCreateInfo poolInfo{};
            poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
            poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
            poolInfo.queueFamilyIndex = family;
            if (!Check(vkCreateCommandPool(device, &poolInfo, nullptr, &slot.pool), "vkCreateCommandPool")) {
                return false;
            }
            VkCommandBufferAllocateInfo allocateInfo{};
            allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            allocateInfo.commandPool = slot.pool;
            allocateInfo.level = level;
            allocateInfo.commandBufferCount = 1;
            if (!Check(vkAllocateCommandBuffers(device, &allocateInfo, &slot.buffer), "vkAllocateCommandBuffers")) {
                vkDestroyCommandPool(device, slot.pool, nullptr);
                return false;
            }
            if (!m_device.GetPushDescriptorSet()) {
                slot.sets = std::make_unique<TransientSets>(device);
            }
            slots.push_back(std::move(slot));
        }
        return true;
    }

    void CommandBatch::Reset(const Slot& slot) const {
        vkResetCommandPool(m_device.GetHandle(), slot.pool, 0);
        if (slot.sets) {
            slot.sets->Reset();
        }
    }

    CommandTarget CommandBatch::Open(const Slot& slot) {
        const VkCommandBuffer buffer = slot.buffer;
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(buffer, &beginInfo);
        m_order.push_back(buffer);
        return {buffer, slot.sets.get()};
    }

    void CommandBatch::StampPart(VkCommandBuffer commands, std::uint32_t part, bool end) const {
        if (m_queryPool == VK_NULL_HANDLE || (m_parts[part].compute && !m_device.HasComputeTimestamps())) {
            return;
        }
        vkCmdWriteTimestamp2(commands, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, m_queryPool, Timestamps::GetPartQuery(part, end));
    }

    bool CommandBatch::Close(RhiCommandList& list, std::uint32_t endedPart) const {
        // Une étape ouverte finirait après les listes qui suivent : fermée ici, la suivante la remplace. Les barrières
        // en attente partent avant elles, comme elles ont été posées.
        list.FlushBarriers();
        list.EndStep();
        if (endedPart != NoPart) {
            StampPart(list.GetHandle(), endedPart, true);
        }
        return Check(vkEndCommandBuffer(list.GetHandle()), "vkEndCommandBuffer");
    }

    void CommandBatch::BeginPart(bool compute, bool waitsCompute) {
        m_parts.push_back({{}, compute, waitsCompute});
        m_partStarts.push_back(m_order.size());
    }

    CommandTarget CommandBatch::Begin(VkQueryPool queryPool) {
        m_queryPool = queryPool;
        for (std::uint32_t i = 0; i < m_used; ++i) {
            Reset(m_slots[i]);
        }
        m_used = 0;
        m_listCount = 0;
        m_order.clear();
        m_parts.clear();
        m_partStarts.clear();
        for (std::uint32_t i = 0; i < m_asyncUsed; ++i) {
            Reset(m_asyncSlots[i]);
        }
        m_asyncUsed = 0;
        m_asyncPending = false;
        for (std::uint32_t i = 0; i < m_secondaryUsed; ++i) {
            Reset(m_secondarySlots[i]);
        }
        m_secondaryUsed = 0;
        if (!Reserve(m_slots, 1, VK_COMMAND_BUFFER_LEVEL_PRIMARY, m_device.GetGraphicsQueueFamily())) {
            return {};
        }
        // Le plus grand lot possible, une fois : plus d'allocation ensuite.
        m_order.reserve(2 * RHI::MaxParallelCommandLists + 1 + 3 * RHI::MaxAsyncCommandLists);
        BeginPart(false, false);
        const CommandTarget first = Open();
        if (m_queryPool != VK_NULL_HANDLE) {
            vkCmdResetQueryPool(first.buffer, m_queryPool, 0, Timestamps::CopyQuery);
        }
        StampPart(first.buffer, 0, false);
        return first;
    }

    std::span<RHI::CommandList* const> CommandBatch::Fork(RhiCommandList& main, std::uint32_t count) {
        if (count == 0 || m_listCount + count > RHI::MaxParallelCommandLists
            || !Reserve(m_slots, m_used + count + 1, VK_COMMAND_BUFFER_LEVEL_PRIMARY, m_device.GetGraphicsQueueFamily())) {
            return {};
        }
        if (!Close(main)) {
            return {};
        }
        const std::uint32_t first = m_listCount;
        for (std::uint32_t i = 0; i < count; ++i) {
            RhiCommandList& list = m_lists[m_listCount];
            list.BeginParallel(Open(), main);
            m_listPointers[m_listCount++] = &list;
        }
        main.ContinueIn(Open());
        return {m_listPointers.data() + first, count};
    }

    RHI::CommandList* CommandBatch::ForkAsync(RhiCommandList& main) {
        if (!m_device.HasComputeQueue() || m_asyncUsed == RHI::MaxAsyncCommandLists
            || !Reserve(m_asyncSlots, m_asyncUsed + 1, VK_COMMAND_BUFFER_LEVEL_PRIMARY, m_device.GetComputeQueue().GetFamily())
            || !Reserve(m_slots, m_used + 1, VK_COMMAND_BUFFER_LEVEL_PRIMARY, m_device.GetGraphicsQueueFamily())
            || !Close(main, CurrentPart())) {
            return nullptr;
        }
        BeginPart(true, false);
        RhiCommandList& list = m_asyncLists[m_asyncUsed];
        list.BeginAsync(Open(m_asyncSlots[m_asyncUsed]), main, m_device.HasComputeTimestamps());
        StampPart(list.GetHandle(), CurrentPart(), false);
        m_asyncPartIndices[m_asyncUsed++] = CurrentPart();
        BeginPart(false, false);
        main.ContinueIn(Open());
        StampPart(main.GetHandle(), CurrentPart(), false);
        m_asyncPending = true;
        return &list;
    }

    void CommandBatch::JoinAsync(RhiCommandList& main) {
        if (!m_asyncPending) {
            return;
        }
        m_asyncPending = false;
        if (!Reserve(m_slots, m_used + 1, VK_COMMAND_BUFFER_LEVEL_PRIMARY, m_device.GetGraphicsQueueFamily())
            || !Close(main, CurrentPart())) {
            m_parts.back().waitsCompute = true; // sans nouveau morceau, celui-ci attend dès son début : juste, moins vite
            return;
        }
        BeginPart(false, true);
        main.ContinueIn(Open());
        StampPart(main.GetHandle(), CurrentPart(), false);
    }

    std::span<RHI::CommandList* const> CommandBatch::OpenSecondaries(const RhiCommandList& owner,
                                                                    const VkCommandBufferInheritanceRenderingInfo& rendering,
                                                                    std::uint32_t count) {
        const std::scoped_lock lock(m_secondaryMutex);
        if (count == 0 || m_secondaryUsed + count > RHI::MaxSecondaryCommandLists
            || !Reserve(m_secondarySlots, m_secondaryUsed + count, VK_COMMAND_BUFFER_LEVEL_SECONDARY,
                        m_device.GetGraphicsQueueFamily())) {
            return {};
        }
        VkCommandBufferInheritanceInfo inheritance{};
        inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
        inheritance.pNext = &rendering;
        VkCommandBufferBeginInfo beginInfo{};
        beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
        beginInfo.pInheritanceInfo = &inheritance;
        const std::uint32_t first = m_secondaryUsed;
        for (std::uint32_t i = first; i < first + count; ++i) {
            if (!Check(vkBeginCommandBuffer(m_secondarySlots[i].buffer, &beginInfo), "vkBeginCommandBuffer")) {
                m_secondaryUsed = first + count; // ceux déjà ouverts sont vidés au prochain Begin
                return {};
            }
            m_secondaryLists[i].BeginSecondary({m_secondarySlots[i].buffer, m_secondarySlots[i].sets.get()}, owner);
            m_secondaryPointers[i] = &m_secondaryLists[i];
        }
        m_secondaryUsed += count;
        return {m_secondaryPointers.data() + first, count};
    }

    bool CommandBatch::End(RhiCommandList& main) {
        bool ended = true;
        if (std::exchange(m_asyncPending, false)) {
            m_parts.back().waitsCompute = true; // la fin du lot couvre toujours ses calculs
        }
        for (std::size_t p = 0; p < m_parts.size(); ++p) {
            const std::size_t end = p + 1 < m_parts.size() ? m_partStarts[p + 1] : m_order.size();
            m_parts[p].commands = std::span(m_order).subspan(m_partStarts[p], end - m_partStarts[p]);
        }
        for (std::uint32_t i = 0; i < m_asyncUsed; ++i) {
            ended = Close(m_asyncLists[i], m_asyncPartIndices[i]) && ended;
        }
        for (std::uint32_t i = 0; i < m_listCount; ++i) {
            ended = Close(m_lists[i]) && ended;
        }
        main.FlushBarriers();
        StampPart(main.GetHandle(), CurrentPart(), true);
        return Check(vkEndCommandBuffer(main.GetHandle()), "vkEndCommandBuffer") && ended;
    }

    TimestampMask CommandBatch::GetWrittenTimestamps(const RhiCommandList& main) const {
        TimestampMask written = main.GetWrittenTimestamps();
        for (std::uint32_t i = 0; i < m_listCount; ++i) {
            written |= m_lists[i].GetWrittenTimestamps();
        }
        for (std::uint32_t i = 0; i < m_asyncUsed; ++i) {
            written |= m_asyncLists[i].GetWrittenTimestamps();
        }
        return written;
    }
}
