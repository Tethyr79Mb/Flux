#include "Renderer/RHI/Vulkan/VulkanDevice.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Environment.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Flux::Vk {
    namespace {
        // Attentes d'une soumission au plus : copies, autre file, image de la swapchain.
        constexpr std::size_t MaxSubmitWaits = 4;
    }

    std::expected<std::unique_ptr<Device>, std::string> Device::Create(void* nativeWindowHandle) {
        // Le constructeur est privé : pas de std::make_unique.
        std::unique_ptr<Device> device(new Device());

        // Sans fenêtre (calculs, tests) : pas de surface ni de file de présentation.
        const bool headless = nativeWindowHandle == nullptr;
        auto instance = Instance::Create(headless);
        if (!instance) {
            return std::unexpected(instance.error());
        }
        device->m_instance = std::move(*instance);
        if (!headless) {
            auto surface = Surface::Create(*device->m_instance, nativeWindowHandle);
            if (!surface) {
                return std::unexpected(surface.error());
            }
            device->m_surface = std::move(*surface);
        }
        auto adapter = Adapter::Select(*device->m_instance, device->GetSurface());
        if (!adapter) {
            return std::unexpected(adapter.error());
        }
        device->m_adapter = std::move(*adapter);

        vkb::DeviceBuilder deviceBuilder(device->m_adapter.Get());
        auto logicalDevice = deviceBuilder.build();
        if (!logicalDevice) {
            return std::unexpected(std::format("création du device Vulkan : {}", logicalDevice.error().message()));
        }
        device->m_device = logicalDevice.value();
        volkLoadDevice(device->m_device.device);

        auto graphicsQueue = device->m_device.get_queue(vkb::QueueType::graphics);
        auto graphicsFamily = device->m_device.get_queue_index(vkb::QueueType::graphics);
        if (!graphicsQueue || !graphicsFamily) {
            return std::unexpected("le GPU n'expose pas de file graphique");
        }
        auto graphics = Queue::Create(device->m_device.device, graphicsQueue.value(), graphicsFamily.value());
        if (!graphics) {
            return std::unexpected(graphics.error());
        }
        device->m_graphics = std::move(*graphics);
        if (!headless) {
            auto presentQueue = device->m_device.get_queue(vkb::QueueType::present);
            if (!presentQueue) {
                return std::unexpected("le GPU n'expose pas de file de présentation");
            }
            device->m_presentQueue = presentQueue.value();
        }
        // File de transfert : d'une famille sans graphique ni calcul de préférence (moteur de copie des Radeon et
        // des GeForce), sinon d'une famille sans graphique. Sans elle (ou si vk-bootstrap rend la famille graphique),
        // les copies passent par la file graphique.
        // FLUX_TRANSFER_QUEUE=0 l'ignore : diagnostic d'un pilote fautif, et comparaison des deux chemins.
        Transfer::Setup transferSetup;
        transferSetup.device = device->m_device.device;
        transferSetup.graphics = &device->m_graphics;
        if (Platform::ReadEnvironment("FLUX_TRANSFER_QUEUE") != "0") {
            auto queue = device->m_device.get_dedicated_queue(vkb::QueueType::transfer);
            auto family = device->m_device.get_dedicated_queue_index(vkb::QueueType::transfer);
            if (!queue || !family) {
                queue = device->m_device.get_queue(vkb::QueueType::transfer);
                family = device->m_device.get_queue_index(vkb::QueueType::transfer);
            }
            if (queue && family) {
                transferSetup.transferQueue = queue.value();
                transferSetup.transferFamily = family.value();
            }
        }

        // File de calcul : d'une famille sans graphique (les Radeon et les GeForce en ont une), qui avance pendant que la
        // file graphique dessine. Sans elle, les mêmes commandes restent sur la file graphique.
        // FLUX_COMPUTE_QUEUE=0 l'ignore ; =1 sans famille à part : seconde Queue sur le VkQueue graphique, sans gain, pour
        // tester la coupe de l'image et ses attentes sur un GPU (ou un pilote logiciel) à une seule file.
        if (const auto wanted = Platform::ReadEnvironment("FLUX_COMPUTE_QUEUE"); wanted != "0") {
            auto queue = device->m_device.get_dedicated_queue(vkb::QueueType::compute);
            auto family = device->m_device.get_dedicated_queue_index(vkb::QueueType::compute);
            if (!queue || !family) {
                queue = device->m_device.get_queue(vkb::QueueType::compute); // graphique si aucune autre ne calcule
                family = device->m_device.get_queue_index(vkb::QueueType::compute);
            }
            if (queue && family && (family.value() != graphicsFamily.value() || wanted == "1")) {
                auto compute = Queue::Create(device->m_device.device, queue.value(), family.value());
                if (!compute) {
                    return std::unexpected(compute.error());
                }
                device->m_compute = std::move(*compute);
                device->m_hasCompute = true;
            }
        }

        VmaVulkanFunctions vmaFunctions{};
        vmaFunctions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
        vmaFunctions.vkGetDeviceProcAddr = vkGetDeviceProcAddr;

        VmaAllocatorCreateInfo allocatorInfo{};
        allocatorInfo.vulkanApiVersion = device->m_adapter.GetApiVersionNumber(); // 1.4 : fonctions du cœur, sans KHR
        allocatorInfo.instance = device->m_instance->GetHandle();
        allocatorInfo.physicalDevice = device->m_adapter.GetHandle();
        allocatorInfo.device = device->m_device.device;
        allocatorInfo.pVulkanFunctions = &vmaFunctions;
        // Ray tracing : les structures d'accélération désignent leurs buffers par adresse.
        if (device->m_adapter.HasRayTracing()) {
            allocatorInfo.flags |= VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
        }
        if (!Check(vmaCreateAllocator(&allocatorInfo, &device->m_allocator), "vmaCreateAllocator")) {
            return std::unexpected("création de l'allocateur VMA");
        }

        auto immediateCommands = CommandRecycler::Create(device->m_device.device, device->m_graphics);
        if (!immediateCommands) {
            return std::unexpected(immediateCommands.error());
        }
        device->m_immediateCommands = std::move(*immediateCommands);
        transferSetup.allocator = device->m_allocator;
        auto transfer = Transfer::Create(transferSetup);
        if (!transfer) {
            return std::unexpected(transfer.error());
        }
        device->m_transfer = std::move(*transfer);
        // Partagés (CONCURRENT) : sans effet mesurable pour des buffers, et pas de transfert de propriété à placer.
        std::vector<std::uint32_t>& families = device->m_sharedFamilies;
        families = {device->m_graphics.GetFamily()};
        for (const std::uint32_t family : {device->m_transfer->GetFamily(),
                                           device->m_hasCompute ? device->m_compute.GetFamily() : families.front()}) {
            if (!std::ranges::contains(families, family)) {
                families.push_back(family);
            }
        }
        if (families.size() < 2) {
            families.clear();
        }
        if (device->m_hasCompute) {
            Log::Info("Calculs du GPU : file de calcul à part (famille {})", device->m_compute.GetFamily());
        } else {
            Log::Info("Calculs du GPU : file graphique (pas de file de calcul à part)");
        }

        Log::Info("Vulkan {} : {}", device->m_adapter.GetApiVersion(), device->m_adapter.GetName());
        if (!device->m_adapter.HasPushDescriptors()) {
            Log::Info("Push descriptors absents ou coupés : ressources des passes par une réserve de groupes");
        }
        return device;
    }

    Device::~Device() {
        // Ordre inverse de la création ; chaque étape tolère un objet jamais créé.
        if (m_device.device != VK_NULL_HANDLE) {
            vkDeviceWaitIdle(m_device.device);
        }
        m_transfer.reset(); // avant l'allocateur : son anneau et ses buffers d'envoi y sont pris
        m_immediateCommands = {};
        m_compute = {};
        m_graphics = {}; // après Transfer et les recycleurs, qui le lisent
        if (m_allocator != VK_NULL_HANDLE) {
            vmaDestroyAllocator(m_allocator);
        }
        if (m_device.device != VK_NULL_HANDLE) {
            vkb::destroy_device(m_device);
        }
        // Puis la surface et l'instance (membres, dans l'ordre inverse de leur déclaration).
    }

    float Device::GetTimestampPeriod() const {
        return m_adapter.GetTimestampPeriod(m_graphics.GetFamily());
    }

    bool Device::HasComputeTimestamps() const {
        return m_hasCompute && m_adapter.GetTimestampPeriod(m_compute.GetFamily()) > 0.0f;
    }

    std::string Device::DescribeFault() const {
        if (!m_adapter.HasDeviceFault() || !vkGetDeviceFaultInfoEXT) {
            return {};
        }
        VkDeviceFaultCountsEXT counts{};
        counts.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT;
        if (vkGetDeviceFaultInfoEXT(m_device.device, &counts, nullptr) < VK_SUCCESS) {
            return {};
        }
        std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
        std::vector<VkDeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
        counts.vendorBinarySize = 0; // données brutes du fabricant : illisibles sans ses outils
        VkDeviceFaultInfoEXT info{};
        info.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT;
        info.pAddressInfos = addresses.data();
        info.pVendorInfos = vendors.data();
        if (vkGetDeviceFaultInfoEXT(m_device.device, &counts, &info) < VK_SUCCESS) {
            return {};
        }
        std::string text = info.description;
        for (std::uint32_t i = 0; i < counts.addressInfoCount; ++i) {
            const VkDeviceFaultAddressInfoEXT& address = addresses[i];
            const char* type = "adresse";
            switch (address.addressType) {
                case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: type = "lecture invalide"; break;
                case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: type = "écriture invalide"; break;
                case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: type = "exécution invalide"; break;
                case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT:
                case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT:
                case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: type = "instruction"; break;
                default: break;
            }
            text += std::format("\n  {} : 0x{:x}", type, address.reportedAddress);
        }
        for (std::uint32_t i = 0; i < counts.vendorInfoCount; ++i) {
            text += std::format("\n  {} (code 0x{:x}, données 0x{:x})", vendors[i].description, vendors[i].vendorFaultCode,
                                vendors[i].vendorFaultData);
        }
        return text;
    }

    PFN_vkCmdPushDescriptorSet Device::GetPushDescriptorSet() const {
        if (!m_adapter.HasPushDescriptors()) {
            return nullptr;
        }
        return m_adapter.GetApiVersionNumber() >= VK_API_VERSION_1_4 ? vkCmdPushDescriptorSet : vkCmdPushDescriptorSetKHR;
    }

    void Device::WaitIdle() const {
        Check(vkDeviceWaitIdle(m_device.device), "vkDeviceWaitIdle");
    }

    VkResult Device::Submit(std::span<const SubmitPart> parts, std::span<const VkSemaphoreSubmitInfo> waits,
                            std::span<const VkSemaphoreSubmitInfo> signals, Transfer::CopyStamp* copyStamp) {
        // Les envois en attente d'abord : ces commandes les lisent peut-être.
        Transfer::GraphicsPart uploads = m_transfer->TakeGraphics(copyStamp);
        VkResult result = VK_SUCCESS;
        for (std::size_t p = 0; p < parts.size() && result == VK_SUCCESS; ++p) {
            const SubmitPart& part = parts[p];
            const bool last = p + 1 == parts.size();
            std::array<VkSemaphoreSubmitInfo, MaxSubmitWaits> partWaits{};
            std::size_t waitCount = 0;
            m_commandInfos.clear();
            if (p == 0) {
                if (uploads.transferValue > 0) {
                    partWaits[waitCount++] = m_transfer->GetWait(uploads);
                }
                for (VkCommandBuffer commands : uploads.commands) {
                    m_commandInfos.push_back({VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, commands, 0});
                }
            }
            for (VkCommandBuffer commands : part.commands) {
                m_commandInfos.push_back({VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, commands, 0});
            }
            if (part.compute) {
                partWaits[waitCount++] = m_graphics.GetWait(m_graphics.GetSubmitted());
            } else if (part.waitsCompute) {
                partWaits[waitCount++] = m_compute.GetWait(m_compute.GetSubmitted());
            }
            if (p == 0) {
                for (const VkSemaphoreSubmitInfo& wait : waits.first(std::min(waits.size(), partWaits.size() - waitCount))) {
                    partWaits[waitCount++] = wait;
                }
            }
            Queue& queue = part.compute ? m_compute : m_graphics;
            result = queue.Submit(std::span(partWaits).first(waitCount), m_commandInfos,
                                  last ? signals : std::span<const VkSemaphoreSubmitInfo>{});
            if (p == 0) {
                m_transfer->GraphicsSubmitted(uploads, result == VK_SUCCESS);
            }
        }
        return result;
    }

    bool Device::SubmitAndWait(std::span<const VkCommandBuffer> commandBuffers, bool recorded) {
        const SubmitPart part{commandBuffers};
        return SubmitAndWait({&part, 1}, recorded);
    }

    bool Device::SubmitAndWait(std::span<const SubmitPart> parts, bool recorded) {
        bool success = recorded;
        if (success) {
            success = Check(Submit(parts), "vkQueueSubmit2");
        } else {
            Transfer::GraphicsPart uploads = m_transfer->TakeGraphics();
            m_transfer->GraphicsSubmitted(uploads, false);
        }
        // Seulement cette soumission (et ce qui la précède), pas toute la file comme vkQueueWaitIdle.
        success = success && Check(m_graphics.Wait(m_graphics.GetSubmitted()), "vkWaitSemaphores");
        if (!success) {
            WaitIdle(); // rien ne doit plus lire les command buffers, que l'appelant va réutiliser
        }
        m_transfer->Collect();
        return success;
    }

    bool Device::ImmediateSubmit(const std::function<void(VkCommandBuffer)>& record) {
        const VkCommandBuffer commandBuffer = m_immediateCommands.Begin();
        if (commandBuffer == VK_NULL_HANDLE) {
            return false;
        }
        record(commandBuffer);
        const bool recorded = Check(vkEndCommandBuffer(commandBuffer), "vkEndCommandBuffer");
        const bool success = SubmitAndWait({&commandBuffer, 1}, recorded);
        m_immediateCommands.Release(commandBuffer); // fini (attendu) ou jamais soumis
        return success;
    }

    bool Device::UploadBuffer(VkBuffer target, VkDeviceSize offset, const void* data, VkDeviceSize size, bool inUse) {
        if (!m_transfer->WriteBuffer(target, offset, data, size, inUse)) {
            return false;
        }
        return m_deferUploads || ImmediateSubmit([](VkCommandBuffer) {});
    }

    bool Device::UploadImage(const Transfer::ImageWrite& write, std::span<const std::uint8_t> pixels) {
        if (!m_transfer->WriteImage(write, pixels)) {
            return false;
        }
        return m_deferUploads || ImmediateSubmit([](VkCommandBuffer) {});
    }

    bool Device::UploadImage(const Transfer::ImageWrite& write, VkBuffer source, VkDeviceSize sourceOffset) {
        if (!m_transfer->WriteImage(write, source, sourceOffset)) {
            return false;
        }
        return m_deferUploads || ImmediateSubmit([](VkCommandBuffer) {});
    }
}
