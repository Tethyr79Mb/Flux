#include "Renderer/RHI/Vulkan/VulkanPipeline.hpp"

#include <array>
#include <cstdint>
#include <fstream>
#include <utility>
#include <vector>

namespace Flux::Vk {
    namespace {
        std::expected<std::vector<uint32_t>, std::string> ReadSpirv(const std::filesystem::path& path) {
            std::ifstream file(path, std::ios::binary | std::ios::ate);
            if (!file) {
                return std::unexpected("shader introuvable : " + path.string());
            }
            const auto size = static_cast<std::size_t>(file.tellg());
            if (size == 0 || size % sizeof(uint32_t) != 0) {
                return std::unexpected("fichier SPIR-V invalide : " + path.string());
            }
            std::vector<uint32_t> code(size / sizeof(uint32_t));
            file.seekg(0);
            file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(size));
            return code;
        }

        // Code d'un shader prêt à donner aux étapes d'un pipeline : chaîné tel quel (VK_KHR_maintenance5), sinon dans un
        // VkShaderModule détruit avec lui, une fois le pipeline créé ou raté. Ne pas déplacer après Attach (pointeurs).
        class ShaderCode {
            public:
            ShaderCode(VkDevice device, std::vector<uint32_t> code) : m_device(device), m_code(std::move(code)) {
                m_info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
                m_info.codeSize = m_code.size() * sizeof(uint32_t);
                m_info.pCode = m_code.data();
            }
            ~ShaderCode() {
                if (m_module != VK_NULL_HANDLE) {
                    vkDestroyShaderModule(m_device, m_module, nullptr);
                }
            }
            ShaderCode(const ShaderCode&) = delete;
            ShaderCode& operator=(const ShaderCode&) = delete;

            bool Prepare(bool inlineCode) {
                return inlineCode || Check(vkCreateShaderModule(m_device, &m_info, nullptr, &m_module), "vkCreateShaderModule");
            }
            void Attach(VkPipelineShaderStageCreateInfo& stage) const {
                stage.module = m_module;
                stage.pNext = m_module == VK_NULL_HANDLE ? &m_info : nullptr;
            }

            private:
            VkDevice m_device = VK_NULL_HANDLE;
            std::vector<uint32_t> m_code;
            VkShaderModuleCreateInfo m_info{};
            VkShaderModule m_module = VK_NULL_HANDLE;
        };

