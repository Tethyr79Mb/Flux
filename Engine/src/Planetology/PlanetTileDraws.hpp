#pragma once

#include "Flux/Graphics/ShadowCascades.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Flux {
    struct VegetationComponent;
}

namespace Flux::Planetology {
    class PlanetRenderer;

    // Ce qu'il faut dessiner des tuiles des planètes à cette image : le sol, l'eau, leurs ombres et l'herbe, rangés en
    // appels indirects, un par page de tuiles (PlanetTileCompute) et par passe. Le dessin lui-même, avec les pipelines et
    // les données communes de l'image, reste dans MeshRenderer (DrawTiles, DrawGrass).
    // Chaque image : Clear, SetGrass, Add pour chaque tuile retenue par PlanetRenderer, puis Build.
    class PlanetTileDraws {
        public:
        // Une tuile de planète à dessiner (toutes sont dans le champ de la caméra : PlanetRenderer::Collect).
        struct Tile
        {
            std::uint32_t tile;    // case dans les pages de sommets
            std::uint32_t data;    // sa donnée de dessin, de MeshRenderer
            Math::Vector3f center; // de sa sphère englobante, relatif à la caméra
            float radius;
            float edge;            // côté de la tuile (PlanetRenderer::Tile::edge)
            float distance;        // au bord de sa sphère : ordre de près à loin
            bool ocean;            // l'eau la recouvre en partie, et touche le champ de la caméra
            std::uint32_t firstIndex; // toute la tuile ou un quart (PlanetRenderer::Tile)
            std::uint32_t indexCount;
            bool shadowOnly;          // hors du champ, seulement pour son ombre (PlanetRenderer::Tile::shadowOnly)
            bool grass = false;       // de l'herbe y pousse (proche ; entière, ou un quart avec les mesh shaders)
        };
        // Appel indirect : `count` commandes de GetCommands à partir de `first`, toutes de la même page.
        struct Batch
        {
            std::uint32_t page;
            std::uint32_t first;
            std::uint32_t count;
        };
        // Passes des tuiles : le sol, l'eau, une par cascade d'ombres, puis une par cascade du relief au loin.
        static constexpr std::size_t GroundPass = 0;
        static constexpr std::size_t OceanPass = 1;
        static constexpr std::size_t FirstTerrainShadowPass = 2 + ShadowCascadeCount;
        static constexpr std::size_t TilePassCount = FirstTerrainShadowPass + TerrainShadowCascadeCount;
        // Jupes seules des tuiles de mer, avant OceanPass quand la caméra est hors de l'eau.
        static constexpr std::size_t OceanSkirtPass = TilePassCount;
        // Réglages de l'herbe de la planète à arbres de l'image (VegetationComponent), densité 0 : aucune.
        struct Grass
        {
            float density = 0.0f; // brins par m²
            float height = 0.0f;
            float width = 0.0f;
            float range = 0.0f;
            float wind = 0.0f;
            float flowers = 0.0f; // part des brins fleuris (VegetationComponent::grassFlowers)
        };
        // Plus grande tuile qui porte de l'herbe : 10 m entre sommets au plus. Les tuiles de 80 m au plus d'avant
        // s'arrêtaient vers 50 m de la caméra, bien avant la portée de 150 m ; une tuile grossière à portée pendant le
        // chargement reste bornée (GrassMaxPatchArea et GrassMaxPatchBlades dans GrassMesh.slang, clusters ici).
        static constexpr float GrassMaxTileEdge = 320.0f;

        struct Options
        {
            // La tuile (sa sphère) porte une ombre dans la carte de la passe, redessinée à cette image.
            std::function<bool(const Math::Vector3f& center, float radius, std::size_t pass)> castsShadow;
            // Écart visé entre deux sommets (m) dans la carte de chaque passe d'ombres ; 0 : tous les sommets.
            std::array<float, TilePassCount - 2> shadowSpacing{};
            bool groundMesh = false; // sol en mesh shaders : ils lisent les pages (GetPageGroup)
            bool grassMesh = false;  // herbe en mesh shaders
            // Où les mesh shaders du sol lisent les commandes, relié quand leur buffer change.
            RHI::BindGroup* frameGroup = nullptr;
            std::uint32_t commandSlot = 0;
        };
        // Dessinés dans une carte d'ombre à cette image (0 : gardée).
        struct ShadowCount
        {
            std::uint32_t tiles = 0;
            std::uint32_t triangles = 0;
        };

        static std::expected<std::unique_ptr<PlanetTileDraws>, std::string> Create(RHI::Device& device);

        // Sans mesh shaders, moins dense et moins loin (environ 10 fois moins de brins).
        static Grass MakeGrass(const VegetationComponent& vegetation, bool mesh);

        void Clear();
        void Add(const Tile& tile) { m_tiles.push_back(tile); }
        void SetGrass(const Grass& grass) { m_grass = grass; }
        // false si un buffer ou un groupe ne peut être créé. firstData : décalage de Tile::data dans les données du GPU.
        bool Build(std::uint32_t frameIndex, const PlanetRenderer& planets, std::uint32_t firstData, const Options& options);

        const std::vector<Tile>& GetTiles() const { return m_tiles; }
        const Grass& GetGrass() const { return m_grass; }
        std::span<const Batch> GetPass(std::size_t pass) const { return m_passes[pass]; }
        std::span<const Batch> GetGrassBatches() const { return m_grassBatches; }
        std::uint32_t GetGrassTileCount() const;
        // Commandes (RHI::DrawIndexedCommand) des lots, après un Build qui en a.
        const RHI::Buffer& GetCommands(std::uint32_t frameIndex) const { return *m_buffers[frameIndex]; }
        const RHI::BindGroupLayout& GetPageLayout() const { return *m_pageLayout; }
        const RHI::BindGroup& GetPageGroup(std::uint32_t page) const { return *m_pageGroups[page]; }
        const RHI::Buffer& GetGrassIndices() const { return *m_grassIndices; }
        // `pass` : une passe d'ombres (2 et plus).
        const ShadowCount& GetShadowCount(std::size_t pass) const { return m_shadowCounts[pass - 2]; }

        private:
        explicit PlanetTileDraws(RHI::Device& device) : m_device(device) {}

        RHI::Device& m_device;
        // Sommets, boîtes et paquets d'une page de tuiles, lus par les mesh shaders du sol et par l'herbe : un groupe par
        // page, fait à sa première utilisation.
        std::unique_ptr<RHI::BindGroupLayout> m_pageLayout;
        std::vector<std::unique_ptr<RHI::BindGroup>> m_pageGroups;
        std::unique_ptr<RHI::Buffer> m_grassIndices; // d'un groupe de brins (chemin des sommets)
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_buffers; // m_commands
        Grass m_grass;
        // Réutilisés d'une image à l'autre.
        std::vector<Tile> m_tiles;
        std::vector<RHI::DrawIndexedCommand> m_commands;
        std::vector<Batch> m_batches;
        std::array<std::span<const Batch>, TilePassCount + 1> m_passes; // dans m_batches ; OceanSkirtPass en plus
        std::span<const Batch> m_grassBatches;                          // de même
        std::array<ShadowCount, TilePassCount - 2> m_shadowCounts{};
    };
}
