#include "Planetology/TreeRenderer.hpp"

#include "Flux/Graphics/Camera.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace Flux::Planetology {
    namespace {
        // Forêts au loin : de 180 m à la portée des arbres (5 km), une sphère d'environ 6 km de rayon : un texel fait
        // environ 3 m en 4096 (64 Mo), 6 m en 2048 (16 Mo) sur le minimum. La cime d'un arbre en couvre quelques-uns.
        constexpr std::uint32_t ForestShadowResolution = 4096;
        constexpr std::uint32_t ForestShadowResolutionMinimum = 2048;
        // La première tranche va jusqu'à 1 km.
        constexpr float ForestShadowSplit = 1000.0f;

        // Sphère du modèle détaillé, celle de la capture de son imposteur.
        Math::LinearColor BoundingSphere(const GpuModel& model) {
            const Math::Vector3f center = model.bounds.GetCenter();
            return {center.x, center.y, center.z, Math::Length(model.bounds.GetSize() * 0.5f)};
        }
    }

    std::expected<std::unique_ptr<TreeRenderer>, std::string> TreeRenderer::Create(RHI::Device& device, ModelCache& models) {
        std::unique_ptr<TreeRenderer> renderer(new TreeRenderer(models));
        auto vegetation = VegetationRenderer::Create(device);
        if (!vegetation) {
            return std::unexpected(vegetation.error());
        }
        renderer->m_vegetation = std::move(*vegetation);
        auto impostors = TreeImpostors::Create(device, models);
        if (!impostors) {
            return std::unexpected(impostors.error());
        }
        renderer->m_impostors = std::move(*impostors);
        constexpr std::array<std::uint32_t, VegetationRenderer::ImpostorIndices> quad{0, 1, 2, 2, 1, 3};
        auto quadIndices = device.CreateBuffer({sizeof(quad), RHI::BufferUsage::Index}, quad.data());
        if (!quadIndices) {
            return std::unexpected(quadIndices.error());
        }
        renderer->m_impostorIndices = std::move(*quadIndices);
        // Configuration minimum reconnue à l'absence de mesh shaders, comme pour les ombres du relief (MeshRenderer).
        const std::uint32_t resolution = device.HasMeshShaders() ? ForestShadowResolution : ForestShadowResolutionMinimum;
        auto forestShadowMap = device.CreateRenderTarget(RHI::Format::D32Float, {ForestShadowSlices * resolution, resolution}, true);
        if (!forestShadowMap) {
            return std::unexpected(forestShadowMap.error());
        }
        renderer->m_forestShadowMap = std::move(*forestShadowMap);
        return renderer;
    }

    void TreeRenderer::BeginFrame(std::uint32_t frameIndex) {
        m_vegetation->BeginFrame(frameIndex);
        m_component = nullptr;
    }

    void TreeRenderer::SetPlanet(Entity entity, const Terrain& terrain, const PlanetComponent& planet,
                                 const VegetationComponent& vegetation, const VegetationSet& biomes, const Math::Quaternionf& rotation,
                                 std::span<const PlanetRenderer::Plain> plains) {
        m_component = &vegetation;
        m_vegetation->SetPlanet(entity, terrain, planet, vegetation, biomes, rotation, plains, GetVegetationDistanceScale(m_distance));
    }

    // Les modèles de chaque espèce des biomes de la planète.
    void TreeRenderer::PrepareModels(const std::filesystem::path& assetsDirectory) {
        m_speciesModels.clear();
        if (!m_component || assetsDirectory.empty()) {
            return;
        }
        for (const VegetationSet::Species& species : m_library.Get(assetsDirectory, *m_component).species) {
            VegetationRenderer::Models models;
            models.near = m_models.Find(assetsDirectory, species.models.model);
            models.middle = m_models.Find(assetsDirectory, species.models.lodModel);
            models.far = m_models.Find(assetsDirectory, species.models.farModel);
            // Modèles animés (os) : pas lus par vertexTree.
            for (const GpuModel* model : {models.near, models.middle, models.far}) {
                if (model && model->IsAnimated()) {
                    models = {};
                }
            }
            // Imposteur, tiré du modèle détaillé : capturé à sa première demande. Une plante n'en a pas (computeCull
            // ne la garde pas au loin).
            models.impostor = models.near && !species.plant ? m_impostors->Find(*models.near) : 0u;
            models.litter = species.litter.empty() ? nullptr : m_models.Find(assetsDirectory, species.litter);
            m_speciesModels.push_back(models);
        }
    }

    // Ombres des forêts au loin : du dernier dixième de la dernière cascade proche (où elle s'efface) à la portée.
    void TreeRenderer::PrepareForestShadows(const Camera& camera, const Math::Vector3f& toSun) {
        m_forestShadows = false;
        if (!m_component || m_speciesModels.empty()) {
            return;
        }
        m_forestStart = 0.9f * ShadowCascadeEnds[ShadowCascadeCount - 1];
        m_forestEnd = GetRange(*m_component);
        if (m_forestEnd <= m_forestStart) {
            return;
        }
        // Deux cartes centrées sur la caméra, choisies par la distance (comme le relief) : elles ne dépendent pas du
        // regard, l'ombre d'un endroit ne change plus en tournant la tête. Une seule jusqu'à 5 km donnait des texels de
        // 3 m, où l'ombre d'un conifère se perdait ; la première, 1 km, en a de 0,5 m.
        m_forestSplit = std::min(ForestShadowSplit, m_forestEnd);
        const std::uint32_t resolution = m_forestShadowMap->GetExtent().height;
        const std::array<float, ForestShadowSlices> radii{m_forestSplit, m_forestEnd};
        for (std::size_t s = 0; s < ForestShadowSlices; ++s) {
            m_forestCascades[s] = ComputeShadowAround(camera, toSun, radii[s], resolution, ForestShadowCasterDistance);
        }
        m_forestShadows = true;
    }

    void TreeRenderer::EndFrame(const Camera& camera, float aspect, const std::filesystem::path& assetsDirectory, std::uint32_t frameIndex,
                                const std::array<ShadowCascade, ShadowCascadeCount>& cascades, const ShadowReceivers& receivers,
                                std::uint32_t neutralDraw) {
        PrepareModels(assetsDirectory);
        m_impostors->EndFrame(frameIndex);
        PrepareForestShadows(camera, receivers.GetToSun());
        const float tanY = std::tan(0.5f * camera.verticalFov);
        m_vegetation->EndFrame(frameIndex, {camera.GetForward(), camera.GetRight(), camera.GetUp(), tanY * aspect, tanY}, cascades,
                               receivers, m_speciesModels);
        static const VegetationComponent NoPlanet;
        const VegetationComponent& leaves = m_component ? *m_component : NoPlanet;
        m_leafLighting = {std::clamp(leaves.leafWrap, 0.0f, 1.0f), std::clamp(leaves.leafTransmission, 0.0f, 1.0f)};
        m_neutralDraw = neutralDraw;
    }

    void TreeRenderer::DrawModel(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex,
                                 const RHI::Pipeline& pipeline, const VegetationRenderer::Draw& draw, std::uint32_t cascade) const {
        const GpuModel& model = *draw.model;
        if (model.resources.page != state.page) {
            state.page = model.resources.page;
            const GeometryPage& page = m_models.GetPage(model.resources.page);
            const std::array<const RHI::Buffer*, 1> vertexBuffers{page.vertices.get()};
            commands.BindVertexBuffers(0, vertexBuffers);
            commands.BindIndexBuffer(*page.indices);
        }
        state.Bind(commands, pipeline, frameGroup, m_models.GetSceneGroup());
        state.BindGround(commands, m_models.GetWhiteGroup());
        const MeshDrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, cascade, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f,
                                    model.materials[model.primitives[draw.primitive].material].index, m_neutralDraw, {}};
        commands.PushConstants(&params, sizeof(params));
        commands.DrawIndexedIndirect(m_vegetation->GetCommands(frameIndex), draw.command * sizeof(RHI::DrawIndexedCommand), 1);
    }

    void TreeRenderer::DrawImpostors(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup,
                                     std::uint32_t frameIndex, const RHI::Pipeline& pipeline, const VegetationRenderer::Draw& draw,
                                     std::uint32_t cascade, const std::array<float, 2>& fade) const {
        state.Bind(commands, pipeline, frameGroup, m_models.GetSceneGroup());
        state.BindGround(commands, m_models.GetWhiteGroup());
        state.page = MeshBindState::NoPage; // indices du carré liés à la place de ceux d'une page
        commands.BindIndexBuffer(*m_impostorIndices);
        // color : sphère du modèle ; emissive : bande de fondu (ImpostorFade) ; material : atlas de couleur.
        const MeshDrawParams params{BoundingSphere(*draw.model), {fade[0], fade[1], 0.0f, 0.0f}, cascade, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f,
                                    draw.impostor, m_neutralDraw, {}};
        commands.PushConstants(&params, sizeof(params));
        commands.DrawIndexedIndirect(m_vegetation->GetCommands(frameIndex), draw.command * sizeof(RHI::DrawIndexedCommand), 1);
    }

    // Les arbres d'une liste : un appel indirect par primitive de son modèle, le nombre d'arbres écrit par le GPU.
    void TreeRenderer::DrawList(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex,
                                VegetationRenderer::List list, std::uint32_t cascade, bool depthOnly) const {
        const MeshPipelines& trees = m_pipelines.models;
        for (const VegetationRenderer::Draw& draw : m_vegetation->GetDraws(list)) {
            if (draw.impostor != 0) {
                // Pas de pré-passe : deux triangles par arbre, peu de pixels recouverts.
                if (!depthOnly) {
                    DrawImpostors(commands, state, frameGroup, frameIndex, *m_pipelines.impostor, draw, cascade,
                                  list == VegetationRenderer::Far ? m_vegetation->GetImpostorFade() : std::array{0.0f, 0.0f});
                }
                continue;
            }
            const GpuMaterial& material = draw.model->materials[draw.model->primitives[draw.primitive].material];
            if (depthOnly && material.alphaCutoff <= 0.0f) {
                continue; // pré-passe : le seuil d'alpha seul (l'écorce, opaque, ne jette rien)
            }
            const RHI::Pipeline& pipeline = list >= VegetationRenderer::Shadow ? trees.GetShadow(material)
                                          : depthOnly ? *(material.doubleSided ? trees.depthMaskedDoubleSided : trees.depthMasked)
                                                      : trees.GetOpaque(material);
            DrawModel(commands, state, frameGroup, frameIndex, pipeline, draw, cascade);
        }
    }

    void TreeRenderer::Draw(RHI::CommandList& commands, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex) const {
        MeshBindState state;
        constexpr std::array lists{VegetationRenderer::Near, VegetationRenderer::Middle, VegetationRenderer::Far};
        // Profondeur du feuillage d'abord (voir vertexTreeDepth), puis l'éclairage, qui ne garde que la feuille visible.
        for (const VegetationRenderer::List list : lists) {
            DrawList(commands, state, frameGroup, frameIndex, list, 0, true);
        }
        for (const VegetationRenderer::List list : lists) {
            DrawList(commands, state, frameGroup, frameIndex, list, 0);
        }
    }

    void TreeRenderer::DrawShadows(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex,
                                   std::uint32_t cascade) const {
        DrawList(commands, state, frameGroup, frameIndex, static_cast<VegetationRenderer::List>(VegetationRenderer::Shadow + cascade), cascade);
    }

    // Les arbres au-delà des cascades proches, en imposteurs vus du soleil : ceux du champ (listes Middle et Far) et
    // ceux hors du champ dont l'ombre y tombe (liste ForestShadow) ; sans eux, l'ombre apparaissait en tournant.
    void TreeRenderer::DrawForestShadows(RHI::CommandList& commands, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex) const {
        commands.BeginRenderPass({.clearColor = {}, .depth = m_forestShadowMap.get(), .clearDepth = 1.0f, .color = false});
        const std::uint32_t size = m_forestShadowMap->GetExtent().height;
        MeshBindState state;
        // Les arbres de toute la portée dans chaque tranche (la carte écarte ceux hors de sa sphère).
        const std::uint32_t slices = m_forestSplit < m_forestEnd ? ForestShadowSlices : 1;
        for (std::uint32_t slice = 0; slice < slices; ++slice) {
            commands.SetViewport({static_cast<float>(slice * size), 0.0f, static_cast<float>(size), static_cast<float>(size)});
            commands.SetScissor({static_cast<std::int32_t>(slice * size), 0, size, size});
            const std::uint32_t cascade = ForestCascade + slice;
            for (const VegetationRenderer::List list :
                 {VegetationRenderer::Middle, VegetationRenderer::Far, VegetationRenderer::ForestShadow}) {
                if (list == VegetationRenderer::Middle && slice != 0) {
                    continue; // à moins de 300 m : jamais lus dans la seconde carte, et coûteux (vrais modèles)
                }
                for (const VegetationRenderer::Draw& draw : m_vegetation->GetDraws(list)) {
                    if (draw.impostor != 0) {
                        DrawImpostors(commands, state, frameGroup, frameIndex, *m_pipelines.impostorShadow, draw, cascade, {});
                        continue;
                    }
                    const GpuMaterial& material = draw.model->materials[draw.model->primitives[draw.primitive].material];
                    DrawModel(commands, state, frameGroup, frameIndex, m_pipelines.models.GetShadow(material), draw, cascade);
                }
            }
        }
        commands.EndRenderPass();
    }

    // Les Grid² vues du modèle détaillé, en une passe : un appel indirect par primitive, une instance par vue
    // (vertexImpostorBake la place dans sa case). Puis les niveaux de mip, qui finissent lus par les shaders.
    void TreeRenderer::BakeImpostor(RHI::CommandList& commands, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex) {
        const std::optional<TreeImpostors::Capture> capture = m_impostors->GetCapture(frameIndex);
        if (!capture) {
            return;
        }
        const GpuModel& model = *capture->model;
        const std::array<RHI::TextureUse, 3> targets{RHI::TextureUse{capture->color, RHI::TextureAccess::ColorTarget, true},
                                                     RHI::TextureUse{capture->normal, RHI::TextureAccess::ColorTarget, true},
                                                     RHI::TextureUse{capture->depth, RHI::TextureAccess::DepthTarget, true}};
        commands.UseTextures(targets);
        commands.BeginRenderPass({.clearColor = {0.0f, 0.0f, 0.0f, 0.0f}, .depth = capture->depth, .clearDepth = 0.0f,
                                  .colorTarget = capture->color, .extraColorTargets = {capture->normal}});
        constexpr auto size = static_cast<float>(TreeImpostors::Size);
        commands.SetViewport({0.0f, 0.0f, size, size});
        commands.SetScissor({0, 0, TreeImpostors::Size, TreeImpostors::Size});
        MeshBindState state;
        state.Bind(commands, *m_pipelines.impostorBake, frameGroup, m_models.GetSceneGroup());
        state.BindGround(commands, m_models.GetWhiteGroup());
        const GeometryPage& page = m_models.GetPage(model.resources.page);
        const std::array<const RHI::Buffer*, 1> vertexBuffers{page.vertices.get()};
        commands.BindVertexBuffers(0, vertexBuffers);
        commands.BindIndexBuffer(*page.indices);
        const Math::LinearColor sphere = BoundingSphere(model);
        for (std::uint32_t p = 0; p < capture->primitiveCount; ++p) {
            const GpuMaterial& material = model.materials[model.primitives[p].material];
            const MeshDrawParams params{sphere, {0.0f, 0.0f, 0.0f, 0.0f}, 0u, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f, material.index, 0u, {}};
            commands.PushConstants(&params, sizeof(params));
            commands.DrawIndexedIndirect(*capture->commands, p * sizeof(RHI::DrawIndexedCommand), 1);
        }
        commands.EndRenderPass();
        commands.GenerateMipmaps(*capture->color);
        commands.GenerateMipmaps(*capture->normal);
        m_impostors->Captured();
    }
}
