#include "Renderer/RayReflectionRenderer.hpp"

#include "Flux/Platform/Filesystem.hpp"
#include "Renderer/MeshRenderer.hpp"

namespace Flux {
    namespace {
        // Doit correspondre à DrawParams dans shaders/Mesh.slang, comme LightingParams (LightingRenderer.cpp) :
        // color.x, plan proche de la caméra ; color.w, 1 si l'historique est repris.
        struct ReflectionParams
        {
            std::array<float, 4> color;
            std::array<std::uint32_t, 16> unused;
        };
        static_assert(sizeof(ReflectionParams) == 80);

        // Comme dans Lighting.slang (groupe 3 des passes de reflets).
        constexpr std::uint32_t DepthSlot = 0;
        constexpr std::uint32_t NormalSlot = 2;
        constexpr std::uint32_t ColorSlot = 4;
        constexpr std::uint32_t RaysSlot = 10;
        constexpr std::uint32_t WeightSlot = 11;
        constexpr std::uint32_t FilteredSlot = 12;
        constexpr std::uint32_t FilteredReadSlot = 13;
        constexpr std::uint32_t HistorySlot = 14;
        constexpr std::uint32_t HistoryWriteSlot = 15;
        constexpr std::uint32_t GroupSize = 8; // LightingGroupSize
    }

    std::expected<std::unique_ptr<RayReflectionRenderer>, std::string> RayReflectionRenderer::Create(RHI::Device& device,
                                                                                                     const MeshRenderer& meshes) {
        std::unique_ptr<RayReflectionRenderer> renderer(new RayReflectionRenderer(device, meshes));
        auto pointSampler = device.CreateSampler({.filter = RHI::Filter::Nearest, .mipFilter = RHI::Filter::Nearest,
                                                  .address = RHI::AddressMode::ClampToEdge});
        auto linearSampler = device.CreateSampler({.filter = RHI::Filter::Linear, .mipFilter = RHI::Filter::Nearest,
                                                   .address = RHI::AddressMode::ClampToEdge});
        if (!pointSampler || !linearSampler) {
            return std::unexpected(!pointSampler ? pointSampler.error() : linearSampler.error());
        }
        renderer->m_pointSampler = std::move(*pointSampler);
        renderer->m_linearSampler = std::move(*linearSampler);

        constexpr RHI::ShaderStage compute = RHI::ShaderStage::Compute;
        constexpr std::array bindings{
            RHI::Binding{DepthSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{NormalSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{ColorSlot, RHI::BindingType::StorageTexture, compute},
            RHI::Binding{RaysSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{WeightSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{FilteredSlot, RHI::BindingType::StorageTexture, compute},
            RHI::Binding{FilteredReadSlot, RHI::BindingType::Texture, compute},
            RHI::Binding{HistorySlot, RHI::BindingType::Texture, compute},
            RHI::Binding{HistoryWriteSlot, RHI::BindingType::StorageTexture, compute},
        };
        auto layout = device.CreateBindGroupLayout({.bindings = bindings, .maxGroups = 3});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        renderer->m_layout = std::move(*layout);
        renderer->m_filterGroup = device.CreateBindGroup(*renderer->m_layout);
        for (auto& group : renderer->m_resolveGroups) {
            group = device.CreateBindGroup(*renderer->m_layout);
        }
        if (!renderer->m_filterGroup || !renderer->m_resolveGroups[0] || !renderer->m_resolveGroups[1]) {
            return std::unexpected("allocation des groupes des reflets en rayons");
        }

        const std::array<const RHI::BindGroupLayout*, 3> scene = meshes.GetSceneLayouts();
        const std::array<const RHI::BindGroupLayout*, 4> layouts{scene[0], scene[1], scene[2], renderer->m_layout.get()};
        const auto shader = Platform::GetExecutableDirectory() / "shaders" / "LightingRays.spv";
        auto filter = device.CreateComputePipeline({shader, "computeReflectionFilter", layouts, sizeof(ReflectionParams)});
        auto resolve = device.CreateComputePipeline({shader, "computeReflectionResolve", layouts, sizeof(ReflectionParams)});
        if (!filter || !resolve) {
            return std::unexpected(!filter ? filter.error() : resolve.error());
        }
        renderer->m_filter = std::move(*filter);
        renderer->m_resolve = std::move(*resolve);
        return renderer;
    }

    void RayReflectionRenderer::Bind(const Targets& targets) {
        m_extent = targets.depth->GetExtent();
        m_filterGroup->SetTexture(DepthSlot, *targets.depth, *m_pointSampler);
        m_filterGroup->SetTexture(NormalSlot, *targets.normals, *m_pointSampler);
        m_filterGroup->SetTexture(RaysSlot, *targets.rays, *m_pointSampler);
        m_filterGroup->SetTexture(WeightSlot, *targets.weight, *m_pointSampler);
        m_filterGroup->SetStorageTexture(FilteredSlot, *targets.filtered);
        for (std::uint32_t target = 0; target < 2; ++target) {
            RHI::BindGroup& group = *m_resolveGroups[target];
            group.SetTexture(DepthSlot, *targets.depth, *m_pointSampler);
            group.SetTexture(NormalSlot, *targets.normals, *m_pointSampler);
            group.SetTexture(WeightSlot, *targets.weight, *m_pointSampler);
            group.SetTexture(FilteredReadSlot, *targets.filtered, *m_pointSampler);
            group.SetTexture(HistorySlot, *targets.history[1 - target], *m_linearSampler);
            group.SetStorageTexture(HistoryWriteSlot, *targets.history[target]);
            group.SetStorageTexture(ColorSlot, *targets.color);
        }
        m_historyValid = false; // textures refaites
    }

    void RayReflectionRenderer::Run(RHI::CommandList& commands, std::uint32_t frameIndex, const RHI::Pipeline& pipeline,
                                    const RHI::BindGroup& group, float nearPlane, bool history) const {
        const ReflectionParams params{{nearPlane, 0.0f, 0.0f, history ? 1.0f : 0.0f}, {}};
        commands.BindPipeline(pipeline);
        m_meshes.BindScene(commands, frameIndex);
        commands.SetBindGroup(3, group);
        commands.PushConstants(&params, sizeof(params));
        commands.Dispatch((m_extent.width + GroupSize - 1) / GroupSize, (m_extent.height + GroupSize - 1) / GroupSize);
    }

    void RayReflectionRenderer::Filter(RHI::CommandList& commands, std::uint32_t frameIndex, float nearPlane) const {
        Run(commands, frameIndex, *m_filter, *m_filterGroup, nearPlane, false);
    }

    void RayReflectionRenderer::Resolve(RHI::CommandList& commands, std::uint32_t frameIndex, float nearPlane, std::uint32_t target) {
        Run(commands, frameIndex, *m_resolve, *m_resolveGroups[target], nearPlane, m_historyValid);
        m_historyValid = true;
    }
}
