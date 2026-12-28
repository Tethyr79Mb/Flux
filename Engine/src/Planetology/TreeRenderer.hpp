#pragma once

#include "Flux/Graphics/ShadowCascades.hpp"
#include "Flux/Planetology/VegetationDistance.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Planetology/VegetationLibrary.hpp"
#include "Planetology/VegetationRenderer.hpp"
#include "Renderer/MeshPipelines.hpp"
#include "Renderer/TreeImpostors.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Flux {
    struct Camera;
}

namespace Flux::Planetology {
    // Le dessin des arbres d'une planète de l'image, la première qui en a : les biomes et les modèles de ses espèces, leurs
    // imposteurs (TreeImpostors) et la carte des ombres des forêts au loin. Semer et trier les arbres revient à
    // VegetationRenderer. Shaders : Tree.slang et TreeImpostor.slang, morceaux de Mesh.slang ; MeshRenderer crée donc
    // les pipelines (SetPipelines) et prête le groupe 1 des données de l'image (frameGroup).
    // Chaque image : BeginFrame, SetPlanet pour la planète retenue, EndFrame, puis Sow et Cull hors des passes, et les
    // dessins.
    class TreeRenderer {
        public:
        // Ombres des forêts : deux tranches côte à côte dans leur carte, après les cascades proches et celles du relief
        // dans FrameData::cascades.
        static constexpr std::uint32_t ForestShadowSlices = 2;
        static constexpr std::uint32_t ForestCascade = ShadowCascadeCount + TerrainShadowCascadeCount;

        struct Pipelines
        {
            MeshPipelines models;                         // vertexTree : les vrais modèles et leurs ombres
            std::unique_ptr<RHI::Pipeline> impostorBake;  // capture (vertexImpostorBake)
            std::unique_ptr<RHI::Pipeline> impostor;      // dessin au loin (vertexImpostor)
            std::unique_ptr<RHI::Pipeline> impostorShadow; // ombre des forêts (vertexImpostorShadow)
        };

        // `models` doit vivre plus longtemps.
        static std::expected<std::unique_ptr<TreeRenderer>, std::string> Create(RHI::Device& device, ModelCache& models);
        void SetPipelines(Pipelines pipelines) { m_pipelines = std::move(pipelines); }

        // Distance d'affichage choisie par le joueur.
        void SetDistance(VegetationDistance distance) { m_distance = distance; }
        VegetationDistance GetDistance() const { return m_distance; }
        // Portée des arbres d'une planète (m) : son réglage artistique, multiplié par la distance du joueur.
        float GetRange(const VegetationComponent& vegetation) const { return vegetation.range * GetVegetationDistanceScale(m_distance); }
        const VegetationSet& GetBiomes(const std::filesystem::path& assetsDirectory, const VegetationComponent& vegetation) {
            return m_library.Get(assetsDirectory, vegetation);
        }

        void BeginFrame(std::uint32_t frameIndex);
        // Voir VegetationRenderer::SetOcclusion.
        void SetOcclusion(const OcclusionCulling::SourcePyramid& pyramid, const Math::Matrix4f& previousViewProjection,
                          const Math::Vector3f& cameraDelta) {
            m_vegetation->SetOcclusion(pyramid, previousViewProjection, cameraDelta);
        }
        // La planète à arbres de l'image est choisie : une seule, les suivantes n'en ont pas.
        bool HasPlanet() const { return m_component != nullptr; }
        // Voir VegetationRenderer::SetPlanet. `vegetation` doit vivre jusqu'à EndFrame.
        void SetPlanet(Entity entity, const Terrain& terrain, const PlanetComponent& planet, const VegetationComponent& vegetation,
                       const VegetationSet& biomes, const Math::Quaternionf& rotation, std::span<const PlanetRenderer::Plain> plains);
        // neutralDraw : indice, dans les données de dessin de l'image, d'une entité neutre lue par tous les arbres.
        void EndFrame(const Camera& camera, float aspect, const std::filesystem::path& assetsDirectory, std::uint32_t frameIndex,
                      const std::array<ShadowCascade, ShadowCascadeCount>& cascades, const ShadowReceivers& receivers,
                      std::uint32_t neutralDraw);
        // Éclairage du feuillage (ShadeFoliage), du composant : enveloppement, transmission.
        std::array<float, 2> GetLeafLighting() const { return m_leafLighting; }

