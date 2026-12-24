#pragma once

#include "Flux/Renderer/RHI/RHITypes.hpp"
#include "Renderer/RHI/Vulkan/Vulkan.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>

namespace Flux::Vk {
    struct GraphicsPipelineDesc {
        // Module SPIR-V contenant les deux points d'entrée (compilé par Slang).
        std::filesystem::path shaderPath;
        const char* vertexEntryPoint = "vertexMain";
        const char* fragmentEntryPoint = "fragmentMain";
        // Mesh shaders : étape de maillage (et de tâche, facultative) à la place des sommets, sans entrée de sommets.
        const char* taskEntryPoint = nullptr;
        const char* meshEntryPoint = nullptr;

        std::span<const VkVertexInputBindingDescription> vertexBindings;
        std::span<const VkVertexInputAttributeDescription> vertexAttributes;

        std::span<const VkDescriptorSetLayout> setLayouts;
        std::span<const VkPushConstantRange> pushConstants;

        VkFormat colorFormat = VK_FORMAT_UNDEFINED;
        // Cibles suivantes de la passe, jusqu'à la première UNDEFINED (RHI::ExtraColorTarget) ; sans write, masque
        // d'écriture vide ; avec blend, mélangée comme la première cible.
        struct ExtraColor
        {
            VkFormat format = VK_FORMAT_UNDEFINED;
            bool write = false;
            bool blend = false;
            std::uint8_t channels = 0xF; // r, g, b, a : VK_COLOR_COMPONENT_*_BIT
        };
        std::array<ExtraColor, RHI::MaxColorTargets - 1> extraColors{};
        // false : masque d'écriture vide sur la première cible aussi (profondeur seule dans une passe avec couleur).
        bool writeColor = true;
        // Doit correspondre à la passe, même si ce pipeline ne teste pas la profondeur.
        VkFormat depthFormat = VK_FORMAT_UNDEFINED;
        bool depthTest = false;
        bool depthWrite = false;
        VkCompareOp depthCompare = VK_COMPARE_OP_GREATER; // reverse-Z : plus proche = plus grand

        // Les maillages sont en sens antihoraire vu de l'extérieur.
        VkCullModeFlags cullMode = VK_CULL_MODE_NONE;
        // Mélange alpha classique (couleur non prémultipliée), pour l'UI et le texte.
        bool alphaBlend = false;
        // Couleur ajoutée à celle de derrière (flammes) ; l'alpha de la cible ne change pas.
        bool additiveBlend = false;
        bool premultipliedBlend = false; // couleur déjà multipliée par son alpha (transparents de la scène)
        bool decalBlend = false;         // comme alphaBlend, l'alpha de la cible gardé (décalques du G-buffer)
        bool transmissionBlend = false;  // fond x deuxième sortie + première (verre teinté)
        // Décalage de profondeur (cartes d'ombres) ; 0 et 0 : aucun.
        float depthBiasConstant = 0.0f;
        float depthBiasSlope = 0.0f;
        bool depthClamp = false; // VkPipelineRasterizationStateCreateInfo::depthClampEnable
        bool inlineShaders = false; // Device::HasInlineShaders : SPIR-V passé sans VkShaderModule
    };

    struct ComputePipelineDesc {
        std::filesystem::path shaderPath;
        const char* entryPoint = "computeMain";
        std::span<const VkDescriptorSetLayout> setLayouts;
        std::uint32_t pushConstantsSize = 0;
        bool inlineShaders = false; // Device::HasInlineShaders : SPIR-V passé sans VkShaderModule
    };

    // Pipeline graphique (dynamic rendering ; viewport et scissor dynamiques) ou de calcul.
    class Pipeline {
        public:
        static std::expected<Pipeline, std::string> CreateGraphics(VkDevice device, const GraphicsPipelineDesc& desc);
        static std::expected<Pipeline, std::string> CreateCompute(VkDevice device, const ComputePipelineDesc& desc);

        Pipeline() = default;
        ~Pipeline();

        Pipeline(const Pipeline&) = delete;
        Pipeline& operator=(const Pipeline&) = delete;
        Pipeline(Pipeline&& other) noexcept;
        Pipeline& operator=(Pipeline&& other) noexcept;

        VkPipeline GetHandle() const { return m_pipeline; }
        VkPipelineLayout GetLayout() const { return m_layout; }
        VkPipelineBindPoint GetBindPoint() const { return m_bindPoint; }
        // Étapes qui voient les push constants.
        VkShaderStageFlags GetPushStages() const { return m_pushStages; }

        private:
        void Reset();

        VkDevice m_device = VK_NULL_HANDLE;
        VkPipelineLayout m_layout = VK_NULL_HANDLE;
        VkPipeline m_pipeline = VK_NULL_HANDLE;
        VkPipelineBindPoint m_bindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        VkShaderStageFlags m_pushStages = 0;
    };
}
