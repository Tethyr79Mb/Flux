#pragma once

// RHI::CommandList sur un command buffer Vulkan.

#include "Flux/Renderer/RHI/CommandList.hpp"
#include "Flux/Renderer/RHI/RHITypes.hpp"
#include "Renderer/RHI/Vulkan/Vulkan.hpp"
#include "Renderer/RHI/Vulkan/VulkanRhiPipeline.hpp"
#include "Renderer/RHI/Vulkan/VulkanTimestamps.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <span>

namespace Flux::Vk {
    class CommandBatch;
    class TransientSets;

    // Repères d'étapes d'une image (BeginStep) : noms gardés par le CPU, début et fin notés par le GPU dans `buffer`
    // (deux uint32 par étape à partir de `offset`, égaux à `serial` une fois atteints).
    struct StepMarkers
    {
        VkBuffer buffer = VK_NULL_HANDLE;
        VkDeviceSize offset = 0;
        std::uint32_t serial = 0;
        std::array<const char*, RHI::MaxSteps>* names = nullptr;
        std::atomic<std::uint32_t>* count = nullptr; // partagé par les listes parallèles de l'image
    };

    // Où une liste enregistre : son command buffer, et la réserve de sets de PushResources qui vit aussi longtemps que
    // lui (nulle avec les push descriptors).
    struct CommandTarget
    {
        VkCommandBuffer buffer = VK_NULL_HANDLE;
        TransientSets* sets = nullptr;
    };

    // Liste de commandes de l'image en cours, et l'image de la swapchain où dessine sa passe.
    class RhiCommandList final : public RHI::CommandList {
        public:
        // queryPool : heures notées par WriteTimestamp (VK_NULL_HANDLE : pas d'heures), remise à zéro par CommandBatch::Begin.
        // image VK_NULL_HANDLE : commandes hors des images (Device::Submit), sans passe vers la swapchain.
        // batch : lot qui fournit les command buffers des Fork.
        void Begin(const CommandTarget& target, VkImage image, VkImageView view, VkExtent2D extent, VkQueryPool queryPool,
                   CommandBatch& batch);
        // Liste parallèle de la même soumission que `main` : même image de swapchain, mêmes heures (sans les remettre
        // à zéro), mêmes repères ; pas de Fork.
        void BeginParallel(const CommandTarget& target, const RhiCommandList& main);
        // Liste secondaire d'une passe de `owner` (BeginParallelRenderPass) : mêmes heures et repères ; pas de Fork ni
        // de passe.
        void BeginSecondary(const CommandTarget& target, const RhiCommandList& owner);
        // Liste de la même soumission que `main` pour la file de calcul (ForkAsync) : barrières réduites aux étapes que
        // cette file connaît ; pas de Fork ni de passe. timestamps faux : cette file ne note pas l'heure.
        void BeginAsync(const CommandTarget& target, const RhiCommandList& main, bool timestamps);
        // Suite de cette liste dans un autre command buffer (après un Fork) : pipeline et groupes liés ne suivent pas.
        void ContinueIn(const CommandTarget& target);
        // Termine la passe vers la présentation : l'image de la swapchain passe en lecture pour l'écran.
        void TransitionToPresent();
        // Copie l'image de la swapchain, telle que dessinée jusqu'ici, dans target (Readback, largeur x hauteur x 4
        // octets) : capture d'écran. Avant TransitionToPresent.
        void CopyImageToReadback(VkBuffer target);
        // Pour une bibliothèque qui enregistre elle-même ses commandes (FSR) : FlushBarriers avant.
        VkCommandBuffer GetHandle() const { return m_commandBuffer; }
        // Enregistre les barrières en attente, en un seul vkCmdPipelineBarrier2. Fait par chaque commande qui travaille
        // sur le GPU (passe, Dispatch, copie…) ; à appeler aussi avant vkEndCommandBuffer et avant d'enregistrer
        // dans GetHandle() sans passer par cette classe.
        void FlushBarriers();

