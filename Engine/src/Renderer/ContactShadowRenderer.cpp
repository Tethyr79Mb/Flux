#include "Renderer/ContactShadowRenderer.hpp"

#include "Flux/Platform/Filesystem.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace Flux {
    namespace {
        // Doit correspondre à ContactShadowParams dans shaders/ContactShadows.slang.
        struct ContactShadowParams
        {
            std::array<float, 4> right;
            std::array<float, 4> up;
            std::array<float, 4> forward;
            std::array<float, 4> toSun;
            std::array<float, 4> size;     // largeur, hauteur, mètres par pixel à 1 m, longueur
            std::array<float, 4> settings; // épaisseur, longueur la plus grande à l'écran (pixels)
            std::array<std::uint32_t, 4> options; // image (bruit), nombre de pas
        };
        static_assert(sizeof(ContactShadowParams) == 112);

        constexpr std::uint32_t DepthSlot = 0;
        constexpr std::uint32_t BaseSlot = 1;
        constexpr std::uint32_t NormalSlot = 2;
        constexpr std::uint32_t TargetSlot = 3;
        constexpr std::uint32_t GroupSize = 8; // comme dans ContactShadows.slang
        // Longueur la plus grande à l'écran, en pixels de rendu : tout près de la caméra, les lectures restent proches
        // dans le cache (8 pixels par pas en Moyenne).
        constexpr float MaxScreenLength = 64.0f;
    }

    std::expected<std::unique_ptr<ContactShadowRenderer>, std::string> ContactShadowRenderer::Create(RHI::Device& device) {
        std::unique_ptr<ContactShadowRenderer> renderer(new ContactShadowRenderer(device));
        auto pointSampler = device.CreateSampler({.filter = RHI::Filter::Nearest, .mipFilter = RHI::Filter::Nearest,
                                                  .address = RHI::AddressMode::ClampToEdge});
        if (!pointSampler) {
            return std::unexpected(pointSampler.error());
        }
        renderer->m_pointSampler = std::move(*pointSampler);

        constexpr RHI::ShaderStage compute = RHI::ShaderStage::Compute;
        constexpr std::array bindings{
            RHI::Binding{DepthSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{BaseSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{NormalSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{TargetSlot, RHI::BindingType::StorageTexture, compute},
        };
        auto layout = device.CreateBindGroupLayout({.bindings = bindings, .maxGroups = 1});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        renderer->m_layout = std::move(*layout);
        renderer->m_group = device.CreateBindGroup(*renderer->m_layout);
        if (!renderer->m_group) {
            return std::unexpected("allocation du groupe des ombres de contact");
        }

        const std::array<const RHI::BindGroupLayout*, 1> layouts{renderer->m_layout.get()};
        const auto shader = Platform::GetExecutableDirectory() / "shaders" / "ContactShadows.spv";
        auto pipeline = device.CreateComputePipeline({shader, "computeContactShadows", layouts, sizeof(ContactShadowParams)});
        if (!pipeline) {
            return std::unexpected(pipeline.error());
        }
        renderer->m_pipeline = std::move(*pipeline);
        return renderer;
    }

    void ContactShadowRenderer::Bind(const Targets& targets) {
        m_extent = targets.depth->GetExtent();
        m_group->SetTexture(DepthSlot, *targets.depth, *m_pointSampler);
        m_group->SetTexture(BaseSlot, *targets.base, *m_pointSampler);
        m_group->SetTexture(NormalSlot, *targets.normals, *m_pointSampler);
        m_group->SetStorageTexture(TargetSlot, *targets.mask);
    }

    void ContactShadowRenderer::Compute(RHI::CommandList& commands, const MeshRenderer::RayShadowView& view,
                                        const Settings& settings) const {
        // Hauteur du champ à 1 m (deux fois la longueur de `up`) sur la hauteur de l'image.
        const float upLength = std::sqrt(view.up[0] * view.up[0] + view.up[1] * view.up[1] + view.up[2] * view.up[2]);
        const std::uint32_t steps = m_quality == ContactShadowQuality::High ? 16u : 8u;
        const ContactShadowParams params{
            view.right, view.up, view.forward, view.toSun,
            {static_cast<float>(m_extent.width), static_cast<float>(m_extent.height),
             2.0f * upLength / static_cast<float>(std::max(m_extent.height, 1u)), std::max(settings.length, 0.0f)},
            {std::max(settings.thickness, 0.001f), MaxScreenLength, 0.0f, 0.0f},
            {view.noiseFrame, steps, 0u, 0u}};
        commands.BindPipeline(*m_pipeline);
        commands.SetBindGroup(0, *m_group);
        commands.PushConstants(&params, sizeof(params));
        commands.Dispatch((m_extent.width + GroupSize - 1) / GroupSize, (m_extent.height + GroupSize - 1) / GroupSize);
    }
}
