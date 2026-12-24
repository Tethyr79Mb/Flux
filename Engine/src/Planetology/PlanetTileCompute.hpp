#pragma once

#include "Flux/Export.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Planetology/TileVertex.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace Flux {
    class JobSystem;
}

namespace Flux::Planetology {
    // Tuiles des planètes calculées par le GPU (shaders/PlanetTile.slang) : chaque image, les tuiles ajoutées par Add
    // sont calculées par Record, avant les passes de dessin, dans leur case des pages de sommets. Leur sphère
    // englobante et leur point le plus bas reviennent au CPU quand le GPU a fini l'image (GetStats).
    // Les sommets de toutes les tuiles sont rangés dans quelques grands buffers (pages de TilesPerPage cases) : une
    // page se dessine en un seul appel indirect (une commande par tuile, MeshRenderer), au lieu d'un appel et de
    // buffers par tuile.
    // Exporté pour les tests (Tests/src/PlanetGpuTests.cpp).
    class FLUX_API PlanetTileCompute {
        public:
        // Tuiles calculées par image au plus : quelques dizaines de microsecondes de GPU en tout.
        static constexpr std::uint32_t MaxTilesPerFrame = 64;
        // Cases par page : 10 Mo de sommets compacts (PackedTileVertex) par page.
        static constexpr std::uint32_t TilesPerPage = 256;
        // Pages au plus (8 192 tuiles, 320 Mo) : bien au-delà de ce que gardent quelques planètes.
        static constexpr std::uint32_t MaxPages = 32;

        // memory : Readback pour relire les sommets sur le CPU (tests).
        static std::expected<std::unique_ptr<PlanetTileCompute>, std::string> Create(RHI::Device& device,
                                                                                   RHI::MemoryType memory = RHI::MemoryType::GpuOnly);
        ~PlanetTileCompute();
        PlanetTileCompute(const PlanetTileCompute&) = delete;
        PlanetTileCompute& operator=(const PlanetTileCompute&) = delete;

        // Une case libre de plus (ajoute une page si besoin) ; les cases ne sont jamais rendues, l'appelant les réutilise.
        std::expected<std::uint32_t, std::string> CreateTile();
        // Cases créées jusqu'ici (au plus MaxPages * TilesPerPage).
        std::uint32_t GetTileCount() const { return m_tileCount; }
        static std::uint32_t GetPage(std::uint32_t tile) { return tile / TilesPerPage; }
        // Premier sommet de la case dans sa page (vertexOffset d'un dessin).
        static std::uint32_t GetFirstVertex(std::uint32_t tile) { return (tile % TilesPerPage) * TileVertexCount; }
        std::uint32_t GetPageCount() const { return static_cast<std::uint32_t>(m_pages.size()); }
        // Sommets compacts de la page (PackedTileVertex), écrits par le GPU et lus comme sommets.
        const RHI::Buffer& GetVertices(std::uint32_t page) const { return *m_pages[page].vertices; }
        // Boîte de quantification de chaque case (TileBox, MaxPages * TilesPerPage), écrite avec ses sommets.
        const RHI::Buffer& GetBoxes() const { return *m_boxes; }
        // Nombre de fois que la case a été recalculée (Add) : une copie de ses sommets faite avant ne vaut plus.
        std::uint32_t GetGeneration(std::uint32_t tile) const { return m_generations[tile]; }
        // Boîte de chaque paquet des tuiles de la page (Meshlet), pour les mesh shaders du sol.
        const RHI::Buffer& GetMeshlets(std::uint32_t page) const { return *m_pages[page].meshlets; }
        // Boîte englobante d'un paquet de TileMeshletQuads x TileMeshletQuads mailles d'une tuile (TileMeshletCount par
        // tuile, rangés ligne par ligne), relative au même centre que ses sommets : les deux formes du glissement et
        // ses jupes comprises.
        struct Meshlet
        {
            std::array<float, 4> low;  // xyz ; w : inutilisé
            std::array<float, 4> high;
        };
        // Relit les sommets d'une case (mémoire Readback, le GPU passé), décodés : TileVertexCount de chaque.
        void ReadTile(std::uint32_t tile, ModelVertex* vertices, MorphVertex* morph) const;
        TileBox ReadBox(std::uint32_t tile) const;
        // De même, ses TileMeshletCount paquets.
        void ReadMeshlets(std::uint32_t tile, Meshlet* meshlets) const;