        VkResult CreateLayout(VkDevice device, std::span<const VkDescriptorSetLayout> setLayouts,
                              std::span<const VkPushConstantRange> pushConstants, VkPipelineLayout& layout) {
            VkPipelineLayoutCreateInfo layoutInfo{};
            layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
            layoutInfo.setLayoutCount = static_cast<uint32_t>(setLayouts.size());
            layoutInfo.pSetLayouts = setLayouts.data();
            layoutInfo.pushConstantRangeCount = static_cast<uint32_t>(pushConstants.size());
            layoutInfo.pPushConstantRanges = pushConstants.data();
            return vkCreatePipelineLayout(device, &layoutInfo, nullptr, &layout);
        }
    }

    std::expected<Pipeline, std::string> Pipeline::CreateCompute(VkDevice device, const ComputePipelineDesc& desc) {
        auto code = ReadSpirv(desc.shaderPath);
        if (!code) {
            return std::unexpected(code.error());
        }
        ShaderCode shader(device, std::move(*code));
        if (!shader.Prepare(desc.inlineShaders)) {
            return std::unexpected("création du module de " + desc.shaderPath.string());
        }
        Pipeline pipeline;
        pipeline.m_device = device;
        pipeline.m_bindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
        pipeline.m_pushStages = VK_SHADER_STAGE_COMPUTE_BIT;
        const VkPushConstantRange pushConstants{VK_SHADER_STAGE_COMPUTE_BIT, 0, desc.pushConstantsSize};
        const std::span<const VkPushConstantRange> ranges(&pushConstants, desc.pushConstantsSize > 0 ? 1 : 0);
        if (!Check(CreateLayout(device, desc.setLayouts, ranges, pipeline.m_layout), "vkCreatePipelineLayout")) {
            return std::unexpected("création du pipeline layout");
        }

        VkComputePipelineCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        pipelineInfo.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        shader.Attach(pipelineInfo.stage);
        pipelineInfo.stage.pName = desc.entryPoint;
        pipelineInfo.layout = pipeline.m_layout;
        const VkResult result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline.m_pipeline);
        if (!Check(result, "vkCreateComputePipelines")) {
            return std::unexpected("création du pipeline de calcul pour " + desc.shaderPath.string());
        }
        return pipeline;
    }

    std::expected<Pipeline, std::string> Pipeline::CreateGraphics(VkDevice device, const GraphicsPipelineDesc& desc) {
        auto code = ReadSpirv(desc.shaderPath);
        if (!code) {
            return std::unexpected(code.error());
        }
        ShaderCode shader(device, std::move(*code));
        if (!shader.Prepare(desc.inlineShaders)) {
            return std::unexpected("création du module de " + desc.shaderPath.string());
        }

        Pipeline pipeline;
        pipeline.m_device = device;
        pipeline.m_pushStages = desc.pushConstants.empty() ? 0 : desc.pushConstants.front().stageFlags;
        if (!Check(CreateLayout(device, desc.setLayouts, desc.pushConstants, pipeline.m_layout), "vkCreatePipelineLayout")) {
            return std::unexpected("création du pipeline layout");
        }

        std::array<VkPipelineShaderStageCreateInfo, 3> stages{};
        uint32_t stageCount = 0;
        const auto addStage = [&](VkShaderStageFlagBits stage, const char* entryPoint) {
            VkPipelineShaderStageCreateInfo& info = stages[stageCount++];
            info.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
            info.stage = stage;
            shader.Attach(info);
            info.pName = entryPoint;
        };
        const bool mesh = desc.meshEntryPoint != nullptr;
        if (mesh) {
            if (desc.taskEntryPoint) {
                addStage(VK_SHADER_STAGE_TASK_BIT_EXT, desc.taskEntryPoint);
            }
            addStage(VK_SHADER_STAGE_MESH_BIT_EXT, desc.meshEntryPoint);
        } else {
            addStage(VK_SHADER_STAGE_VERTEX_BIT, desc.vertexEntryPoint);
        }
        // Sans fragment (carte d'ombres) : la profondeur seule, les pixels ne passent par aucun programme.
        if (desc.fragmentEntryPoint) {
            addStage(VK_SHADER_STAGE_FRAGMENT_BIT, desc.fragmentEntryPoint);
        }

        VkPipelineVertexInputStateCreateInfo vertexInput{};
        vertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vertexInput.vertexBindingDescriptionCount = static_cast<uint32_t>(desc.vertexBindings.size());
        vertexInput.pVertexBindingDescriptions = desc.vertexBindings.data();
        vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(desc.vertexAttributes.size());
        vertexInput.pVertexAttributeDescriptions = desc.vertexAttributes.data();

        VkPipelineInputAssemblyStateCreateInfo inputAssembly{};
        inputAssembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

        // Les tailles réelles sont données à chaque frame (vkCmdSetViewport / vkCmdSetScissor).
        VkPipelineViewportStateCreateInfo viewportState{};
        viewportState.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        viewportState.viewportCount = 1;
        viewportState.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo rasterization{};
        rasterization.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rasterization.polygonMode = VK_POLYGON_MODE_FILL;
        rasterization.cullMode = desc.cullMode;
        rasterization.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rasterization.lineWidth = 1.0f;
        rasterization.depthClampEnable = desc.depthClamp ? VK_TRUE : VK_FALSE;
        if (desc.depthBiasConstant != 0.0f || desc.depthBiasSlope != 0.0f) {
            rasterization.depthBiasEnable = VK_TRUE;
            rasterization.depthBiasConstantFactor = desc.depthBiasConstant;
            rasterization.depthBiasSlopeFactor = desc.depthBiasSlope;
        }

        VkPipelineMultisampleStateCreateInfo multisample{};
        multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo depthStencil{};
        depthStencil.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        depthStencil.depthTestEnable = desc.depthTest ? VK_TRUE : VK_FALSE;
        depthStencil.depthWriteEnable = desc.depthWrite ? VK_TRUE : VK_FALSE;
        depthStencil.depthCompareOp = desc.depthCompare;

        VkPipelineColorBlendAttachmentState blendAttachment{};
        blendAttachment.colorWriteMask = !desc.writeColor ? 0
                                       : VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT
                                             | VK_COLOR_COMPONENT_A_BIT;
        if (desc.alphaBlend) {
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (desc.premultipliedBlend) {
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (desc.decalBlend) {
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
            blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (desc.transmissionBlend) {
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_SRC1_COLOR;
            blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        } else if (desc.additiveBlend) {
            blendAttachment.blendEnable = VK_TRUE;
            blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.colorBlendOp = VK_BLEND_OP_ADD;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            blendAttachment.alphaBlendOp = VK_BLEND_OP_ADD;
        }

        // Cibles suivantes : des données jamais mélangées (mouvement, normales), sauf sur demande (lumière du soleil à
        // part, voilée par l'eau). Elles s'arrêtent à la première sans format.
        constexpr VkColorComponentFlags all = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT
                                            | VK_COLOR_COMPONENT_A_BIT;
        std::array<VkPipelineColorBlendAttachmentState, RHI::MaxColorTargets> blendAttachments{blendAttachment};
        std::array<VkFormat, RHI::MaxColorTargets> colorFormats{desc.colorFormat};
        const bool hasColor = desc.colorFormat != VK_FORMAT_UNDEFINED; // sinon : profondeur seule
        uint32_t colorCount = hasColor ? 1 : 0;
        for (const GraphicsPipelineDesc::ExtraColor& extra : desc.extraColors) {
            if (!hasColor || extra.format == VK_FORMAT_UNDEFINED) {
                break;
            }
            VkPipelineColorBlendAttachmentState& state = blendAttachments[colorCount];
            state = extra.blend ? blendAttachment : VkPipelineColorBlendAttachmentState{};
            state.colorWriteMask = extra.write ? (all & extra.channels) : 0; // VK_COLOR_COMPONENT_R_BIT = 1 … A_BIT = 8
            colorFormats[colorCount++] = extra.format;
        }
        VkPipelineColorBlendStateCreateInfo colorBlend{};
        colorBlend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        colorBlend.attachmentCount = colorCount;
        colorBlend.pAttachments = blendAttachments.data();

        constexpr std::array dynamicStates{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamicState{};
        dynamicState.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dynamicState.dynamicStateCount = static_cast<uint32_t>(dynamicStates.size());
        dynamicState.pDynamicStates = dynamicStates.data();

        // Dynamic rendering : on déclare les formats des attachments au lieu d'un VkRenderPass.
        VkPipelineRenderingCreateInfo renderingInfo{};
        renderingInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        renderingInfo.colorAttachmentCount = colorCount;
        renderingInfo.pColorAttachmentFormats = colorFormats.data();
        renderingInfo.depthAttachmentFormat = desc.depthFormat;

        VkGraphicsPipelineCreateInfo pipelineInfo{};
        pipelineInfo.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        pipelineInfo.pNext = &renderingInfo;
        pipelineInfo.stageCount = stageCount;
        pipelineInfo.pStages = stages.data();
        // Un pipeline à mesh shaders n'a ni sommets ni assemblage : son étape de maillage sort les triangles.
        pipelineInfo.pVertexInputState = mesh ? nullptr : &vertexInput;
        pipelineInfo.pInputAssemblyState = mesh ? nullptr : &inputAssembly;
        pipelineInfo.pViewportState = &viewportState;
        pipelineInfo.pRasterizationState = &rasterization;
        pipelineInfo.pMultisampleState = &multisample;
        pipelineInfo.pDepthStencilState = desc.depthFormat != VK_FORMAT_UNDEFINED ? &depthStencil : nullptr;
        pipelineInfo.pColorBlendState = &colorBlend;
        pipelineInfo.pDynamicState = &dynamicState;
        pipelineInfo.layout = pipeline.m_layout;

        const VkResult result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline.m_pipeline);
        if (!Check(result, "vkCreateGraphicsPipelines")) {
            return std::unexpected("création du pipeline pour " + desc.shaderPath.string());
        }
        return pipeline;
    }

    Pipeline::~Pipeline() {
        Reset();
    }

    Pipeline::Pipeline(Pipeline&& other) noexcept
        : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
          m_layout(std::exchange(other.m_layout, VK_NULL_HANDLE)),
          m_pipeline(std::exchange(other.m_pipeline, VK_NULL_HANDLE)),
          m_bindPoint(other.m_bindPoint),
          m_pushStages(other.m_pushStages) {}

    Pipeline& Pipeline::operator=(Pipeline&& other) noexcept {
        if (this != &other) {
            Reset();
            m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
            m_layout = std::exchange(other.m_layout, VK_NULL_HANDLE);
            m_pipeline = std::exchange(other.m_pipeline, VK_NULL_HANDLE);
            m_bindPoint = other.m_bindPoint;
            m_pushStages = other.m_pushStages;
        }
        return *this;
    }

    void Pipeline::Reset() {
        if (m_device != VK_NULL_HANDLE) {
            vkDestroyPipeline(m_device, m_pipeline, nullptr);
            vkDestroyPipelineLayout(m_device, m_layout, nullptr);
        }
        m_pipeline = VK_NULL_HANDLE;
        m_layout = VK_NULL_HANDLE;
    }
}
