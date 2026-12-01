#include "Planetology/RiverRenderer.hpp"

#include "Flux/Assets/Model.hpp"
#include "Flux/Core/Log.hpp"

#include <algorithm>
#include <bit>
#include <vector>

namespace Flux::Planetology {
    void RiverRenderer::Update(std::uint32_t frameIndex, const Terrain* terrain, const Math::Vector3d& camera, double seaRadius) {
        Frame& frame = m_frames[frameIndex];
        const ErosionMap* map = terrain ? terrain->GetErosion() : nullptr;
        if (!map || !(terrain->GetRiverSettings().width > 0.0) || !terrain->HasRiverDetail(terrain->GetOctaves(terrain->GetMaxLevel()))) {
            m_terrain = nullptr;
            frame.indexCount = 0;
            return;
        }
        const double radius = terrain->GetRadius();
        const Math::Vector3d direction = Math::Normalize(camera);
        // Trop haut pour voir un lit (les tuiles proches n'en ont plus) : rien.
        if (Math::Length(camera) - radius > Range) {
            frame.indexCount = 0;
            return;
        }
        if (terrain != m_terrain || seaRadius != m_seaRadius || Math::Length(direction - m_center) * radius > 0.25 * Range) {
            m_terrain = terrain;
            m_seaRadius = seaRadius;
            m_center = direction;
            m_origin = direction * radius;
            map->BuildRiverRibbon(direction, Range, terrain->GetRiverSettings(), m_origin, m_ribbon);
            // Dans un lac, son eau l'emporte : le ruban s'y arrête (profondeur négative, comme au bord), sans quoi deux
            // surfaces transparentes se superposaient. Sous la mer, ses triangles sont retirés : vertexOcean poserait
            // leurs sommets sur la surface de la mer, dessinée deux fois.
            std::vector<bool> underSea(m_ribbon.positions.size());
            for (std::size_t k = 0; k < m_ribbon.positions.size(); ++k) {
                const Math::Vector3d up(m_ribbon.ups[k]);
                const Math::Vector3d surface = m_origin + Math::Vector3d(m_ribbon.positions[k]) + up * static_cast<double>(m_ribbon.depths[k]);
                const double water = Math::Length(surface) - radius;
                const LakePoint lake = terrain->GetLakePoint(up);
                if (HasLakeWater(lake) && lake.level >= water) {
                    m_ribbon.depths[k] = std::min(m_ribbon.depths[k], -1.0f);
                }
                underSea[k] = seaRadius > 0.0 && radius + water < seaRadius;
            }
            std::size_t kept = 0;
            for (std::size_t k = 0; k < m_ribbon.indices.size(); k += 3) {
                const std::uint32_t a = m_ribbon.indices[k];
                const std::uint32_t b = m_ribbon.indices[k + 1];
                const std::uint32_t c = m_ribbon.indices[k + 2];
                if (!(underSea[a] && underSea[b] && underSea[c])) {
                    m_ribbon.indices[kept++] = a;
                    m_ribbon.indices[kept++] = b;
                    m_ribbon.indices[kept++] = c;
                }
            }
            m_ribbon.indices.resize(kept);
            ++m_version;
        }
        if (frame.version == m_version) {
            return;
        }
        // Au format des tuiles : vertexOcean pose l'eau à lake au-dessus du sommet, sans glissement (morph nul).
        const std::size_t count = m_ribbon.positions.size();
        std::vector<ModelVertex> vertices(count);
        std::vector<MorphVertex> morph(count);
        for (std::size_t k = 0; k < count; ++k) {
            vertices[k] = {m_ribbon.positions[k], m_ribbon.ups[k], {0.0f, 0.0f}};
            morph[k] = {{0.0f, 0.0f, 0.0f}, m_ribbon.ups[k], m_ribbon.depths[k]};
        }
        const std::uint64_t indexBytes = m_ribbon.indices.size() * sizeof(std::uint32_t);
        if (m_ribbon.indices.empty() || !Grow(frame.vertices, RHI::BufferUsage::Vertex, count * sizeof(ModelVertex))
            || !Grow(frame.morph, RHI::BufferUsage::Vertex, count * sizeof(MorphVertex)) || !Grow(frame.indices, RHI::BufferUsage::Index, indexBytes)) {
            frame.indexCount = 0;
            frame.version = m_version;
            return;
        }
        frame.vertices->Write(vertices.data(), count * sizeof(ModelVertex));
        frame.morph->Write(morph.data(), count * sizeof(MorphVertex));
        frame.indices->Write(m_ribbon.indices.data(), indexBytes);
        frame.origin = m_origin;
        frame.indexCount = static_cast<std::uint32_t>(m_ribbon.indices.size());
        frame.version = m_version;
    }

    void RiverRenderer::Bind(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        const Frame& frame = m_frames[frameIndex];
        const std::array<const RHI::Buffer*, 2> buffers{frame.vertices.get(), frame.morph.get()};
        commands.BindVertexBuffers(0, buffers);
        commands.BindIndexBuffer(*frame.indices);
    }

    bool RiverRenderer::Grow(std::unique_ptr<RHI::Buffer>& buffer, RHI::BufferUsage usage, std::uint64_t size) {
        if (buffer && buffer->GetSize() >= size) {
            return true;
        }
        auto grown = m_device.CreateBuffer({std::bit_ceil(size), usage, RHI::MemoryType::Upload});
        if (!grown) {
            Log::Error("{}", grown.error());
            return false;
        }
        buffer = std::move(*grown);
        return true;
    }
}
