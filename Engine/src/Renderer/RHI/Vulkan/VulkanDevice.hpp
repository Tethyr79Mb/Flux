#pragma once

#include "Renderer/RHI/Vulkan/Vulkan.hpp"
#include "Renderer/RHI/Vulkan/VulkanAdapter.hpp"
#include "Renderer/RHI/Vulkan/VulkanBuffer.hpp"
#include "Renderer/RHI/Vulkan/VulkanCommandRecycler.hpp"
#include "Renderer/RHI/Vulkan/VulkanInstance.hpp"
#include "Renderer/RHI/Vulkan/VulkanQueue.hpp"
#include "Renderer/RHI/Vulkan/VulkanSurface.hpp"
#include "Renderer/RHI/Vulkan/VulkanTransfer.hpp"

#include <VkBootstrap.h>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Flux::Vk {
    // Device logique, ses files (graphique, présentation, transfert, calcul) et l'allocateur, sur l'instance, la surface et le
    // GPU choisi (Adapter) qu'il possède : tout ce qui vit aussi longtemps que le renderer.
    class Device {
        public:
        // nativeWindowHandle nul : sans surface ni file de présentation (calculs, tests).
        static std::expected<std::unique_ptr<Device>, std::string> Create(void* nativeWindowHandle);

        ~Device();

        Device(const Device&) = delete;
        Device& operator=(const Device&) = delete;

        VkDevice GetHandle() const { return m_device.device; }
        VkPhysicalDevice GetPhysicalDevice() const { return m_adapter.GetHandle(); }
        const vkb::Device& GetBootstrapDevice() const { return m_device; }
        // VK_NULL_HANDLE sans fenêtre.
        VkSurfaceKHR GetSurface() const { return m_surface ? m_surface->GetHandle() : VK_NULL_HANDLE; }
        const Adapter& GetAdapter() const { return m_adapter; }
        const std::string& GetName() const { return m_adapter.GetName(); }
        const std::string& GetApiVersion() const { return m_adapter.GetApiVersion(); }
        VmaAllocator GetAllocator() const { return m_allocator; }

        // File graphique et son timeline : chaque soumission graphique passe par elle.
        Queue& GetGraphicsQueue() { return m_graphics; }
        const Queue& GetGraphicsQueue() const { return m_graphics; }
        uint32_t GetGraphicsQueueFamily() const { return m_graphics.GetFamily(); }
        // File de calcul à part, qui travaille en même temps que la file graphique ; sans elle, tout y passe.
        bool HasComputeQueue() const { return m_hasCompute; }
        const Queue& GetComputeQueue() const { return m_compute; }
        VkQueue GetPresentQueue() const { return m_presentQueue; }
        // Nanosecondes par tic des heures du GPU ; 0 si la file graphique ne note pas l'heure.
        float GetTimestampPeriod() const;
        // La file de calcul note aussi l'heure.
        bool HasComputeTimestamps() const;
        // Fonctions facultatives du GPU (Adapter) et de l'instance.
        bool HasAnisotropy() const { return m_adapter.HasAnisotropy(); }
        bool HasMeshShaders() const { return m_adapter.HasMeshShaders(); }
        std::uint32_t GetMeshPreferredThreads() const { return m_adapter.GetMeshPreferredThreads(); }
        bool HasTextureCompressionBC() const { return m_adapter.HasTextureCompressionBC(); }
        bool HasRayTracing() const { return m_adapter.HasRayTracing(); }
        bool HasBufferMarkers() const { return m_adapter.HasBufferMarkers(); }
        bool HasInlineShaders() const { return m_adapter.HasInlineShaders(); }
        // Commande des push descriptors (cœur de 1.4 ou extension, même signature) ; nulle sans eux.
        PFN_vkCmdPushDescriptorSet GetPushDescriptorSet() const;
        bool HasDebugLabels() const { return m_instance->HasDebugLabels(); }
        // Après la perte du device : la description de la panne par le pilote (VK_EXT_device_fault), vide sans elle.
        std::string DescribeFault() const;

        void WaitIdle() const;

        // Enregistre des commandes, les soumet sur la file graphique et attend leur fin (après les envois en attente,
        // soumis avec elles). Bloque le CPU : calculs dont on attend le résultat, tests.
        bool ImmediateSubmit(const std::function<void(VkCommandBuffer)>& record);
        // De même pour des command buffers déjà enregistrés et fermés, joués dans l'ordre. recorded faux : leur
        // enregistrement a échoué, rien n'est soumis (les envois en attente sont rendus).
        bool SubmitAndWait(std::span<const VkCommandBuffer> commandBuffers, bool recorded = true);

        // Morceau d'un lot de commandes (CommandBatch), soumis d'un coup à une file. Un morceau de calcul attend les
        // morceaux graphiques d'avant ; un morceau graphique qui a waitsCompute attend les morceaux de calcul d'avant.
        struct SubmitPart
        {
            std::span<const VkCommandBuffer> commands;
            bool compute = false;
            bool waitsCompute = false;
        };
        bool SubmitAndWait(std::span<const SubmitPart> parts, bool recorded);
        // Soumet les morceaux dans l'ordre, les envois en attente devant le premier (graphique). waits : du
        // premier morceau (image de la swapchain) ; attendue par le dernier, l'écran ferait un trou au milieu de l'image,
        // compté dans le temps du GPU avec la V-Sync. signals : du dernier, graphique aussi, dont la valeur est celle de
        // tout le lot. S'arrête au premier échec.
        VkResult Submit(std::span<const SubmitPart> parts, std::span<const VkSemaphoreSubmitInfo> waits = {},
                        std::span<const VkSemaphoreSubmitInfo> signals = {}, Transfer::CopyStamp* copyStamp = nullptr);

        // Envois vers la mémoire vidéo (VulkanTransfer) : copiés par la file de transfert, attendus par la prochaine
        // soumission à la file graphique (image ou ImmediateSubmit), sans attendre le GPU. Sans envois différés
        // (SetDeferredUploads, pas de fenêtre), soumis et attendus tout de suite.
        // inUse : le buffer sert peut-être à une image déjà soumise, la copie attend qu'elle soit finie.
        bool UploadBuffer(VkBuffer target, VkDeviceSize offset, const void* data, VkDeviceSize size, bool inUse);
        bool UploadImage(const Transfer::ImageWrite& write, std::span<const std::uint8_t> pixels);
        // Depuis une mémoire d'envoi déjà remplie (Transfer::WriteImage), sans recopie.
        bool UploadImage(const Transfer::ImageWrite& write, VkBuffer source, VkDeviceSize sourceOffset);
        void SetDeferredUploads(bool deferred) { m_deferUploads = deferred; }
        Transfer& GetTransfer() { return *m_transfer; }
        const Transfer& GetTransfer() const { return *m_transfer; }
        // Familles de files qui se partagent les buffers (Buffer::Create) : graphique, transfert, calcul ; vide quand
        // tout passe par une seule famille.
        std::span<const std::uint32_t> GetSharedFamilies() const { return m_sharedFamilies; }

        private:
        Device() = default;

        // Dans cet ordre : détruits après le device (instance en dernier).
        std::unique_ptr<Instance> m_instance;
        std::unique_ptr<Surface> m_surface; // nul sans fenêtre
        Adapter m_adapter;
        vkb::Device m_device;
        VmaAllocator m_allocator = VK_NULL_HANDLE;

        // Détruits à la main avant le device (~Device), dans l'ordre inverse.
        Queue m_graphics;
        Queue m_compute; // vide sans file de calcul
        bool m_hasCompute = false;
        std::vector<std::uint32_t> m_sharedFamilies;
        std::vector<VkCommandBufferSubmitInfo> m_commandInfos; // de Submit, réutilisé
        VkQueue m_presentQueue = VK_NULL_HANDLE;
        CommandRecycler m_immediateCommands;
        std::unique_ptr<Transfer> m_transfer;
        bool m_deferUploads = false;
    };
}
