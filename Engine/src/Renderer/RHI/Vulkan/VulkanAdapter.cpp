#include "Renderer/RHI/Vulkan/VulkanAdapter.hpp"

#include "Flux/Platform/Environment.hpp"
#include "Flux/Renderer/RHI/RHITypes.hpp"
#include "Renderer/RHI/Vulkan/VulkanInstance.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <span>
#include <vector>

namespace Flux::Vk {
    std::expected<Adapter, std::string> Adapter::Select(const Instance& instance, VkSurfaceKHR surface) {
        Adapter adapter;
        // Tables de textures (RHI::BindingType::TextureTable) : toutes les images des matériaux dans un seul groupe,
        // lues par indice ; et nombre de dessins d'un appel indirect lu dans un buffer (élimination sur le GPU).
        // Vulkan 1.2, présents sur tous les GPU de bureau de Vulkan 1.3.
        VkPhysicalDeviceVulkan12Features features12{};
        features12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        features12.descriptorIndexing = VK_TRUE;
        features12.runtimeDescriptorArray = VK_TRUE;
        features12.descriptorBindingPartiallyBound = VK_TRUE;
        features12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        features12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        features12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        features12.drawIndirectCount = VK_TRUE;
        // Sémaphores à compteur : ordre entre la file de transfert et la file graphique (VulkanTransfer).
        features12.timelineSemaphore = VK_TRUE;
        // Heure de fin des copies, remise à zéro par le CPU (Timestamps::BeginCopyStamp) ; exigé des pilotes depuis 1.2.
        features12.hostQueryReset = VK_TRUE;

        VkPhysicalDeviceVulkan13Features features13{};
        features13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        features13.dynamicRendering = VK_TRUE;
        features13.synchronization2 = VK_TRUE;

        // Dessin indirect (toutes les tuiles d'une planète en un appel) : plusieurs commandes par appel, chacune avec
        // son indice d'instance. Présents sur tous les GPU de bureau.
        VkPhysicalDeviceFeatures features{};
        features.multiDrawIndirect = VK_TRUE;
        features.drawIndirectFirstInstance = VK_TRUE;
        // Cible des vecteurs de mouvement (TAA) jamais mélangée, à côté d'une couleur mélangée (transparents,
        // réacteurs) : deux états de mélange différents dans un même pipeline. Présent sur tous les GPU de bureau.
        features.independentBlend = VK_TRUE;
        // Obstacles aplatis dans les cartes d'ombres (PipelineDesc::depthClamp). Présent sur tous les GPU de bureau.
        features.depthClamp = VK_TRUE;
        // Verre teinté (RHI::BlendMode::Transmission) : le fond multiplié par une couleur. Présent sur tous les GPU de bureau.
        features.dualSrcBlend = VK_TRUE;

        vkb::PhysicalDeviceSelector selector(instance.Get());
        selector.set_minimum_version(1, 3)
                .set_required_features(features)
                .set_required_features_12(features12)
                .set_required_features_13(features13)
                .prefer_gpu_device_type(vkb::PreferredDeviceType::discrete);
        if (surface == VK_NULL_HANDLE) {
            selector.defer_surface_initialization();
        } else {
            selector.set_surface(surface);
        }
        auto physicalDevice = selector.select();
        if (!physicalDevice) {
            return std::unexpected(std::format("aucun GPU compatible Vulkan 1.3 (minimum) : {}", physicalDevice.error().message()));
        }
        adapter.m_physicalDevice = physicalDevice.value();
        // G-buffer du rendu différé : 8 cibles de couleur par passe (RHI::MaxColorTargets), 8 sur tous les GPU de bureau.
        const std::uint32_t colorTargets = adapter.m_physicalDevice.properties.limits.maxColorAttachments;
        if (colorTargets < RHI::MaxColorTargets) {
            return std::unexpected(std::format("le GPU n'accepte que {} cibles de couleur par passe ({} demandées)",
                                               colorTargets, RHI::MaxColorTargets));
        }
        // Filtrage anisotrope (sol vu de biais net au loin) : présent sur tous les GPU de bureau, facultatif quand même.
        VkPhysicalDeviceFeatures anisotropy{};
        anisotropy.samplerAnisotropy = VK_TRUE;
        adapter.m_anisotropy = adapter.m_physicalDevice.enable_features_if_present(anisotropy);
        // Textures compressées BC (sol des planètes) : tous les GPU de bureau ; sans elles, le sol reste en RGBA8.
        VkPhysicalDeviceFeatures compression{};
        compression.textureCompressionBC = VK_TRUE;
        adapter.m_textureCompressionBC = adapter.m_physicalDevice.enable_features_if_present(compression);
        // FSR (mise à l'échelle) choisit ses shaders selon ce que le GPU sait faire : calculs en demi-précision et
        // taille des groupes de threads imposée (wave64 des Radeon). Activés quand ils y sont (tous les GPU de bureau
        // récents) ; sinon FSR prend ses variantes simples.
        VkPhysicalDeviceVulkan12Features half{};
        half.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        half.shaderFloat16 = VK_TRUE;
        adapter.m_physicalDevice.enable_extension_features_if_present(half);
        VkPhysicalDeviceVulkan13Features subgroups{};
        subgroups.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        subgroups.subgroupSizeControl = VK_TRUE;
        subgroups.computeFullSubgroups = VK_TRUE;
        adapter.m_physicalDevice.enable_extension_features_if_present(subgroups);
        // FSR 4 (modèle d'apprentissage) : ce que l'exemple Vulkan d'AMD active pour lui (SDK 2.4). Produits scalaires
        // 8 bits et accès 16 bits (modèle INT8 des RX 6000 et 7000), dérivées dans les compute shaders (sa passe
        // préalable), multiplication de matrices coopérative et nombres 8 bits flottants (modèle FP8 des RX 9000).
        // Chacun à part, si présent : sans eux, la DLL reste en FSR 3.1.
        VkPhysicalDeviceVulkan11Features storage16{};
        storage16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
        storage16.storageBuffer16BitAccess = VK_TRUE;
        adapter.m_physicalDevice.enable_extension_features_if_present(storage16);
        // Entiers 8 bits dans les shaders : le modèle INT8 de FSR 4 les déclare (sans eux, erreur de validation 08740).
        VkPhysicalDeviceVulkan12Features int8{};
        int8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
        int8.shaderInt8 = VK_TRUE;
        adapter.m_physicalDevice.enable_extension_features_if_present(int8);
        VkPhysicalDeviceVulkan13Features dotProduct{};
        dotProduct.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        dotProduct.shaderIntegerDotProduct = VK_TRUE;
        adapter.m_physicalDevice.enable_extension_features_if_present(dotProduct);
        VkPhysicalDeviceVulkan13Features demote{};
        demote.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
        demote.shaderDemoteToHelperInvocation = VK_TRUE;
        adapter.m_physicalDevice.enable_extension_features_if_present(demote);
        if (adapter.m_physicalDevice.is_extension_present(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME)) {
            VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives{};
            derivatives.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR;
            derivatives.computeDerivativeGroupLinear = VK_TRUE;
            if (adapter.m_physicalDevice.enable_extension_features_if_present(derivatives)) {
                adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
            }
        }
        if (adapter.m_physicalDevice.is_extension_present(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME)) {
            VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrix{};
            matrix.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR;
            matrix.cooperativeMatrix = VK_TRUE;
            if (adapter.m_physicalDevice.enable_extension_features_if_present(matrix)) {
                adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
            }
        }
        if (adapter.m_physicalDevice.is_extension_present(VK_EXT_SHADER_FLOAT8_EXTENSION_NAME)) {
            VkPhysicalDeviceShaderFloat8FeaturesEXT float8{};
            float8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT;
            float8.shaderFloat8 = VK_TRUE;
            float8.shaderFloat8CooperativeMatrix = VK_TRUE;
            if (adapter.m_physicalDevice.enable_extension_features_if_present(float8)) {
                adapter.m_physicalDevice.enable_extension_if_present(VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
            }
        }
        // Mesh shaders : le sol des planètes en paquets de triangles que le GPU écarte lui-même (shaders/PlanetMesh.slang).
        // RTX 20, RX 6000, Arc et plus récentes ; sans eux (GTX 1060, RX 5700), le chemin des sommets.
        // FLUX_MESH_SHADERS=0 les ignore : diagnostic d'un pilote fautif, et comparaison des deux chemins.
        const std::optional<std::string> meshSetting = Platform::ReadEnvironment("FLUX_MESH_SHADERS");
        if (adapter.m_physicalDevice.is_extension_present(VK_EXT_MESH_SHADER_EXTENSION_NAME) && meshSetting != "0") {
            VkPhysicalDeviceMeshShaderFeaturesEXT mesh{};
            mesh.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
            mesh.taskShader = VK_TRUE;
            mesh.meshShader = VK_TRUE;
            adapter.m_meshShaders = adapter.m_physicalDevice.enable_extension_features_if_present(mesh)
                                    && adapter.m_physicalDevice.enable_extension_if_present(VK_EXT_MESH_SHADER_EXTENSION_NAME);
        }
        if (adapter.m_meshShaders) {
            // Taille de groupe que le pilote préfère (NVIDIA plus petite qu'AMD) : choisit la variante des paquets du sol.
            VkPhysicalDeviceMeshShaderPropertiesEXT meshProperties{};
            meshProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_PROPERTIES_EXT;
            VkPhysicalDeviceProperties2 properties{};
            properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            properties.pNext = &meshProperties;
            vkGetPhysicalDeviceProperties2(adapter.m_physicalDevice.physical_device, &properties);
            adapter.m_meshPreferredThreads = meshProperties.maxPreferredMeshWorkGroupInvocations;
        }
        // Ray tracing par ray queries : rayons lancés depuis les shaders existants (ombres du soleil), sans pipeline de
        // ray tracing. RTX 20, RX 6000, Arc et plus récentes ; sans lui (GTX 1060, RX 5700), les cartes d'ombre.
        // FLUX_RAY_TRACING=0 l'ignore : comparaison avec les cartes d'ombre, diagnostic d'un pilote fautif.
        const std::optional<std::string> rayTracingSetting = Platform::ReadEnvironment("FLUX_RAY_TRACING");
        const bool rayTracingPresent = adapter.m_physicalDevice.is_extension_present(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME)
                                    && adapter.m_physicalDevice.is_extension_present(VK_KHR_RAY_QUERY_EXTENSION_NAME)
                                    && adapter.m_physicalDevice.is_extension_present(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);
        if (rayTracingPresent && rayTracingSetting != "0") {
            VkPhysicalDeviceVulkan12Features address{};
            address.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
            address.bufferDeviceAddress = VK_TRUE;
            VkPhysicalDeviceAccelerationStructureFeaturesKHR structures{};
            structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
            structures.accelerationStructure = VK_TRUE;
            VkPhysicalDeviceRayQueryFeaturesKHR rayQuery{};
            rayQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
            rayQuery.rayQuery = VK_TRUE;
            // Entiers 64 bits : les reflets lisent les sommets du triangle touché par leur adresse (Lighting.slang).
            // Présents sur tous les GPU qui ont le ray tracing.
            VkPhysicalDeviceFeatures int64{};
            int64.shaderInt64 = VK_TRUE;
            adapter.m_rayTracing = adapter.m_physicalDevice.enable_features_if_present(int64)
                                && adapter.m_physicalDevice.enable_extension_features_if_present(address)
                                && adapter.m_physicalDevice.enable_extension_features_if_present(structures)
                                && adapter.m_physicalDevice.enable_extension_features_if_present(rayQuery)
                                && adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME)
                                && adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME)
                                && adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_RAY_QUERY_EXTENSION_NAME);
        }
        if (adapter.m_rayTracing) {
            VkPhysicalDeviceAccelerationStructurePropertiesKHR structureProperties{};
            structureProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
            VkPhysicalDeviceProperties2 properties{};
            properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            properties.pNext = &structureProperties;
            vkGetPhysicalDeviceProperties2(adapter.m_physicalDevice.physical_device, &properties);
            adapter.m_scratchAlignment = std::max(structureProperties.minAccelerationStructureScratchOffsetAlignment, 1u);
        }
        // Version utilisée : la plus petite de l'instance et du pilote. Le device ne dépasse jamais la version de
        // l'instance, même si le pilote en accepte une plus récente.
        const uint32_t supported = adapter.m_physicalDevice.properties.apiVersion;
        const uint32_t used = std::min(instance.GetApiVersion(), supported);
        adapter.m_apiVersionNumber = VK_MAKE_API_VERSION(0, VK_API_VERSION_MAJOR(used), VK_API_VERSION_MINOR(used), 0);
        const bool vulkan14 = adapter.m_apiVersionNumber >= VK_API_VERSION_1_4;
        // maintenance5 : le code SPIR-V passe directement à la création du pipeline, sans VkShaderModule à créer puis
        // détruire. Dans le cœur de Vulkan 1.4 (VkPhysicalDeviceVulkan14Features, qui interdit d'y chaîner aussi la
        // structure de l'extension) ; en 1.3, l'extension VK_KHR_maintenance5 des pilotes récents ; sans elle, les
        // modules. FLUX_INLINE_SHADERS=0 l'ignore : diagnostic d'un pilote fautif, et vérification du repli.
        if (Platform::ReadEnvironment("FLUX_INLINE_SHADERS") != "0") {
            if (vulkan14) {
                VkPhysicalDeviceVulkan14Features features14{};
                features14.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
                features14.maintenance5 = VK_TRUE;
                adapter.m_inlineShaders = adapter.m_physicalDevice.enable_extension_features_if_present(features14);
            } else if (adapter.m_physicalDevice.is_extension_present(VK_KHR_MAINTENANCE_5_EXTENSION_NAME)) {
                VkPhysicalDeviceMaintenance5FeaturesKHR maintenance5{};
                maintenance5.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR;
                maintenance5.maintenance5 = VK_TRUE;
                adapter.m_inlineShaders = adapter.m_physicalDevice.enable_extension_features_if_present(maintenance5)
                                          && adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
            }
        }
        // Push descriptors : ressources écrites dans la liste de commandes, sans descriptor set. Cœur de Vulkan 1.4 ; en
        // 1.3, l'extension VK_KHR_push_descriptor ; sans elle, des sets pris dans une réserve (TransientSets).
        // FLUX_PUSH_DESCRIPTORS=0 les ignore : diagnostic d'un pilote fautif, et vérification du repli.
        if (Platform::ReadEnvironment("FLUX_PUSH_DESCRIPTORS") != "0") {
            if (vulkan14) {
                VkPhysicalDeviceVulkan14Features features14{};
                features14.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES;
                features14.pushDescriptor = VK_TRUE;
                adapter.m_pushDescriptors = adapter.m_physicalDevice.enable_extension_features_if_present(features14);
            } else {
                adapter.m_pushDescriptors = adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
            }
        }
        // Diagnostic d'un GPU bloqué, facultatif : repères écrits par le GPU (AMD) et description de la panne.
        adapter.m_bufferMarkers = adapter.m_physicalDevice.enable_extension_if_present(VK_AMD_BUFFER_MARKER_EXTENSION_NAME);
        if (adapter.m_physicalDevice.is_extension_present(VK_EXT_DEVICE_FAULT_EXTENSION_NAME)) {
            VkPhysicalDeviceFaultFeaturesEXT fault{};
            fault.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT;
            fault.deviceFault = VK_TRUE;
            adapter.m_deviceFault = adapter.m_physicalDevice.enable_extension_features_if_present(fault)
                                    && adapter.m_physicalDevice.enable_extension_if_present(VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        }

        // Horloges du CPU et du GPU sur la même échelle (Timestamps), facultatif : sans elles, pas de cause aux arrêts du GPU.
        const auto canCalibrate = [&](PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR getDomains) {
            std::array<VkTimeDomainKHR, 16> domains{};
            auto count = static_cast<std::uint32_t>(domains.size());
            if (!getDomains || getDomains(adapter.GetHandle(), &count, domains.data()) < VK_SUCCESS) {
                return false;
            }
            const auto known = std::span(domains).first(count);
            return std::ranges::contains(known, VK_TIME_DOMAIN_DEVICE_KHR)
                   && std::ranges::contains(known, VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR);
        };
        if (adapter.m_physicalDevice.is_extension_present(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
            if (canCalibrate(vkGetPhysicalDeviceCalibrateableTimeDomainsKHR)
                && adapter.m_physicalDevice.enable_extension_if_present(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
                adapter.m_calibration = Calibration::Khr;
            }
        } else if (adapter.m_physicalDevice.is_extension_present(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
                   && canCalibrate(vkGetPhysicalDeviceCalibrateableTimeDomainsEXT)
                   && adapter.m_physicalDevice.enable_extension_if_present(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)) {
            adapter.m_calibration = Calibration::Ext;
        }

        adapter.m_apiVersion = std::format("{}.{} (GPU : {}.{}.{})", VK_API_VERSION_MAJOR(used), VK_API_VERSION_MINOR(used),
                                           VK_API_VERSION_MAJOR(supported), VK_API_VERSION_MINOR(supported),
                                           VK_API_VERSION_PATCH(supported));
        return adapter;
    }

    PFN_vkGetCalibratedTimestampsKHR Adapter::GetCalibratedTimestamps() const {
        switch (m_calibration) {
            case Calibration::Khr: return vkGetCalibratedTimestampsKHR;
            case Calibration::Ext: return vkGetCalibratedTimestampsEXT;
            case Calibration::None: break;
        }
        return nullptr;
    }

    std::uint32_t Adapter::GetTimestampBits(std::uint32_t family) const {
        const std::vector<VkQueueFamilyProperties> families = m_physicalDevice.get_queue_families();
        return family < families.size() ? families[family].timestampValidBits : 0;
    }

    float Adapter::GetTimestampPeriod(std::uint32_t family) const {
        const std::vector<VkQueueFamilyProperties> families = m_physicalDevice.get_queue_families();
        if (family >= families.size() || families[family].timestampValidBits == 0) {
            return 0.0f;
        }
        return m_physicalDevice.properties.limits.timestampPeriod;
    }
}