        struct Stats
        {
            float lowest; // plus petite distance d'un sommet au centre de la planète (forme de la parente comprise)
            float radius; // sphère englobante autour de TileMesh::center, jupes et glissement compris
            float highest; // plus grande distance d'un sommet au centre de la planète (sans les jupes)
            float lake;    // plus haute surface d'un lac au-dessus d'un sommet (m, 0 : aucun lac)
            float error;   // plus grand écart d'un sommet à la forme de la parente (m, sans les jupes ; 0 au niveau 0)
            float unused[3];
        };
        // Tuiles calculées la dernière fois que l'image `frameIndex` a servi, dans l'ordre des Add ; à lire une fois
        // le GPU passé (après Device::BeginFrame revenu sur cette image, ou Device::Submit).
        std::span<const Stats> GetStats(std::uint32_t frameIndex);
        // L'image a déjà MaxTilesPerFrame tuiles : à demander avant de prendre une case pour Add.
        bool IsFrameFull(std::uint32_t frameIndex) const { return m_frames[frameIndex].tiles.size() >= MaxTilesPerFrame; }
        // false si l'image a déjà MaxTilesPerFrame tuiles. La case ne doit plus être lue par le GPU (images en vol).
        // `terrain` doit vivre jusqu'à WriteInputs (ou Record).
        bool Add(std::uint32_t frameIndex, const Terrain& terrain, TileKey key, std::uint32_t tile);
        // Données des tuiles ajoutées (érosion, rivières, lacs lus sur le CPU : jusqu'à quelques dixièmes de ms par
        // tuile) écrites pour le GPU, réparties sur les fils de `jobs` (nullptr : sur ce fil).
        void WriteInputs(std::uint32_t frameIndex, JobSystem* jobs);
        // Calcule les tuiles ajoutées pour cette image, hors d'une passe ; lisibles par les commandes suivantes.
        void Record(RHI::CommandList& commands, std::uint32_t frameIndex);

        private:
        PlanetTileCompute(RHI::Device& device, RHI::MemoryType memory) : m_device(device), m_memory(memory) {}

        struct Page
        {
            std::unique_ptr<RHI::Buffer> vertices;
            std::unique_ptr<RHI::Buffer> meshlets;
            std::unique_ptr<RHI::BindGroup> group; // sommets, boîtes (m_boxes) et paquets, écrits par le compute shader
        };
        struct Frame
        {
            std::unique_ptr<RHI::Buffer> inputs; // TileGpuInputs, écrit par le CPU
            std::unique_ptr<RHI::Buffer> stats;  // Stats, relu par le CPU
            std::unique_ptr<RHI::BindGroup> group;
            std::vector<std::uint32_t> tiles; // cases ajoutées, pas encore calculées
            struct Job
            {
                const Terrain* terrain;
                TileKey key;
            };
            std::vector<Job> jobs; // tuiles ajoutées dont les données ne sont pas encore écrites (WriteInputs)
            std::uint32_t computed = 0;       // calculées la dernière fois
            std::vector<Stats> readStats;
        };

        RHI::Device& m_device;
        RHI::MemoryType m_memory;
        std::unique_ptr<RHI::BindGroupLayout> m_frameLayout;
        std::unique_ptr<RHI::BindGroupLayout> m_pageLayout;
        std::unique_ptr<RHI::Pipeline> m_pipeline;
        std::array<Frame, RHI::FramesInFlight> m_frames;
        std::vector<Page> m_pages;
        std::unique_ptr<RHI::Buffer> m_boxes;
        std::uint32_t m_tileCount = 0; // cases créées
        std::vector<std::uint32_t> m_generations; // par case (GetGeneration)
    };
}