        // Semis puis tri, hors d'une passe et avant les dessins ; séparés pour que le panneau Moteur mesure chacun.
        void Sow(RHI::CommandList& commands, std::uint32_t frameIndex) { m_vegetation->Sow(commands, frameIndex); }
        void Cull(RHI::CommandList& commands, std::uint32_t frameIndex) { m_vegetation->Cull(commands, frameIndex); }
        const VegetationRenderer& GetVegetation() const { return *m_vegetation; }

        // Capture d'un imposteur, hors d'une passe ; rien à faire à cette image si ImpostorPending est faux.
        bool ImpostorPending(std::uint32_t frameIndex) const { return m_impostors->GetCapture(frameIndex).has_value(); }
        void BakeImpostor(RHI::CommandList& commands, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex);
        // Dans la passe « G-buffer ».
        void Draw(RHI::CommandList& commands, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex) const;
        // Dans la passe de la carte d'ombres, à la suite des modèles et du sol de cette cascade proche.
        void DrawShadows(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex,
                         std::uint32_t cascade) const;

        // Ombres des forêts au loin, dans leur propre passe ; rien à faire à cette image si ForestShadowsPending est faux.
        bool ForestShadowsPending() const { return m_forestShadows; }
        void DrawForestShadows(RHI::CommandList& commands, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex) const;
        const RHI::Texture& GetForestShadowMap() const { return *m_forestShadowMap; }
        const std::array<ShadowCascade, ForestShadowSlices>& GetForestCascades() const { return m_forestCascades; }
        // FrameData::forestCascade.
        std::array<float, 4> GetForestRanges() const { return {m_forestStart, m_forestSplit, m_forestEnd, m_forestShadows ? 1.0f : 0.0f}; }

        private:
        explicit TreeRenderer(ModelCache& models) : m_models(models) {}
        void PrepareModels(const std::filesystem::path& assetsDirectory);
        void PrepareForestShadows(const Camera& camera, const Math::Vector3f& toSun);
        void DrawList(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex,
                      VegetationRenderer::List list, std::uint32_t cascade, bool depthOnly = false) const;
        // Un appel indirect de la liste : une primitive d'un vrai modèle, ou les carrés d'un imposteur.
        void DrawModel(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex,
                       const RHI::Pipeline& pipeline, const VegetationRenderer::Draw& draw, std::uint32_t cascade) const;
        void DrawImpostors(RHI::CommandList& commands, MeshBindState& state, const RHI::BindGroup& frameGroup, std::uint32_t frameIndex,
                           const RHI::Pipeline& pipeline, const VegetationRenderer::Draw& draw, std::uint32_t cascade,
                           const std::array<float, 2>& fade) const;

        ModelCache& m_models;
        std::unique_ptr<VegetationRenderer> m_vegetation;
        std::unique_ptr<TreeImpostors> m_impostors;
        std::unique_ptr<RHI::Buffer> m_impostorIndices; // un carré : 0 1 2 2 1 3
        Pipelines m_pipelines;
        VegetationLibrary m_library; // biomes des planètes
        std::vector<VegetationRenderer::Models> m_speciesModels; // de chaque espèce, à cette image
        const VegetationComponent* m_component = nullptr;        // de la planète à arbres de l'image
        VegetationDistance m_distance = DefaultVegetationDistance;
        std::array<float, 2> m_leafLighting{};
        std::uint32_t m_neutralDraw = 0;
        // Forêts au loin : deux tranches, refaites à chaque image (les arbres retenus sont ceux du champ de cette image).
        // Une seule carte pour les deux images en vol, comme les autres ombres.
        std::unique_ptr<RHI::Texture> m_forestShadowMap;
        std::array<ShadowCascade, ForestShadowSlices> m_forestCascades{}; // côte à côte dans la carte
        float m_forestStart = 0.0f; // tranches couvertes, mètres devant la caméra
        float m_forestSplit = 0.0f;
        float m_forestEnd = 0.0f;
        bool m_forestShadows = false; // des arbres à cette image : la carte est dessinée et lue
    };
}