        std::span<RHI::CommandList* const> Fork(std::uint32_t count) override;
        RHI::CommandList* ForkAsync() override;
        void JoinAsync() override;
        void UseTextures(std::span<const RHI::TextureUse> uses) override;
        void PlanTextures(std::span<RHI::TextureUse> uses) override;
        void BeginRenderPass(const RHI::RenderPassDesc& desc) override;
        std::span<RHI::CommandList* const> BeginParallelRenderPass(const RHI::RenderPassDesc& desc, std::uint32_t count) override;
        void EndRenderPass() override;
        void SetViewport(const RHI::Viewport& viewport) override;
        void SetScissor(const RHI::Rect& rect) override;
        void ClearDepth(const RHI::Rect& rect, float depth) override;
        void BindPipeline(const RHI::Pipeline& pipeline) override;
        void SetBindGroup(std::uint32_t index, const RHI::BindGroup& group) override;
        void PushResources(std::initializer_list<RHI::PushedResource> resources) override;
        void BindVertexBuffers(std::uint32_t first, std::span<const RHI::Buffer* const> buffers) override;
        void BindIndexBuffer(const RHI::Buffer& buffer) override;
        void PushConstants(const void* data, std::uint32_t size) override;
        void Draw(std::uint32_t vertexCount, std::uint32_t firstVertex) override;
        void DrawIndexed(std::uint32_t indexCount, std::uint32_t firstIndex, std::uint32_t instance) override;
        void DrawIndexedIndirect(const RHI::Buffer& buffer, std::uint64_t offset, std::uint32_t count) override;
        void DrawMeshTasks(std::uint32_t groups) override;
        void Dispatch(std::uint32_t groupsX, std::uint32_t groupsY, std::uint32_t groupsZ) override;
        void ComputeBarrier(RHI::ComputeReaders readers) override;
        void GenerateMipmaps(const RHI::Texture& texture) override;
        void CopyTextureToBuffer(const RHI::Texture& texture, RHI::Buffer& target) override;
        void CopyBuffer(const RHI::Buffer& source, std::uint64_t sourceOffset, RHI::Buffer& target, std::uint64_t targetOffset,
                        std::uint64_t size) override;
        void BuildBottomLevels(std::span<RHI::AccelerationStructure* const> structures, const RHI::Buffer& scratch) override;
        void BuildTopLevel(RHI::AccelerationStructure& structure, std::span<const RHI::AccelerationInstance> instances,
                           const RHI::Buffer& scratch) override;
        void WriteTimestamp(std::uint32_t slot) override;
        void BeginStep(const char* name) override;
        // Repères de l'image qui commence (après Begin) ; sans appel, BeginStep ne fait rien.
        void SetStepMarkers(const StepMarkers& markers);
        // VK_EXT_debug_utils activée (Device::HasDebugLabels) : chaque étape devient aussi un repère nommé.
        void SetDebugLabels(bool enabled) { m_debugLabels = enabled; }
        // Mesh shaders activés : les barrières attendent aussi les étapes de tâche et de maillage.
        void SetMeshShaders(bool enabled) { m_meshShaders = enabled; }
        // Device::GetPushDescriptorSet ; nulle : PushResources passe par CommandTarget::sets.
        void SetPushDescriptors(PFN_vkCmdPushDescriptorSet push) { m_pushDescriptorSet = push; }
        // Note la fin de l'étape en cours, s'il y en a une (fin de l'image).
        void EndStep();
        // Cases écrites pendant l'image (bit i : case i).
        const TimestampMask& GetWrittenTimestamps() const { return m_writtenTimestamps; }

        private:
        void BeginDepthOnlyPass(const RHI::RenderPassDesc& desc, VkRenderingFlags flags);
        void BeginTexturePass(const RHI::RenderPassDesc& desc, VkRenderingFlags flags);
        VkRenderingAttachmentInfo BeginDepthAttachment(const RHI::RenderPassDesc& desc);
        // Après des constructions de structures d'accélération : lisibles par les suivantes et par les shaders.
        void AccelerationBarrier();
        // Barrières mises en attente jusqu'à FlushBarriers. Les barrières mémoire se cumulent en une seule (étapes et
        // accès réunis : plus large que chacune, donc sûre).
        void QueueMemoryBarrier(const VkMemoryBarrier2& barrier);
        void QueueImageBarrier(const VkImageMemoryBarrier2& barrier);
        // Changement de layout de l'image de la swapchain (les textures passent par UseTextures).
        void QueueSwapchainTransition(VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                                      VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess);

        VkCommandBuffer m_commandBuffer = VK_NULL_HANDLE;
        TransientSets* m_sets = nullptr;
        PFN_vkCmdPushDescriptorSet m_pushDescriptorSet = nullptr;
        CommandBatch* m_batch = nullptr; // nul pour une liste secondaire
        bool m_canFork = false;          // liste de l'image (ou de Submit) seulement
        std::span<RHI::CommandList* const> m_secondaries; // de la passe ouverte (BeginParallelRenderPass)
        VkImage m_image = VK_NULL_HANDLE;
        VkImageView m_view = VK_NULL_HANDLE;
        VkExtent2D m_extent{};
        VkPipelineLayout m_layout = VK_NULL_HANDLE; // du pipeline lié
        VkPipelineBindPoint m_bindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        VkShaderStageFlags m_pushStages = 0;
        PushedLayout m_pushedLayout; // du pipeline lié
        VkQueryPool m_queryPool = VK_NULL_HANDLE;
        TimestampMask m_writtenTimestamps;
        StepMarkers m_markers;
        std::uint32_t m_openStep = RHI::MaxSteps; // MaxSteps : aucune
        bool m_debugLabels = false;
        bool m_meshShaders = false;
        bool m_computeQueue = false; // BeginAsync
        bool m_labelOpen = false;                 // repère VK_EXT_debug_utils ouvert par BeginStep
        // Barrières en attente (QueueMemoryBarrier, QueueImageBarrier). 16 images suffisent à une passe (au-delà,
        // envoyées en plusieurs fois) ; tableau fixe : rien d'alloué par image.
        static constexpr std::uint32_t MaxPendingImages = 16;
        std::array<VkImageMemoryBarrier2, MaxPendingImages> m_pendingImages{};
        std::uint32_t m_pendingImageCount = 0;
        VkMemoryBarrier2 m_pendingMemory{};
        bool m_memoryPending = false;
    };
}
