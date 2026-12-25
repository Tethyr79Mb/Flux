#include "Planetology/PlanetTileCompute.hpp"

#include "Flux/Core/JobSystem.hpp"
#include "Flux/Platform/Filesystem.hpp"

namespace Flux::Planetology {
    namespace {
        // Buffers lus aussi par adresse quand le GPU a le ray tracing (AccelerationInput leur en donne une).
        RHI::BufferUsage RayUsage(const RHI::Device& device) {
            return device.HasRayTracing() ? RHI::BufferUsage::AccelerationInput : RHI::BufferUsage{};
        }
    }

    namespace {
        constexpr std::uint64_t VertexSize = TileVertexCount * sizeof(PackedTileVertex);
        constexpr std::uint64_t MeshletSize = TileMeshletCount * sizeof(PlanetTileCompute::Meshlet);

        // Doit correspondre à Constants dans shaders/PlanetTile.slang.
        struct Constants
        {
            std::uint32_t job;
            std::uint32_t tile; // case
        };
    }

    std::expected<std::unique_ptr<PlanetTileCompute>, std::string> PlanetTileCompute::Create(RHI::Device& device,
                                                                                           RHI::MemoryType memory) {
        std::unique_ptr<PlanetTileCompute> compute(new PlanetTileCompute(device, memory));
        constexpr std::array frameBindings{RHI::Binding{0, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute},
                                           RHI::Binding{1, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute}};
        constexpr std::array pageBindings{RHI::Binding{0, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute},
                                          RHI::Binding{1, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute},
                                          RHI::Binding{2, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Compute}};
        auto frameLayout = device.CreateBindGroupLayout({frameBindings, RHI::FramesInFlight});
        auto pageLayout = device.CreateBindGroupLayout({pageBindings, MaxPages});
        if (!frameLayout || !pageLayout) {
            return std::unexpected(!frameLayout ? frameLayout.error() : pageLayout.error());
        }
        compute->m_frameLayout = std::move(*frameLayout);
        compute->m_pageLayout = std::move(*pageLayout);
        const std::array<const RHI::BindGroupLayout*, 2> layouts{compute->m_frameLayout.get(), compute->m_pageLayout.get()};
        auto pipeline = device.CreateComputePipeline(
            {Platform::GetExecutableDirectory() / "shaders" / "PlanetTile.spv", "computeMain",
             layouts, sizeof(Constants)});
        if (!pipeline) {
            return std::unexpected(pipeline.error());
        }
        compute->m_pipeline = std::move(*pipeline);
        auto boxes = device.CreateBuffer({MaxPages * TilesPerPage * sizeof(TileBox), RHI::BufferUsage::Storage | RayUsage(device), memory});
        if (!boxes) {
            return std::unexpected(boxes.error());
        }
        compute->m_boxes = std::move(*boxes);

        for (Frame& frame : compute->m_frames) {
            auto inputs = device.CreateBuffer({MaxTilesPerFrame * sizeof(TileGpuInputs), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            auto stats = device.CreateBuffer({MaxTilesPerFrame * sizeof(Stats), RHI::BufferUsage::Storage, RHI::MemoryType::Readback});
            if (!inputs || !stats) {
                return std::unexpected(!inputs ? inputs.error() : stats.error());
            }
            frame.inputs = std::move(*inputs);
            frame.stats = std::move(*stats);
            frame.group = device.CreateBindGroup(*compute->m_frameLayout);
            frame.group->SetBuffer(0, *frame.inputs);
            frame.group->SetBuffer(1, *frame.stats);
            frame.tiles.reserve(MaxTilesPerFrame);
            frame.jobs.reserve(MaxTilesPerFrame);
        }
        return compute;
    }

    PlanetTileCompute::~PlanetTileCompute() {
        for (Frame& frame : m_frames) {
            frame.group.reset(); // avant leur layout
        }
        m_pages.clear();
    }

    std::expected<std::uint32_t, std::string> PlanetTileCompute::CreateTile() {
        if (m_tileCount == m_pages.size() * TilesPerPage) {
            if (m_pages.size() >= MaxPages) {
                return std::unexpected("trop de tuiles de planète");
            }
            // Avec le ray tracing, lus aussi par adresse (RayGround recopie les sommets proches pour leurs structures).
            const RHI::BufferUsage usage = RHI::BufferUsage::Vertex | RHI::BufferUsage::Storage | RayUsage(m_device);
            auto vertices = m_device.CreateBuffer({TilesPerPage * VertexSize, usage, m_memory});
            auto meshlets = m_device.CreateBuffer({TilesPerPage * MeshletSize, RHI::BufferUsage::Storage, m_memory});
            if (!vertices || !meshlets) {
                return std::unexpected(!vertices ? vertices.error() : meshlets.error());
            }
            Page page{std::move(*vertices), std::move(*meshlets), m_device.CreateBindGroup(*m_pageLayout)};
            if (!page.group) {
                return std::unexpected("trop de pages de tuiles de planète");
            }
            page.group->SetBuffer(0, *page.vertices);
            page.group->SetBuffer(1, *m_boxes);
            page.group->SetBuffer(2, *page.meshlets);
            m_pages.push_back(std::move(page));
        }
        m_generations.push_back(0);
        return m_tileCount++;
    }

    void PlanetTileCompute::ReadTile(std::uint32_t tile, ModelVertex* vertices, MorphVertex* morph) const {
        const Page& page = m_pages[GetPage(tile)];
        const std::uint64_t slot = tile % TilesPerPage;
        std::vector<PackedTileVertex> packed(TileVertexCount);
        page.vertices->Read(packed.data(), VertexSize, slot * VertexSize);
        const TileBox box = ReadBox(tile);
        for (std::uint32_t v = 0; v < TileVertexCount; ++v) {
            UnpackTileVertex(box, packed[v], vertices[v], morph[v]);
        }
    }

    TileBox PlanetTileCompute::ReadBox(std::uint32_t tile) const {
        TileBox box;
        m_boxes->Read(&box, sizeof(box), tile * sizeof(TileBox));
        return box;
    }

    void PlanetTileCompute::ReadMeshlets(std::uint32_t tile, Meshlet* meshlets) const {
        m_pages[GetPage(tile)].meshlets->Read(meshlets, MeshletSize, (tile % TilesPerPage) * MeshletSize);
    }

    std::span<const PlanetTileCompute::Stats> PlanetTileCompute::GetStats(std::uint32_t frameIndex) {
        Frame& frame = m_frames[frameIndex];
        frame.readStats.resize(frame.computed);
        if (frame.computed > 0) {
            frame.stats->Read(frame.readStats.data(), frame.computed * sizeof(Stats));
        }
        return frame.readStats;
    }

    bool PlanetTileCompute::Add(std::uint32_t frameIndex, const Terrain& terrain, TileKey key,
                                std::uint32_t tile) {
        Frame& frame = m_frames[frameIndex];
        if (frame.tiles.size() >= MaxTilesPerFrame) {
            return false;
        }
        frame.jobs.push_back({&terrain, key});
        frame.tiles.push_back(tile);
        ++m_generations[tile];
        return true;
    }

    void PlanetTileCompute::WriteInputs(std::uint32_t frameIndex, JobSystem* jobs) {
        Frame& frame = m_frames[frameIndex];
        // Les tuiles déjà écrites sont en tête de frame.tiles (Add après un WriteInputs de la même image).
        const auto first = static_cast<std::uint32_t>(frame.tiles.size() - frame.jobs.size());
        const auto write = [&frame, first](std::uint32_t begin, std::uint32_t end) {
            thread_local TileGpuInputs inputs; // 15 Ko : pas sur la pile
            for (std::uint32_t i = begin; i < end; ++i) {
                PrepareTileGpu(*frame.jobs[i].terrain, frame.jobs[i].key, inputs);
                frame.inputs->Write(&inputs, sizeof(inputs), (first + i) * sizeof(inputs));
            }
        };
        const auto count = static_cast<std::uint32_t>(frame.jobs.size());
        if (jobs) {
            // Par deux : 64 tuiles au plus, assez de tranches pour occuper tous les fils.
            jobs->ParallelFor(count, 2, write);
        } else if (count > 0) {
            write(0, count);
        }
        frame.jobs.clear();
    }

    void PlanetTileCompute::Record(RHI::CommandList& commands, std::uint32_t frameIndex) {
        WriteInputs(frameIndex, nullptr); // ajoutées sans WriteInputs (tests)
        Frame& frame = m_frames[frameIndex];
        frame.computed = static_cast<std::uint32_t>(frame.tiles.size());
        if (frame.tiles.empty()) {
            return;
        }
        commands.BindPipeline(*m_pipeline);
        commands.SetBindGroup(0, *frame.group);
        std::uint32_t boundPage = MaxPages;
        for (std::uint32_t job = 0; job < frame.computed; ++job) {
            const std::uint32_t tile = frame.tiles[job];
            if (GetPage(tile) != boundPage) {
                boundPage = GetPage(tile);
                commands.SetBindGroup(1, *m_pages[boundPage].group);
            }
            const Constants constants{job, tile};
            commands.PushConstants(&constants, sizeof(constants));
            commands.Dispatch(1);
        }
        commands.ComputeBarrier(RHI::ComputeReaders::Draw | RHI::ComputeReaders::Host);
        frame.tiles.clear();
    }
}
