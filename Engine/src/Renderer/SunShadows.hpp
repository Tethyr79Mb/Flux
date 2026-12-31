#pragma once

#include "Flux/Graphics/ShadowCascades.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Math/WorldPosition.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>

namespace Flux {
    struct Camera;

    // Les cartes d'ombres du soleil : les cascades proches (objets, sol, arbres) et celles du relief au loin. Choisit à
    // chaque image ce que chacune couvre, lesquelles sont à redessiner, et qui y fait une ombre. Le dessin lui-même
    // reste dans MeshRenderer (DrawShadowCascade, DrawTerrainShadows) ; la lecture, au pixel, dans SunShadows.slang. Les
    // forêts au loin ont leur propre carte (Planetology::TreeRenderer).
    // Une cascade se désigne par sa place dans FrameData::cascades : les proches, puis celles du relief.
    class SunShadows {
        public:
        static constexpr std::size_t CascadeCount = ShadowCascadeCount + TerrainShadowCascadeCount;

        static std::expected<std::unique_ptr<SunShadows>, std::string> Create(RHI::Device& device);

        // Les deux cartes, liées une fois pour toutes : avec comparaison, et sans (profondeur des obstacles, pénombre).
        void BindMaps(RHI::BindGroup& group, std::uint32_t mapSlot, std::uint32_t terrainMapSlot, std::uint32_t depthSlot,
                      std::uint32_t terrainDepthSlot) const;
        const RHI::Sampler& GetCompareSampler() const { return *m_sampler; }
        // Lectures de la pénombre par pixel.
        std::uint32_t GetTaps() const { return m_taps; }

        // Début d'une image. frame : son numéro ; computedTiles : tuiles de planète demandées depuis le lancement, une
        // carte du relief n'est rafraîchie que s'il en est arrivé depuis son dessin.
        void Prepare(const Camera& camera, float aspect, const Math::Vector3f& toSun, std::uint32_t frame, std::uint64_t computedTiles);
        const std::array<ShadowCascade, ShadowCascadeCount>& GetCascades() const { return m_cascades; }
        const std::array<ShadowCascade, TerrainShadowCascadeCount>& GetTerrainCascades() const { return m_terrainCascades; }
        const ShadowReceivers& GetReceivers() const { return m_receivers; }

        // L'objet (sa sphère) fait une ombre visible dans cette cascade proche, ou dans l'une d'elles.
        bool CastsShadow(const Math::Vector3f& center, float radius, std::size_t cascade) const;
        bool CastsAnyShadow(const Math::Vector3f& center, float radius) const;
        // La tuile de planète (sa sphère) porte une ombre dans cette cascade, proche ou du relief, redessinée à cette image.
        bool TileCastsShadow(const Math::Vector3f& center, float radius, std::size_t cascade) const;
        // Écart visé entre deux sommets du sol dans la carte de cette cascade (m).
        float GetVertexSpacing(std::size_t cascade) const;
        // Le même pour le relief à cette distance de la caméra (m).
        float GetTerrainVertexSpacing(double distance) const;

        // Passe des cascades proches, puis chacune de celles à redessiner : pose le viewport, efface sa part de la carte.
        RHI::RenderPassDesc GetPassDesc() const;
        bool IsCascadeDrawn(std::size_t cascade) const { return m_draw[cascade]; }
        void BeginCascade(RHI::CommandList& commands, std::uint32_t cascade) const;
        const RHI::Texture& GetMap() const { return *m_map; }
        // De même pour le relief, dont la carte n'est redessinée que de temps en temps ; t : 0 ou 1.
        bool IsTerrainPending() const;
        RHI::RenderPassDesc GetTerrainPassDesc() const;
        bool IsTerrainCascadeDrawn(std::size_t t) const { return m_drawTerrain[t]; }
        void BeginTerrainCascade(RHI::CommandList& commands, std::uint32_t t) const;
        const RHI::Texture& GetTerrainMap() const { return *m_terrainMap; }

        private:
        SunShadows() = default;
        // Choisit les cascades à redessiner ; les autres gardent leur carte de l'image d'avant, recalée sur la caméra.
        void ChooseCascades(const Camera& camera, const Math::Vector3f& toSun, std::uint32_t frame);
        // Choisit les cascades du relief à redessiner (rarement : seulement le sol, gardé plusieurs images).
        void ChooseTerrainCascades(const Camera& camera, float aspect, const Math::Vector3f& toSun, std::uint32_t frame,
                                   std::uint64_t computedTiles);

        // Une seule carte pour les deux images en vol : la passe d'ombres d'une image attend (même file) que la
        // précédente ait fini de la lire.
        std::unique_ptr<RHI::Texture> m_map;
        std::unique_ptr<RHI::Sampler> m_sampler;
        std::unique_ptr<RHI::Sampler> m_depthSampler; // sans comparaison : profondeur des obstacles (pénombre)
        std::uint32_t m_taps = 16;
        std::array<ShadowCascade, ShadowCascadeCount> m_cascades{};
        ShadowReceivers m_receivers;
        // Les deux cascades lointaines sont refaites à tour de rôle, une image sur deux : celle qui attend garde sa
        // carte (passe à profondeur gardée), sa matrice suit la caméra (MoveShadowCascade). Telles que dessinées, avec
        // la caméra et le soleil d'alors.
        struct DrawnCascade
        {
            bool valid = false;
            ShadowCascade cascade;
            Math::WorldPosition eye;
            Math::Vector3f toSun;
            std::uint64_t computedTiles = 0; // celles de Prepare quand elle a été dessinée
        };
        std::array<DrawnCascade, ShadowCascadeCount> m_drawn{};
        std::array<bool, ShadowCascadeCount> m_draw{}; // dessinée à cette image
        bool m_keep = false;                           // au moins une gardée : la carte n'est pas effacée
        // Relief au loin : 2 cascades côte à côte, de m_terrainResolution texels de côté chacune. Gardées tant que la
        // caméra et le soleil n'ont presque pas bougé, et refaites à tour de rôle toutes les m_terrainRefreshFrames
        // images (tuiles arrivées entre-temps).
        std::unique_ptr<RHI::Texture> m_terrainMap;
        std::uint32_t m_terrainResolution = 0;
        std::uint32_t m_terrainRefreshFrames = 0;
        std::array<ShadowCascade, TerrainShadowCascadeCount> m_terrainCascades{};
        std::array<DrawnCascade, TerrainShadowCascadeCount> m_drawnTerrain{};
        std::array<bool, TerrainShadowCascadeCount> m_drawTerrain{};
        bool m_keepTerrain = false;
    };
}
