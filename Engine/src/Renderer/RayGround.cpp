#include "Renderer/RayGround.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Planetology/CubeSphere.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Planetology/PlanetTileCompute.hpp"

namespace Flux {
    namespace {
        // Doit correspondre à RayGroundParams dans shaders/RayGround.slang.
        struct CopyParams
        {
            std::array<std::uint32_t, 2> source; // adresse du premier sommet compact de la tuile
            std::array<std::uint32_t, 2> box;    // adresse de sa boîte (TileBox)
            std::array<std::uint32_t, 2> target; // adresse du premier sommet de la case
            std::uint32_t count;                 // sommets
            std::uint32_t unused;
        };
        static_assert(sizeof(CopyParams) == 32);

        // RayGroundTileVertices dans Lighting.slang.
        static_assert(Planetology::TileVertexCount == 1221);
        constexpr std::uint32_t GroupSize = 64; // comme dans RayGround.slang
        constexpr std::uint64_t VertexBytes = RayGround::VertexWords * sizeof(std::uint32_t);
        constexpr std::uint64_t EntryBytes = Planetology::TileVertexCount * VertexBytes;
        constexpr std::uint64_t PackedVertexBytes = 32; // PackedTileVertex
        constexpr std::uint64_t BoxBytes = 32;          // TileBox

        std::array<std::uint32_t, 2> Split(std::uint64_t address) {
            return {static_cast<std::uint32_t>(address), static_cast<std::uint32_t>(address >> 32)};
        }

        // Case, génération et premier indice de la tuile dessinée (un quart ou toute) : 13, 32 et 19 bits.
        static_assert(Planetology::PlanetTileCompute::MaxPages * Planetology::PlanetTileCompute::TilesPerPage <= (1u << 13));
        std::uint64_t Key(std::uint32_t tile, std::uint32_t generation, std::uint32_t firstIndex) {
            return static_cast<std::uint64_t>(tile) | (static_cast<std::uint64_t>(generation) << 13)
                 | (static_cast<std::uint64_t>(firstIndex & 0x7FFFFu) << 45);
        }
    }

    std::expected<std::unique_ptr<RayGround>, std::string> RayGround::Create(RHI::Device& device) {
        std::unique_ptr<RayGround> ground(new RayGround(device));
        auto vertices = device.CreateBuffer({MaxEntries * EntryBytes, RHI::BufferUsage::Storage | RHI::BufferUsage::AccelerationInput,
                                             RHI::MemoryType::GpuOnly});
        if (!vertices) {
            return std::unexpected(vertices.error());
        }
        ground->m_vertices = std::move(*vertices);
        auto copy = device.CreateComputePipeline({Platform::GetExecutableDirectory() / "shaders" / "RayGround.spv",
                                                  "computeRayGround", {}, sizeof(CopyParams)});
        if (!copy) {
            return std::unexpected(copy.error());
        }
        ground->m_copy = std::move(*copy);
        ground->m_byKey.reserve(MaxEntries);
        ground->m_toCopy.reserve(MaxEntries);
        return ground;
    }

    void RayGround::Begin(std::uint64_t frame) {
        m_frame = frame;
        m_newThisFrame = 0;
        m_toCopy.clear();
    }

    std::uint32_t RayGround::Request(const Planetology::PlanetTileCompute& tiles, const RHI::Buffer& indices, std::uint32_t tile,
                                     std::uint32_t firstIndex, std::uint32_t indexCount) {
        const std::uint64_t key = Key(tile, tiles.GetGeneration(tile), firstIndex);
        if (const auto found = m_byKey.find(key); found != m_byKey.end()) {
            Entry& entry = m_entries[found->second];
            entry.lastUsed = m_frame;
            if (!entry.built) {
                m_toCopy.push_back(found->second); // pas construite (budget, mémoire) : recopiée avant d'essayer encore
            }
            return found->second;
        }
        if (m_newThisFrame >= MaxNewPerFrame) {
            return NoEntry;
        }
        // Une case libre, ou dont la tuile n'a plus servi depuis que les images en vol l'ont lue.
        std::uint32_t chosen = NoEntry;
        for (std::uint32_t tried = 0; tried < MaxEntries; ++tried) {
            const std::uint32_t candidate = (m_nextVictim + tried) % MaxEntries;
            const Entry& entry = m_entries[candidate];
            if (entry.key == ~0ull || entry.lastUsed + RHI::FramesInFlight + 1 <= m_frame) {
                chosen = candidate;
                break;
            }
        }
        if (chosen == NoEntry) {
            return NoEntry;
        }
        m_nextVictim = (chosen + 1) % MaxEntries;
        const RHI::AccelerationGeometry geometry{.vertices = m_vertices.get(),
                                                 .vertexOffset = chosen * EntryBytes,
                                                 .vertexStride = static_cast<std::uint32_t>(VertexBytes),
                                                 .vertexCount = Planetology::TileVertexCount,
                                                 .indices = &indices,
                                                 .indexOffset = firstIndex * sizeof(std::uint32_t),
                                                 .indexCount = indexCount};
        auto structure = m_device.CreateBottomLevel(std::span(&geometry, 1));
        if (!structure) {
            Log::Error("Sol dans les rayons : {}", structure.error());
            return NoEntry;
        }
        Entry& entry = m_entries[chosen];
        if (entry.key != ~0ull) {
            m_byKey.erase(entry.key);
        }
        if (entry.structure) {
            m_device.Retire([old = std::move(entry.structure)]() mutable { old.reset(); });
        }
        entry.key = key;
        entry.structure = std::move(*structure);
        entry.lastUsed = m_frame;
        entry.tile = tile;
        entry.built = false;
        m_byKey.emplace(key, chosen);
        m_toCopy.push_back(chosen);
        ++m_newThisFrame;
        return chosen;
    }

    void RayGround::Copy(RHI::CommandList& commands, const Planetology::PlanetTileCompute& tiles) {
        if (m_toCopy.empty()) {
            return;
        }
        commands.BindPipeline(*m_copy);
        const std::uint64_t boxes = tiles.GetBoxes().GetDeviceAddress();
        for (const std::uint32_t index : m_toCopy) {
            const Entry& entry = m_entries[index];
            const RHI::Buffer& page = tiles.GetVertices(Planetology::PlanetTileCompute::GetPage(entry.tile));
            const CopyParams params{
                Split(page.GetDeviceAddress() + Planetology::PlanetTileCompute::GetFirstVertex(entry.tile) * PackedVertexBytes),
                Split(boxes + entry.tile * BoxBytes), Split(m_vertices->GetDeviceAddress() + index * EntryBytes),
                Planetology::TileVertexCount, 0u};
            commands.PushConstants(&params, sizeof(params));
            commands.Dispatch((Planetology::TileVertexCount + GroupSize - 1) / GroupSize);
        }
        commands.ComputeBarrier(RHI::ComputeReaders::AccelerationBuild);
    }
}
