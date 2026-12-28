#include "Planetology/PlanetTileDraws.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Planetology/OceanSurface.hpp"
#include "Planetology/PlanetRenderer.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <utility>

namespace Flux::Planetology {
    namespace {
        // Herbe (shaders/Grass.slang) : commandes des tuiles où elle pousse, vertexOffset = case de la tuile dans sa page
        // décalée de GrassVertexShift, firstInstance = sa DrawData décalée de GrassInstanceShift (plus le groupe de brins,
        // chemin des sommets). Chemin des sommets : GrassClusterBlades brins de GrassVertexSegments segments par
        // instance, moins denses et moins loin (repli des GPU sans mesh shaders).
        constexpr std::uint32_t GrassVertexShift = 9;
        constexpr std::uint32_t GrassInstanceShift = 12;
        constexpr std::uint32_t GrassClusterBlades = 32;
        constexpr std::uint32_t GrassVertexSegments = 2;
        constexpr std::uint32_t GrassBladeVertices = 2 * GrassVertexSegments + 1;
        constexpr std::uint32_t GrassBladeIndices = 3 * (2 * GrassVertexSegments - 1);
        constexpr std::uint32_t GrassClusterIndices = GrassClusterBlades * GrassBladeIndices;
        static_assert(GrassClusterBlades * GrassBladeVertices <= (1u << GrassVertexShift));
        constexpr float GrassVertexDensity = 0.25f;
        constexpr float GrassVertexRange = 0.6f;
        constexpr float GrassFullDistance = 20.0f; // m, Grass.slang
        constexpr float GrassFadeShare = 0.15f; // Grass.slang

        // Commandes des tuiles de planète : de quoi dessiner un millier de tuiles dans chaque passe sans réallouer.
        constexpr std::uint64_t MinIndirectBufferSize = 128 * 1024;
    }

