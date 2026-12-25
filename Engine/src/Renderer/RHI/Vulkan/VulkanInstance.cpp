#include "Renderer/RHI/Vulkan/VulkanInstance.hpp"

#include "Flux/Platform/Environment.hpp"

#include <cstdio>
#include <cstring>
#include <format>

namespace Flux::Vk {
#ifndef NDEBUG
    namespace {
        // Messages dus aux shaders de la DLL d'AMD (FSR SDK 2.4.0, le dernier au 2026-12-21), sans rien à corriger de
        // notre côté : ils noyaient les vrais. À revoir à chaque nouvelle version du SDK.
        // - FormatMismatch : images internes créées dans un autre format que celui que le shader déclare
        //   (rw_luma_history, rw_recurrent_0) ;
        // - OpImageWrite-08795 : 3 composantes écrites dans des images RGBA16F (rw_reprojected_color, rw_rcas_output…),
        //   dont l'alpha reste indéfini ; Flux ne lit pas celui de l'image de sortie.
        // Reconnus au préfixe « rw_ » des variables de FSR, qu'aucun shader de Flux ne doit prendre : la même erreur
        // chez nous reste affichée.
        bool IsFsrMessage(const char* id, const char* message) {
            return (std::strcmp(id, "Undefined-Value-StorageImage-FormatMismatch-ImageView") == 0
                    || std::strcmp(id, "VUID-vkCmdDispatch-OpImageWrite-08795") == 0)
                && std::strstr(message, "rw_") != nullptr;
        }

        // Comme le messager par défaut de vk-bootstrap, sans les messages de FSR.
        VKAPI_ATTR VkBool32 VKAPI_CALL OnDebugMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                      VkDebugUtilsMessageTypeFlagsEXT type,
                                                      const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
            const char* id = data->pMessageIdName ? data->pMessageIdName : "";
            if (IsFsrMessage(id, data->pMessage)) {
                return VK_FALSE;
            }
            std::printf("[%s: %s] - %s\n%s\n", vkb::to_string_message_severity(severity),
                        vkb::to_string_message_type(type), id, data->pMessage);
            return VK_FALSE;
        }
    }
#endif

    std::expected<std::unique_ptr<Instance>, std::string> Instance::Create(bool headless) {
        if (volkInitialize() != VK_SUCCESS) {
            return std::unexpected("vulkan-1.dll introuvable : installe ou mets à jour le pilote graphique");
        }
        // Le constructeur est privé : pas de std::make_unique.
        std::unique_ptr<Instance> instance(new Instance());

        // Vulkan 1.4 quand le chargeur (vulkan-1.dll) la connaît, 1.3 sinon : la version de l'instance borne celle du
        // device, qui prend ensuite la plus petite des deux (Adapter::Select). Un chargeur 1.3 refuserait une instance
        // 1.4 et un device 1.4 sans lui. FLUX_VULKAN_14=0 reste en 1.3 : vérification du repli sur une carte récente.
        const std::uint32_t loaderVersion = volkGetInstanceVersion();
        const bool vulkan14 = loaderVersion >= VK_API_VERSION_1_4 && Platform::ReadEnvironment("FLUX_VULKAN_14") != "0";
        vkb::InstanceBuilder builder(vkGetInstanceProcAddr);
        builder.set_app_name("Flux")
               .set_engine_name("FluxEngine")
               .set_headless(headless)
               .require_api_version(vulkan14 ? VK_API_VERSION_1_4 : VK_API_VERSION_1_3);
#ifndef NDEBUG
        // Actives seulement si le SDK Vulkan est installé ; sinon on continue sans.
        builder.request_validation_layers(true)
               .set_debug_callback(OnDebugMessage);
#else
        // Noms des étapes (BeginStep) visibles dans Radeon GPU Profiler, Nsight ou RenderDoc, même en Release.
        if (const auto system = vkb::SystemInfo::get_system_info(vkGetInstanceProcAddr);
            system && system->is_extension_available(VK_EXT_DEBUG_UTILS_EXTENSION_NAME)) {
            builder.enable_extension(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            instance->m_debugLabels = true;
        }
#endif
        auto built = builder.build();
        if (!built) {
            return std::unexpected(std::format("création de l'instance Vulkan : {}", built.error().message()));
        }
        instance->m_instance = built.value();
#ifndef NDEBUG
        instance->m_debugLabels = instance->m_instance.debug_messenger != VK_NULL_HANDLE; // le messager exige l'extension
#endif
        volkLoadInstance(instance->m_instance.instance);
        return instance;
    }

    Instance::~Instance() {
        if (m_instance.instance != VK_NULL_HANDLE) {
            vkb::destroy_instance(m_instance);
        }
    }
}
