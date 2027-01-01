#pragma once

#include "Flux/Renderer/RHI/CommandList.hpp"
#include "Renderer/RHI/Vulkan/Vulkan.hpp"
#include "Renderer/RHI/Vulkan/VulkanDevice.hpp"
#include "Renderer/RHI/Vulkan/VulkanRhiCommandList.hpp"
#include "Renderer/RHI/Vulkan/VulkanTransientSets.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace Flux::Vk {
    // Command buffers d'une soumission (une image en vol, ou Device::Submit), dans l'ordre où le GPU les joue : la
    // liste principale, coupée à chaque Fork, et entre ses morceaux les listes parallèles. Un pool par command buffer,
    // parce qu'un pool ne sert qu'à un fil à la fois ; pools créés au premier besoin puis gardés (rien par image).
    // Avec une file de calcul, ForkAsync et JoinAsync coupent cette suite en morceaux soumis à part (GetParts).
    class CommandBatch {
        public:
        explicit CommandBatch(const Device& device) : m_device(device) {}
        ~CommandBatch();

        CommandBatch(const CommandBatch&) = delete;
        CommandBatch& operator=(const CommandBatch&) = delete;

        // Le GPU a fini la soumission précédente de ce lot : pools vidés, premier command buffer ouvert, à donner à la
        // liste principale (RhiCommandList::Begin). Command buffer nul sur une erreur.
        // queryPool (Timestamps) : remis à zéro, puis l'heure du début et de la fin de chaque morceau y est notée.
        CommandTarget Begin(VkQueryPool queryPool = VK_NULL_HANDLE);
        // RhiCommandList::Fork de la liste principale `main` : sa partie enregistrée est fermée, `count` listes
        // parallèles ouvertes à sa suite, et `main` continue dans un nouveau command buffer après elles.
        std::span<RHI::CommandList* const> Fork(RhiCommandList& main, std::uint32_t count);
        // RhiCommandList::ForkAsync : morceau de calcul après la partie enregistrée de `main`, qui continue dans un
        // nouveau morceau graphique. Nul sans file de calcul, au-delà de MaxAsyncCommandLists ou sur une erreur.
        RHI::CommandList* ForkAsync(RhiCommandList& main);
        // RhiCommandList::JoinAsync : `main` continue dans un morceau graphique qui attend les calculs.
        void JoinAsync(RhiCommandList& main);
        // Ferme le dernier morceau de `main` et les autres listes. Ensuite : GetParts, à soumettre.
        bool End(RhiCommandList& main);
        std::span<const Device::SubmitPart> GetParts() const { return m_parts; }
        // RhiCommandList::BeginParallelRenderPass de `owner` (n'importe quelle liste primaire du lot, depuis n'importe
        // quel fil) : `count` listes secondaires ouvertes dans la passe décrite par `rendering`. Vide au-delà de
        // MaxSecondaryCommandLists ou sur une erreur.
        std::span<RHI::CommandList* const> OpenSecondaries(const RhiCommandList& owner,
                                                           const VkCommandBufferInheritanceRenderingInfo& rendering,
                                                           std::uint32_t count);
        // Cases d'heures écrites par toutes les listes du lot (bit i : case i).
        TimestampMask GetWrittenTimestamps(const RhiCommandList& main) const;

        private:
        struct Slot
        {
            VkCommandPool pool = VK_NULL_HANDLE;
            VkCommandBuffer buffer = VK_NULL_HANDLE;
            // Un par command buffer, donc un seul fil à la fois ; derrière un pointeur, car m_slots grandit pendant que
            // des fils enregistrent. Nul avec les push descriptors.
            std::unique_ptr<TransientSets> sets;
        };

        // Rend la mémoire du command buffer et ses sets : le GPU a fini avec eux.
        void Reset(const Slot& slot) const;

        // Au moins `count` command buffers de ce niveau prêts dans `slots` (pools créés) : un Fork n'échoue pas à moitié.
        bool Reserve(std::vector<Slot>& slots, std::uint32_t count, VkCommandBufferLevel level, std::uint32_t family);
        // Le command buffer suivant, ouvert et placé à la fin de l'ordre de soumission.
        CommandTarget Open() { return Open(m_slots[m_used++]); }
        CommandTarget Open(const Slot& slot);
        // Ferme ce que `list` enregistre, avant de couper ; endedPart : le morceau qui finit avec elle.
        static constexpr std::uint32_t NoPart = ~0u;
        bool Close(RhiCommandList& list, std::uint32_t endedPart = NoPart) const;
        std::uint32_t CurrentPart() const { return static_cast<std::uint32_t>(m_parts.size() - 1); }
        // Heure du début (end faux) ou de la fin d'un morceau, quand tout ce qui précède est fini.
        void StampPart(VkCommandBuffer commands, std::uint32_t part, bool end) const;
        // Commence un morceau au prochain command buffer ouvert.
        void BeginPart(bool compute, bool waitsCompute);

        const Device& m_device;
        std::vector<Slot> m_slots;
        std::uint32_t m_used = 0;
        std::vector<VkCommandBuffer> m_order;
        // Morceaux de m_order : leurs `commands` sont posés par End, m_order pouvant grandir d'ici là.
        std::vector<Device::SubmitPart> m_parts;
        std::vector<std::size_t> m_partStarts;
        std::vector<Slot> m_asyncSlots; // pools de la famille de calcul
        std::uint32_t m_asyncUsed = 0;
        std::array<std::uint32_t, RHI::MaxAsyncCommandLists> m_asyncPartIndices{}; // morceau de chaque liste de calcul
        VkQueryPool m_queryPool = VK_NULL_HANDLE;
        bool m_asyncPending = false; // un morceau de calcul que rien n'attend encore
        std::array<RhiCommandList, RHI::MaxAsyncCommandLists> m_asyncLists;
        std::array<RhiCommandList, RHI::MaxParallelCommandLists> m_lists;
        std::array<RHI::CommandList*, RHI::MaxParallelCommandLists> m_listPointers{};
        std::uint32_t m_listCount = 0;
        // Listes secondaires : prises par plusieurs fils à la fois (listes parallèles), d'où le verrou.
        std::mutex m_secondaryMutex;
        std::vector<Slot> m_secondarySlots;
        std::uint32_t m_secondaryUsed = 0;
        std::array<RhiCommandList, RHI::MaxSecondaryCommandLists> m_secondaryLists;
        std::array<RHI::CommandList*, RHI::MaxSecondaryCommandLists> m_secondaryPointers{};
    };
}
