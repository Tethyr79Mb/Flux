#pragma once

#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Flux::Planetology {
    class PlanetTileCompute;
}

namespace Flux {
    // Sol des planètes proche dans les rayons des reflets (RHI::Device::HasRayTracing) : une structure basse par tuile
    // dessinée à moins de MeshRenderer::RayGroundRange. Les sommets des tuiles sont compacts (16 bits dans leur boîte,
    // TileVertex.slang) : computeRayGround (shaders/RayGround.slang) en recopie les positions en float, avec ce que le
    // point touché demande pour être éclairé (normale, zones du relief, sol), dans une case de ce buffer ; la
    // structure se construit ensuite sur cette copie (RayTracingScene, avec celles des modèles). Une case sert tant que
    // sa tuile est dessinée et n'a pas été recalculée (PlanetTileCompute::GetGeneration) ; la plus ancienne est reprise.
    // Coût : la copie et la construction d'au plus MaxNewPerFrame tuiles par image (quelques milliers de triangles
    // chacune), environ 0,2 Mo de mémoire vidéo par case.
    class RayGround {
        public:
        // Cases au plus : toutes les tuiles proches d'une planète, glissement et quarts compris.
        static constexpr std::uint32_t MaxEntries = 768;
        // Tuiles nouvelles par image au plus (copie et construction), les plus proches d'abord : un vol rapide en amène
        // quelques-unes par image. 24 faisait des pics de 10 ms sur la RX 7700 XT (journal de Bruno, 2026-12-30) ; les
        // autres attendent, et un reflet montre le ciel à leur place pendant quelques images.
        static constexpr std::uint32_t MaxNewPerFrame = 6;
        // Mots par sommet copié, comme RayGroundVertex dans shaders/RayGround.slang : position (3), normale, zones, sol.
        static constexpr std::uint32_t VertexWords = 6;
        static constexpr std::uint32_t NoEntry = ~0u;

        static std::expected<std::unique_ptr<RayGround>, std::string> Create(RHI::Device& device);

        // Début de la préparation d'une image.
        void Begin(std::uint64_t frame);
        // La structure de la tuile en case `tile` de `tiles`, indices `firstIndex` à `firstIndex + indexCount` du buffer
        // commun `indices` (PlanetRenderer::GetIndices) : sa case, ou NoEntry si aucune n'est libre ou si l'image en a déjà
        // pris MaxNewPerFrame. Une case nouvelle est copiée par Copy à cette image.
        std::uint32_t Request(const Planetology::PlanetTileCompute& tiles, const RHI::Buffer& indices, std::uint32_t tile,
                              std::uint32_t firstIndex, std::uint32_t indexCount);
        // Structure de la case et son état (RayTracingScene::AddStructure).
        RHI::AccelerationStructure& GetStructure(std::uint32_t entry) { return *m_entries[entry].structure; }
        bool& GetBuilt(std::uint32_t entry) { return m_entries[entry].built; }
        // Copie les sommets des cases pas encore construites, hors d'une passe, après le calcul des tuiles de l'image et
        // avant RayTracingScene::BuildBottomLevels.
        void Copy(RHI::CommandList& commands, const Planetology::PlanetTileCompute& tiles);
        // Adresse des sommets copiés (VertexWords mots chacun, TileVertexCount par case), lus au point touché.
        std::uint64_t GetVertexAddress() const { return m_vertices->GetDeviceAddress(); }

        private:
        explicit RayGround(RHI::Device& device) : m_device(device) {}

        struct Entry
        {
            std::uint64_t key = ~0ull; // case de la tuile, sa génération et ses indices (Key)
            std::unique_ptr<RHI::AccelerationStructure> structure;
            std::uint64_t lastUsed = 0;
            std::uint32_t tile = 0;
            bool built = false;
        };

        RHI::Device& m_device;
        std::unique_ptr<RHI::Pipeline> m_copy;
        std::unique_ptr<RHI::Buffer> m_vertices;
        std::array<Entry, MaxEntries> m_entries;
        std::unordered_map<std::uint64_t, std::uint32_t> m_byKey;
        std::vector<std::uint32_t> m_toCopy; // cases demandées à cette image et pas encore construites
        std::uint64_t m_frame = 0;
        std::uint32_t m_newThisFrame = 0;
        std::uint32_t m_nextVictim = 0; // où chercher la prochaine case à reprendre
    };
}
