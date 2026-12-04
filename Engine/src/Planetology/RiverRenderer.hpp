#pragma once

#include "Flux/Planetology/ErosionMap.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"

#include <array>
#include <cstdint>
#include <memory>

namespace Flux::Planetology {
    // Eau des rivières : un ruban le long de leur tracé autour de la caméra (ErosionMap::BuildRiverRibbon), dessiné
    // par MeshRenderer avec l'eau des tuiles (vertexOcean, fragmentOcean) en un appel. Sommets au format des tuiles
    // (ModelVertex, MorphVertex : lake = l'eau au-dessus du sommet). Le ruban n'est refait que quand la caméra s'est
    // éloignée du point où il a été tiré : rien par image sinon.
    class RiverRenderer {
        public:
        // Portée du ruban autour de la caméra (m) : les lits ne sont creusés que sur les tuiles fines, proches ; plus
        // loin, le ruban passerait sous le sol de la plaine (RiverBankRise au-dessus de l'eau).
        static constexpr double Range = 8000.0;

        explicit RiverRenderer(RHI::Device& device) : m_device(device) {}

        // Le ruban de la planète autour de `camera` (repère de la planète) : refait si la caméra s'est éloignée de plus
        // de Range / 4 de là où il a été tiré, ou si la planète a changé de forme ; ses buffers de l'image frameIndex
        // (le GPU ne les lit plus) mis à jour. Rien sans rivières. seaRadius : surface de la mer (0 : aucune), sous
        // laquelle le ruban s'arrête (la mer est dessinée par les tuiles).
        void Update(std::uint32_t frameIndex, const Terrain* terrain, const Math::Vector3d& camera, double seaRadius);
        // Point de référence de ses sommets (repère de la planète) ; indices à dessiner pour l'image (0 : aucun).
        const Math::Vector3d& GetOrigin(std::uint32_t frameIndex) const { return m_frames[frameIndex].origin; }
        std::uint32_t GetIndexCount(std::uint32_t frameIndex) const { return m_frames[frameIndex].indexCount; }
        // Ses sommets (flux 0 et 1) et ses indices.
        void Bind(RHI::CommandList& commands, std::uint32_t frameIndex) const;

        private:
        struct Frame
        {
            std::unique_ptr<RHI::Buffer> vertices;
            std::unique_ptr<RHI::Buffer> morph;
            std::unique_ptr<RHI::Buffer> indices;
            Math::Vector3d origin;
            std::uint32_t indexCount = 0;
            std::uint64_t version = 0;
        };

        RHI::Device& m_device;
        const Terrain* m_terrain = nullptr;
        Math::Vector3d m_center; // direction où le ruban a été tiré
        Math::Vector3d m_origin;
        double m_seaRadius = 0.0;
        RiverRibbon m_ribbon;
        std::uint64_t m_version = 0;
        std::array<Frame, RHI::FramesInFlight> m_frames;

        // Buffer grandi à size octets au moins (Upload).
        bool Grow(std::unique_ptr<RHI::Buffer>& buffer, RHI::BufferUsage usage, std::uint64_t size);
    };
}