    std::expected<std::unique_ptr<PlanetTileDraws>, std::string> PlanetTileDraws::Create(RHI::Device& device) {
        std::unique_ptr<PlanetTileDraws> draws(new PlanetTileDraws(device));
        // Page de tuiles : sommets et forme parente, boîtes, paquets.
        constexpr std::array pageBindings{RHI::Binding{0, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
                                          RHI::Binding{1, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
                                          RHI::Binding{2, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex}};
        auto pageLayout = device.CreateBindGroupLayout({.bindings = pageBindings, .maxGroups = PlanetTileCompute::MaxPages});
        if (!pageLayout) {
            return std::unexpected(pageLayout.error());
        }
        draws->m_pageLayout = std::move(*pageLayout);
        // Indices d'un groupe de brins d'herbe (chemin des sommets) : par brin, deux triangles par étage, un pour la
        // pointe, comme GrassTriangle (shaders/Grass.slang).
        std::array<std::uint32_t, GrassClusterIndices> indices{};
        for (std::uint32_t blade = 0; blade < GrassClusterBlades; ++blade) {
            const std::uint32_t v = blade * GrassBladeVertices;
            std::uint32_t* out = indices.data() + blade * GrassBladeIndices;
            for (std::uint32_t level = 0; level < GrassVertexSegments; ++level) {
                const std::uint32_t a = v + 2 * level;
                if (level + 1 == GrassVertexSegments) {
                    *out++ = a;
                    *out++ = a + 1;
                    *out++ = a + 2;
                } else {
                    for (const std::uint32_t index : {a, a + 1, a + 3, a, a + 3, a + 2}) {
                        *out++ = index;
                    }
                }
            }
        }
        auto grassIndices = device.CreateBuffer({sizeof(indices), RHI::BufferUsage::Index, RHI::MemoryType::Upload});
        if (!grassIndices) {
            return std::unexpected(grassIndices.error());
        }
        (*grassIndices)->Write(indices.data(), sizeof(indices));
        draws->m_grassIndices = std::move(*grassIndices);
        return draws;
    }

    PlanetTileDraws::Grass PlanetTileDraws::MakeGrass(const VegetationComponent& vegetation, bool mesh) {
        return {.density = std::clamp(vegetation.grassDensity, 0.0f, 400.0f) * (mesh ? 1.0f : GrassVertexDensity),
                .height = std::clamp(vegetation.grassHeight, 0.02f, 3.0f),
                .width = std::clamp(vegetation.grassWidth, 0.005f, 0.3f),
                .range = std::clamp(vegetation.grassRange, 0.0f, 300.0f) * (mesh ? 1.0f : GrassVertexRange),
                .wind = std::clamp(vegetation.grassWind, 0.0f, 1.0f),
                .flowers = std::clamp(vegetation.grassFlowers, 0.0f, 0.3f)};
    }

    void PlanetTileDraws::Clear() {
        m_tiles.clear();
        m_passes = {};
        m_grassBatches = {};
    }

    // Commandes indirectes des tuiles de chaque passe, groupées par page (un appel par page), de près à loin dans
    // chacune (le sol proche cache le lointain avant qu'il soit éclairé). false si le buffer ne peut grandir.
    bool PlanetTileDraws::Build(std::uint32_t frameIndex, const PlanetRenderer& planets, std::uint32_t firstData, const Options& options) {
        m_commands.clear();
        m_batches.clear();
        m_passes = {};
        m_grassBatches = {};
        m_shadowCounts = {};
        const RHI::Buffer* indices = planets.GetIndices();
        if (m_tiles.empty() || !indices) {
            return true;
        }
        // De près à loin par bandes de distance (chacune deux fois plus loin que la précédente), puis par page : un
        // appel par page et par bande. Trié par page d'abord, une tuile proche d'une autre page passait après des
        // tuiles lointaines, et le GPU éclairait pour rien les pixels qu'elle cache ensuite.
        const auto band = [](float distance) { return distance <= 16.0f ? 0 : std::ilogb(distance * (1.0f / 16.0f)) + 1; };
        std::ranges::sort(m_tiles, [&band](const Tile& a, const Tile& b) {
            const int bandA = band(a.distance);
            const int bandB = band(b.distance);
            const std::uint32_t pageA = PlanetTileCompute::GetPage(a.tile);
            const std::uint32_t pageB = PlanetTileCompute::GetPage(b.tile);
            return bandA != bandB ? bandA < bandB : pageA != pageB ? pageA < pageB : a.distance < b.distance;
        });
        std::array<std::size_t, TilePassCount + 1> passStarts{};
        for (std::size_t pass = 0; pass < TilePassCount; ++pass) {
            passStarts[pass] = m_batches.size();
            for (const Tile& draw : m_tiles) {
                const bool drawn = pass == GroundPass ? !draw.shadowOnly
                                 : pass == OceanPass  ? draw.ocean
                                                      : options.castsShadow(draw.center, draw.radius, pass);
                if (!drawn) {
                    continue;
                }
                const std::uint32_t page = PlanetTileCompute::GetPage(draw.tile);
                if (m_batches.size() == passStarts[pass] || m_batches.back().page != page) {
                    m_batches.push_back({page, static_cast<std::uint32_t>(m_commands.size()), 0});
                }
                ++m_batches.back().count;
                std::uint32_t firstIndex = draw.firstIndex;
                std::uint32_t indexCount = draw.indexCount;
                if (pass >= 2 && options.shadowSpacing[pass - 2] > 0.0f) {
                    // Cartes d'ombre : un texel y couvre souvent plusieurs sommets (21 m dans celle des 40 km, 20 cm
                    // dans la cascade proche de 200 m), la tuile y est dessinée avec un sommet sur 2 à 16 tant que
                    // l'écart reste sous shadowSpacing (quelques texels) : les tuiles fines près de la caméra n'y
                    // coûtent presque rien. Par le côté et pas par le rayon : celui-ci compte la hauteur
                    // du relief, et les tuiles de montagne restaient dessinées trop finement.
                    const float spacing = draw.edge / static_cast<float>(TileQuads);
                    const float reach = options.shadowSpacing[pass - 2];
                    std::uint32_t step = 1;
                    while (step < TileQuads / 2 && spacing * static_cast<float>(2 * step) <= reach) {
                        step *= 2;
                    }
                    if (step > 1) {
                        const std::uint32_t quarter = draw.firstIndex / TileQuarterIndices;
                        const std::uint32_t count = TileQuarterIndexCount(step);
                        const bool whole = draw.indexCount == 4 * TileQuarterIndices;
                        firstIndex = PlanetRenderer::GetFirstIndex(step) + (whole ? 0u : quarter * count);
                        indexCount = whole ? 4 * count : count;
                    }
                }
                if (pass >= 2) {
                    ++m_shadowCounts[pass - 2].tiles;
                    m_shadowCounts[pass - 2].triangles += indexCount / 3;
                }
                m_commands.push_back({indexCount, 1, firstIndex, static_cast<std::int32_t>(PlanetTileCompute::GetFirstVertex(draw.tile)),
                                          firstData + draw.data});
            }
        }
        passStarts[TilePassCount] = m_batches.size();
        // Jupes de la mer (vertexOcean) : la fin des indices de chaque quart (BuildTileIndices). Au-delà de la portée des
        // vagues dessinées, la surface est lisse et les fentes plus fines qu'un pixel.
        for (const Tile& draw : m_tiles) {
            if (!draw.ocean || draw.distance >= OceanSurface::DisplacementRange) {
                continue;
            }
            constexpr std::uint32_t SurfaceIndices = 6 * (TileQuads / 2) * (TileQuads / 2);
            const std::uint32_t page = PlanetTileCompute::GetPage(draw.tile);
            if (m_batches.size() == passStarts[TilePassCount] || m_batches.back().page != page) {
                m_batches.push_back({page, static_cast<std::uint32_t>(m_commands.size()), 0});
            }
            for (std::uint32_t first = 0; first < draw.indexCount; first += TileQuarterIndices) {
                ++m_batches.back().count;
                m_commands.push_back({TileQuarterIndices - SurfaceIndices, 1, draw.firstIndex + first + SurfaceIndices,
                                          static_cast<std::int32_t>(PlanetTileCompute::GetFirstVertex(draw.tile)),
                                          firstData + draw.data});
            }
        }
        // Herbe : une commande par tuile où elle pousse, par page comme les autres (même ordre de près à loin). Chemin
        // des sommets : autant de groupes de brins que la tuile en garde à son point le plus proche (GrassKeep dans
        // shaders/Grass.slang) ; les mesh shaders comptent eux-mêmes, paquet par paquet.
        const std::size_t grassStart = m_batches.size();
        for (const Tile& draw : m_tiles) {
            if (!draw.grass) {
                continue;
            }
            const float distance = std::max(draw.distance, 1.0e-3f);
            const float keep = std::min(std::pow(GrassFullDistance / distance, 1.5f), 1.0f)
                             * std::clamp((m_grass.range - distance) / (GrassFadeShare * m_grass.range), 0.0f, 1.0f);
            const float blades = std::ceil(draw.edge * draw.edge * m_grass.density) * std::min(keep * 1.25f, 1.0f); // GrassKept
            const auto clusters = std::min(static_cast<std::uint32_t>(std::ceil(blades / GrassClusterBlades)), (1u << GrassInstanceShift) - 1u);
            if (clusters == 0) {
                continue;
            }
            const std::uint32_t page = PlanetTileCompute::GetPage(draw.tile);
            if (m_batches.size() == grassStart || m_batches.back().page != page) {
                m_batches.push_back({page, static_cast<std::uint32_t>(m_commands.size()), 0});
            }
            ++m_batches.back().count;
            const std::uint32_t tileInPage = PlanetTileCompute::GetFirstVertex(draw.tile) / TileVertexCount;
            // Mesh shaders : firstIndex dit le quart dessiné (1 à 4, 0 : la tuile entière), lu par taskGrass ; les sommets
            // lisent les indices des brins depuis 0.
            const std::uint32_t quarter = options.grassMesh && draw.indexCount != 4 * TileQuarterIndices
                                        ? draw.firstIndex / TileQuarterIndices + 1u : 0u;
            m_commands.push_back({GrassClusterIndices, clusters, quarter, static_cast<std::int32_t>(tileInPage << GrassVertexShift),
                                      (firstData + draw.data) << GrassInstanceShift});
        }

        std::unique_ptr<RHI::Buffer>& buffer = m_buffers[frameIndex];
        const std::uint64_t bytes = m_commands.size() * sizeof(RHI::DrawIndexedCommand);
        if (!buffer || buffer->GetSize() < bytes) {
            // Storage : les mesh shaders du sol lisent les mêmes commandes (taskPlanet).
            auto grown = m_device.CreateBuffer({std::max(std::bit_ceil(bytes), MinIndirectBufferSize),
                                                RHI::BufferUsage::Indirect | RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            if (!grown) {
                Log::Error("{}", grown.error());
                return false;
            }
            buffer = std::move(*grown);
            options.frameGroup->SetBuffer(options.commandSlot, *buffer);
        }
        buffer->Write(m_commands.data(), bytes);
        // Groupe de chaque page lue par les mesh shaders ou l'herbe (ses buffers ne changent jamais).
        if (options.groundMesh || m_batches.size() > grassStart) {
            const PlanetTileCompute& tiles = planets.GetTiles();
            for (const Batch& batch : m_batches) {
                if (batch.page >= m_pageGroups.size()) {
                    m_pageGroups.resize(batch.page + 1);
                }
                std::unique_ptr<RHI::BindGroup>& group = m_pageGroups[batch.page];
                if (!group) {
                    group = m_device.CreateBindGroup(*m_pageLayout);
                    if (!group) {
                        Log::Error("Sol des planètes : groupe de la page {} impossible", batch.page);
                        return false;
                    }
                    group->SetBuffer(0, tiles.GetVertices(batch.page));
                    group->SetBuffer(1, tiles.GetBoxes()); // non lue (ReadTileBox passe par le groupe de l'image)
                    group->SetBuffer(2, tiles.GetMeshlets(batch.page));
                }
            }
        }
        for (std::size_t pass = 0; pass < TilePassCount; ++pass) {
            m_passes[pass] = std::span(m_batches).subspan(passStarts[pass], passStarts[pass + 1] - passStarts[pass]);
        }
        m_passes[OceanSkirtPass] = std::span(m_batches).subspan(passStarts[TilePassCount], grassStart - passStarts[TilePassCount]);
        m_grassBatches = std::span(m_batches).subspan(grassStart);
        return true;
    }

    std::uint32_t PlanetTileDraws::GetGrassTileCount() const {
        std::uint32_t count = 0;
        for (const Batch& batch : m_grassBatches) {
            count += batch.count;
        }
        return count;
    }
}
