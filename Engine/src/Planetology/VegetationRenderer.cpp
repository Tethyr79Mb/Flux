#include "Planetology/VegetationRenderer.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <utility>

namespace Flux::Planetology {
    namespace {
        // Doit correspondre à Constants dans shaders/PlanetTile.slang (le semis y lit job seulement : la plaine, ou leur
        // nombre pour clearTreeCounts).
        struct SowConstants
        {
            std::uint32_t job;
            std::uint32_t unused = 0;
        };
        static_assert(sizeof(TileGpuInputs) % 16 == 0);

        // Compteurs, après les commandes (en entiers) : arbres de chaque liste, puis de chaque espèce de chaque liste,
        // puis la place suivante de chaque espèce dans sa liste (computeScatter), puis les arbres en vue cachés.
        constexpr std::uint32_t CounterOffset = VegetationRenderer::MaxCommands * 5;
        constexpr std::uint32_t SpeciesLists = VegetationRenderer::ListCount * VegetationRenderer::MaxSpecies;
        constexpr std::uint32_t CounterCount = VegetationRenderer::ListCount + 2 * SpeciesLists + 1;
        // Relus par le CPU : arbres de chaque liste, puis cachés.
        constexpr std::uint32_t StatCount = VegetationRenderer::ListCount + 1;

        // Emplacements du groupe du semis (shaders/PlanetTrees.slang) et du tri (shaders/Vegetation.slang).
        constexpr std::uint32_t SowInputsSlot = 0;
        constexpr std::uint32_t SowJobsSlot = 2;
        constexpr std::uint32_t SowTreesSlot = 3;
        constexpr std::uint32_t SowCountsSlot = 4;
        constexpr std::uint32_t SowVegetationSlot = 5;
        constexpr std::uint32_t CullFrameSlot = 0;
        constexpr std::uint32_t CullCellsSlot = 1;
        constexpr std::uint32_t CullTreesSlot = 2;
        constexpr std::uint32_t CullCountsSlot = 3;
        constexpr std::uint32_t CullInstancesSlot = 4;
        constexpr std::uint32_t CullCommandsSlot = 5;
        constexpr std::uint32_t CullStatsSlot = 6;
        constexpr std::uint32_t CullStagedSlot = 7;
        constexpr std::uint32_t CullPyramidSlot = 8;

        constexpr std::uint32_t InstanceCount() {
            std::uint32_t total = 0;
            for (const std::uint32_t capacity : VegetationRenderer::Capacities) {
                total += capacity;
            }
            return total;
        }
    }

    float VegetationRenderer::NextKeep(float current, float used, std::uint32_t counted, std::uint32_t capacity) {
        // Les arbres comptés le sont même au-delà de la place : counted / used estime tous ceux qu'il y aurait.
        const double candidates = static_cast<double>(counted) / std::max(static_cast<double>(used), 1.0e-3);
        const float target = candidates > 0.0 ? static_cast<float>(std::min(1.0, KeepMargin * capacity / candidates)) : 1.0f;
        return target < current ? target : std::min(target, current + KeepRecovery);
    }

    std::uint32_t VegetationRenderer::GetPlainLevel(const Terrain& terrain) {
        return Planetology::GetPlainLevel(terrain);
    }

    std::expected<std::unique_ptr<VegetationRenderer>, std::string> VegetationRenderer::Create(RHI::Device& device,
                                                                                               RHI::MemoryType memory) {
        std::unique_ptr<VegetationRenderer> renderer(new VegetationRenderer(device));
        constexpr auto compute = RHI::ShaderStage::Compute;
        constexpr std::array sowBindings{RHI::Binding{SowInputsSlot, RHI::BindingType::StorageBuffer, compute},
                                         RHI::Binding{SowJobsSlot, RHI::BindingType::StorageBuffer, compute},
                                         RHI::Binding{SowTreesSlot, RHI::BindingType::StorageBuffer, compute},
                                         RHI::Binding{SowCountsSlot, RHI::BindingType::StorageBuffer, compute},
                                         RHI::Binding{SowVegetationSlot, RHI::BindingType::StorageBuffer, compute}};
        constexpr std::array cullBindings{RHI::Binding{CullFrameSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullCellsSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullTreesSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullCountsSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullInstancesSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullCommandsSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullStatsSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullStagedSlot, RHI::BindingType::StorageBuffer, compute},
                                          RHI::Binding{CullPyramidSlot, RHI::BindingType::StorageBuffer, compute}};
        auto sowLayout = device.CreateBindGroupLayout({sowBindings, RHI::FramesInFlight});
        auto cullLayout = device.CreateBindGroupLayout({cullBindings, RHI::FramesInFlight});
        if (!sowLayout || !cullLayout) {
            return std::unexpected(!sowLayout ? sowLayout.error() : cullLayout.error());
        }
        renderer->m_sowLayout = std::move(*sowLayout);
        renderer->m_cullLayout = std::move(*cullLayout);
        const std::filesystem::path shaders = Platform::GetExecutableDirectory() / "shaders";
        const std::array<const RHI::BindGroupLayout*, 1> sowLayouts{renderer->m_sowLayout.get()};
        const std::array<const RHI::BindGroupLayout*, 1> cullLayouts{renderer->m_cullLayout.get()};
        const std::filesystem::path tileShader = shaders / "PlanetTile.spv";
        auto sow = device.CreateComputePipeline({tileShader, "computeTrees", sowLayouts, sizeof(SowConstants)});
        auto clearCounts = device.CreateComputePipeline({tileShader, "clearTreeCounts", sowLayouts, sizeof(SowConstants)});
        auto cull = device.CreateComputePipeline({shaders / "Vegetation.spv", "computeCull", cullLayouts, 0});
        auto finalize = device.CreateComputePipeline({shaders / "Vegetation.spv", "computeFinalize", cullLayouts, 0});
        auto scatter = device.CreateComputePipeline({shaders / "Vegetation.spv", "computeScatter", cullLayouts, 0});
        if (!sow || !clearCounts || !cull || !finalize || !scatter) {
            return std::unexpected(!sow ? sow.error() : !clearCounts ? clearCounts.error() : !cull ? cull.error()
                                   : !finalize ? finalize.error() : scatter.error());
        }
        renderer->m_scatter = std::move(*scatter);
        renderer->m_sow = std::move(*sow);
        renderer->m_clearCounts = std::move(*clearCounts);
        renderer->m_cull = std::move(*cull);
        renderer->m_finalize = std::move(*finalize);

        static_assert(sizeof(Tree) == 32);
        auto trees = device.CreateBuffer({std::uint64_t{MaxPlains} * TreesPerPlain * sizeof(Tree), RHI::BufferUsage::Storage, memory});
        auto counts = device.CreateBuffer({MaxPlains * sizeof(std::uint32_t), RHI::BufferUsage::Storage, memory});
        if (!trees || !counts) {
            return std::unexpected(!trees ? trees.error() : counts.error());
        }
        renderer->m_trees = std::move(*trees);
        renderer->m_treeCounts = std::move(*counts);

        for (Frame& frame : renderer->m_frames) {
            auto inputs = device.CreateBuffer({MaxSownPerFrame * sizeof(TileGpuInputs), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            auto jobs = device.CreateBuffer({MaxSownPerFrame * sizeof(TreeJob), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            auto vegetation = device.CreateBuffer({sizeof(SowVegetation), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            auto cullFrame = device.CreateBuffer({sizeof(CullFrame), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            auto cells = device.CreateBuffer({MaxVisiblePlains * sizeof(CullCell), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            auto commandBuffer = device.CreateBuffer({(CounterOffset + CounterCount) * sizeof(std::uint32_t),
                                                      RHI::BufferUsage::Storage | RHI::BufferUsage::Indirect, RHI::MemoryType::Upload});
            auto staged = device.CreateBuffer({std::uint64_t{InstanceCount()} * 32, RHI::BufferUsage::Storage});
            auto instances = device.CreateBuffer({std::uint64_t{InstanceCount()} * 32, RHI::BufferUsage::Storage});
            auto stats = device.CreateBuffer({StatCount * sizeof(std::uint32_t), RHI::BufferUsage::Storage, RHI::MemoryType::Readback});
            for (const auto* created : {&inputs, &jobs, &vegetation, &cullFrame, &cells, &commandBuffer, &staged, &instances, &stats}) {
                if (!*created) {
                    return std::unexpected(created->error());
                }
            }
            frame.inputs = std::move(*inputs);
            frame.jobs = std::move(*jobs);
            frame.vegetation = std::move(*vegetation);
            frame.cullFrame = std::move(*cullFrame);
            frame.cells = std::move(*cells);
            frame.commands = std::move(*commandBuffer);
            frame.staged = std::move(*staged);
            frame.instances = std::move(*instances);
            frame.stats = std::move(*stats);
            frame.sowGroup = device.CreateBindGroup(*renderer->m_sowLayout);
            frame.cullGroup = device.CreateBindGroup(*renderer->m_cullLayout);
            if (!frame.sowGroup || !frame.cullGroup) {
                return std::unexpected("allocation des groupes des arbres");
            }
            frame.sowGroup->SetBuffer(SowInputsSlot, *frame.inputs);
            frame.sowGroup->SetBuffer(SowJobsSlot, *frame.jobs);
            frame.sowGroup->SetBuffer(SowTreesSlot, *renderer->m_trees);
            frame.sowGroup->SetBuffer(SowCountsSlot, *renderer->m_treeCounts);
            frame.sowGroup->SetBuffer(SowVegetationSlot, *frame.vegetation);
            frame.cullGroup->SetBuffer(CullFrameSlot, *frame.cullFrame);
            frame.cullGroup->SetBuffer(CullCellsSlot, *frame.cells);
            frame.cullGroup->SetBuffer(CullTreesSlot, *renderer->m_trees);
            frame.cullGroup->SetBuffer(CullCountsSlot, *renderer->m_treeCounts);
            frame.cullGroup->SetBuffer(CullInstancesSlot, *frame.instances);
            frame.cullGroup->SetBuffer(CullCommandsSlot, *frame.commands);
            frame.cullGroup->SetBuffer(CullStatsSlot, *frame.stats);
            frame.cullGroup->SetBuffer(CullStagedSlot, *frame.staged);
            // Sans pyramide, un buffer quelconque (jamais lu : pyramidSize.w à 0).
            frame.cullGroup->SetBuffer(CullPyramidSlot, *frame.cells);
            frame.boundPyramid = frame.cells.get();
        }
        return renderer;
    }

    VegetationRenderer::~VegetationRenderer() {
        for (Frame& frame : m_frames) {
            frame.sowGroup.reset(); // avant leur layout
            frame.cullGroup.reset();
        }
    }

    void VegetationRenderer::BeginFrame(std::uint32_t frameIndex, std::chrono::steady_clock::time_point now) {
        ++m_frame;
        m_now = now;
        Frame& frame = m_frames[frameIndex];
        if (std::exchange(frame.counted, false)) {
            std::array<std::uint32_t, StatCount> stats{};
            frame.stats->Read(stats.data(), sizeof(stats));
            std::copy_n(stats.begin(), ListCount, m_stats.trees.begin());
            m_stats.hidden = stats[ListCount];
            m_keep[0] = NextKeep(m_keep[0], frame.keep[0], stats[Far], Capacities[Far]);
            m_keep[1] = NextKeep(m_keep[1], frame.keep[1], stats[ForestShadow], Capacities[ForestShadow]);
        }
        m_pyramid = {};
        m_entity = NullEntity;
        m_terrain = nullptr;
        m_visible.clear();
        m_ahead.clear();
    }

    void VegetationRenderer::SetPlanet(Entity entity, const Terrain& terrain, const PlanetComponent& planet,
                                       const VegetationComponent& vegetation, const VegetationSet& biomes,
                                       const Math::Quaternionf& rotation, std::span<const PlanetRenderer::Plain> plains, float rangeScale) {
        if (m_entity != NullEntity) {
            return;
        }
        // Les mêmes que le semis du CPU (collision des arbres, PlanetGround).
        const SowSettings settings = GetSowSettings(terrain, planet);
        TreeJob job{};
        job.options = {0, settings.seed, std::bit_cast<std::uint32_t>(settings.rockCosine), 0};
        job.shape = settings.shape;
        job.climate = settings.climate;
        // Autre forme, autres réglages, autres biomes : chaque plaine est à resemer.
        const std::array<float, 11> signature{job.shape[0], job.shape[1], job.shape[2], job.shape[3], job.climate[0],
                                              job.climate[1], job.climate[2], job.climate[3], static_cast<float>(planet.seed),
                                              static_cast<float>(biomes.revision), settings.rockCosine};
        if (entity != m_sownPlanet || signature != m_signature) {
            Forget();
            m_sowVegetation = {};
            const std::size_t count = std::min<std::size_t>(biomes.biomes.size(), VegetationSet::MaxBiomes);
            for (std::size_t b = 0; b < count; ++b) {
                m_sowVegetation.biomes[b] = biomes.biomes[b];
                m_sowVegetation.biomeSpecies[b] = biomes.biomeSpecies[b];
                m_sowVegetation.biomeShares[b] = biomes.biomeShares[b];
            }
            for (std::size_t s = 0; s < std::min<std::size_t>(biomes.species.size(), MaxSpecies); ++s) {
                const VegetationSet::Species& species = biomes.species[s];
                m_sowVegetation.species[s] = {species.minScale, species.maxScale,
                                              std::cos(species.maxSlope * (std::numbers::pi_v<float> / 180.0f)),
                                              species.plant ? 1.0f : 0.0f};
                m_sowVegetation.variantShares[s / 4][s % 4] = species.variantShare;
            }
            const TreeBlocks blocks = GetTreeBlocks(terrain, biomes);
            m_sowVegetation.counts = {static_cast<std::uint32_t>(count), blocks.used, std::bit_cast<std::uint32_t>(blocks.biomeGrove), 0};
            for (std::size_t b = 0; b < VegetationSet::MaxBiomes; ++b) {
                m_sowVegetation.blocks[b / 4][b % 4] = blocks.sides[b];
            }
            m_understory = false;
            for (std::size_t b = 0; b < count; ++b) {
                if (b < biomes.understorySpecies.size() && b < biomes.understoryShares.size()) {
                    m_sowVegetation.understorySpecies[b] = biomes.understorySpecies[b];
                    m_sowVegetation.understoryShares[b] = biomes.understoryShares[b];
                    m_understory = m_understory || biomes.biomes[b].soil[2] > 0.0f;
                } else {
                    m_sowVegetation.biomes[b].soil[2] = 0.0f; // sans ses espèces, pas de sous-bois
                }
            }
            m_tints = m_widths = m_leans = {};
            m_plants = 0;
            for (std::size_t s = 0; s < std::min<std::size_t>(biomes.species.size(), MaxSpecies); ++s) {
                m_tints[s] = biomes.species[s].tint;
                m_widths[s] = biomes.species[s].widthVariation;
                m_leans[s] = biomes.species[s].lean;
                m_plants |= biomes.species[s].plant ? 1u << s : 0u;
            }
        }
        m_entity = entity;
        m_sownPlanet = entity;
        m_terrain = &terrain;
        m_job = job;
        m_signature = signature;
        m_rotation = rotation;
        m_lodDistance = std::max(vegetation.lodDistance, 0.0f);
        m_farDistance = std::max(vegetation.farDistance, m_lodDistance);
        m_range = std::max(vegetation.range * rangeScale, 0.0f);
        m_understoryRange = std::clamp(vegetation.understoryRange * rangeScale, 0.0f, m_range);
        for (const PlanetRenderer::Plain& plain : plains) {
            if (plain.distance < m_range) {
                (plain.ahead ? m_ahead : m_visible).push_back(plain);
            }
        }
    }

    void VegetationRenderer::SetOcclusion(const OcclusionCulling::SourcePyramid& pyramid, const Math::Matrix4f& previousViewProjection,
                                          const Math::Vector3f& cameraDelta) {
        m_pyramid = pyramid;
        m_previousViewProjection = previousViewProjection;
        m_cameraDelta = cameraDelta;
    }

    void VegetationRenderer::Forget() {
        for (const auto& [key, plain] : m_stored) {
            m_freeSlots.push_back({plain.slot, m_frame});
        }
        m_stored.clear();
    }

    // Une case libre que le GPU ne lit plus, une nouvelle, ou celle de la plaine servie il y a le plus longtemps (pas
    // à cette image) ; MaxPlains si aucune.
    std::uint32_t VegetationRenderer::TakeSlot() {
        const auto free = std::ranges::find_if(m_freeSlots, [this](const FreeSlot& f) { return f.frame + RHI::FramesInFlight < m_frame; });
        if (free != m_freeSlots.end()) {
            const std::uint32_t slot = free->slot;
            m_freeSlots.erase(free);
            return slot;
        }
        if (m_slotCount < MaxPlains) {
            return m_slotCount++;
        }
        auto oldest = m_stored.end();
        for (auto it = m_stored.begin(); it != m_stored.end(); ++it) {
            if (it->second.lastUsed + RHI::FramesInFlight < m_frame && (oldest == m_stored.end() || it->second.lastUsed < oldest->second.lastUsed)) {
                oldest = it;
            }
        }
        if (oldest == m_stored.end()) {
            return MaxPlains;
        }
        const std::uint32_t slot = oldest->second.slot;
        m_stored.erase(oldest);
        return slot;
    }

    std::unordered_map<std::uint64_t, VegetationRenderer::StoredPlain>::iterator VegetationRenderer::Sow(const PlanetRenderer::Plain& plain,
                                                                                                         Frame& frame) {
        if (m_jobs.size() >= MaxSownPerFrame) {
            return m_stored.end();
        }
        const std::uint32_t slot = TakeSlot();
        if (slot == MaxPlains) {
            return m_stored.end();
        }
        // Le relief au détail le plus fin : celui du sol sous les pieds.
        PrepareTileGpu(*m_terrain, plain.key, m_inputs);
        m_inputs.options[0] = m_terrain->GetOctaves(m_terrain->GetMaxLevel());
        frame.inputs->Write(&m_inputs, sizeof(m_inputs), m_jobs.size() * sizeof(m_inputs));
        TreeJob job = m_job;
        job.cell = {plain.key.face, plain.key.level, plain.key.x, plain.key.y};
        job.options[0] = slot;
        m_jobs.push_back(job);
        // Comme site.local dans shaders/PlanetTrees.slang (direction du centre x rayon).
        const std::array<float, 3> local{m_inputs.center[0] * m_inputs.axisN[3], m_inputs.center[1] * m_inputs.axisN[3],
                                         m_inputs.center[2] * m_inputs.axisN[3]};
        return m_stored.emplace(plain.key.Pack(), StoredPlain{slot, m_frame, m_now, local}).first;
    }

    void VegetationRenderer::EndFrame(std::uint32_t frameIndex, const View& view,
                                      const std::array<ShadowCascade, ShadowCascadeCount>& cascades,
                                      const ShadowReceivers& receivers, std::span<const Models> models) {
        Frame& frame = m_frames[frameIndex];
        frame.sown = 0;
        frame.culled = 0;
        for (auto& list : m_lists) {
            list.clear();
        }
        m_litter.clear();
        m_stats.plains = 0;
        m_stats.pending = 0;
        m_stats.ahead = 0;
        m_stats.sown = 0;
        m_stats.stored = static_cast<std::uint32_t>(m_stored.size());
        if (!m_terrain || (m_visible.empty() && m_ahead.empty())) {
            return;
        }

        // Plaines en vue : celles déjà semées sont triées ; les autres, semées d'abord les plus proches, quelques-unes
        // par image (elles sont triées dès cette image, après leur semis).
        // Les plus proches seulement, s'il y en a trop.
        // Par la distance à leur point de référence, fixé par la plaine : celle à la sphère englobante change avec le
        // sol dessiné dessous (bornes mesurées ou de tout le relief), et des plaines passaient d'un côté à l'autre de la
        // limite d'une image à l'autre (arbres qui clignotaient).
        std::ranges::sort(m_visible, {}, [](const PlanetRenderer::Plain& plain) { return Math::Dot(plain.origin, plain.origin); });
        if (m_visible.size() > MaxVisiblePlains) {
            m_visible.resize(MaxVisiblePlains);
        }
        m_cells.clear();
        m_jobs.clear();
        for (const PlanetRenderer::Plain& plain : m_visible) {
            auto stored = m_stored.find(plain.key.Pack());
            if (stored == m_stored.end()) {
                stored = Sow(plain, frame);
                if (stored == m_stored.end()) {
                    ++m_stats.pending;
                    continue;
                }
            }
            stored->second.lastUsed = m_frame;
            // Semée il y a moins de FadeTime : une part de ses arbres seulement (computeCull).
            const float appear = std::chrono::duration<float>(m_now - stored->second.sown).count() / FadeTime;
            m_cells.push_back({{static_cast<float>(plain.origin.x), static_cast<float>(plain.origin.y), static_cast<float>(plain.origin.z),
                                std::bit_cast<float>(stored->second.slot)},
                               {std::clamp(appear, 0.0f, 1.0f), stored->second.local[0], stored->second.local[1], stored->second.local[2]}});
        }
        // Puis, avec ce qui reste du semis de l'image, celles d'avance, les plus proches d'abord, sans celles en vue
        // (déjà servies). Toutes marquées avant : une plaine semée d'avance ne prend pas la case d'une autre de la
        // liste (qui serait resemée à l'image suivante). Pas plus que les cases que laissent celles en vue : les plus
        // lointaines en trop rendent la leur aux plus proches.
        std::erase_if(m_ahead, [this](const PlanetRenderer::Plain& plain) {
            const auto stored = m_stored.find(plain.key.Pack());
            return stored != m_stored.end() && stored->second.lastUsed == m_frame;
        });
        std::ranges::sort(m_ahead, {}, &PlanetRenderer::Plain::distance);
        const std::size_t room = MaxPlains - std::min<std::size_t>(MaxPlains, m_cells.size());
        if (m_ahead.size() > room) {
            m_ahead.resize(room);
        }
        for (const PlanetRenderer::Plain& plain : m_ahead) {
            if (const auto stored = m_stored.find(plain.key.Pack()); stored != m_stored.end()) {
                stored->second.lastUsed = m_frame;
            }
        }
        for (const PlanetRenderer::Plain& plain : m_ahead) {
            if (!m_stored.contains(plain.key.Pack()) && Sow(plain, frame) == m_stored.end()) {
                ++m_stats.ahead;
            }
        }
        if (!m_jobs.empty()) {
            frame.jobs->Write(m_jobs.data(), m_jobs.size() * sizeof(TreeJob));
            frame.vegetation->Write(&m_sowVegetation, sizeof(m_sowVegetation));
        }
        frame.sown = static_cast<std::uint32_t>(m_jobs.size());
        m_stats.sown = frame.sown;
        m_stats.stored = static_cast<std::uint32_t>(m_stored.size());
        const auto loaded = [](const Models& m) { return m.near && m.middle && (m.far || m.impostor != 0); };
        if (m_cells.empty() || std::ranges::none_of(models, loaded)) {
            return;
        }
        frame.culled = static_cast<std::uint32_t>(m_cells.size());
        m_stats.plains = frame.culled;
        frame.cells->Write(m_cells.data(), m_cells.size() * sizeof(CullCell));

        // Commandes : une par primitive du modèle de chaque espèce dans chaque liste, à 0 arbre ; le GPU écrit leur
        // nombre d'arbres et leur premier (computeFinalize). Une espèce pas encore chargée n'en a pas : ses arbres sont
        // triés mais pas dessinés.
        CullFrame data{};
        m_commands.clear();
        bool dropped = false; // commandes en trop : les listes suivantes ne sont pas dessinées
        std::uint32_t firstInstance = 0;
        for (std::uint32_t list = 0; list < ListCount; ++list) {
            data.firstInstances[list] = firstInstance;
            data.capacities[list] = Capacities[list];
            for (std::uint32_t species = 0; species < std::min<std::size_t>(models.size(), MaxSpecies); ++species) {
                if (!loaded(models[species])) {
                    continue;
                }
                if (list == ForestShadow && models[species].impostor == 0) {
                    continue; // ombre au loin : l'imposteur seulement
                }
                if ((list == Far || list == ForestShadow) && models[species].impostor != 0) {
                    if (m_commands.size() >= MaxCommands) {
                        dropped = true;
                        continue;
                    }
                    // Imposteur : un carré par arbre, sans sommets (vertexImpostor).
                    data.commandLists[m_commands.size()] = list * MaxSpecies + species;
                    m_lists[list].push_back({models[species].near, 0, static_cast<std::uint32_t>(m_commands.size()), models[species].impostor});
                    m_commands.push_back({ImpostorIndices, 0, 0, 0, 0});
                    continue;
                }
                const GpuModel& model = list == Near ? *models[species].near : list == Far ? *models[species].far : *models[species].middle;
                for (std::uint32_t p = 0; p < model.primitives.size(); ++p) {
                    if (m_commands.size() >= MaxCommands) {
                        dropped = true;
                        break;
                    }
                    const ModelPrimitive& primitive = model.primitives[p];
                    data.commandLists[m_commands.size()] = list * MaxSpecies + species;
                    m_lists[list].push_back({&model, p, static_cast<std::uint32_t>(m_commands.size())});
                    m_commands.push_back({primitive.indexCount, 0, primitive.firstIndex,
                                          static_cast<std::int32_t>(model.resources.firstVertex), 0});
                }
            }
            firstInstance += Capacities[list];
        }
        // Litière : une boîte par arbre de près, sur les arbres de la liste Near (même nombre et même premier, écrits
        // par computeFinalize).
        for (std::uint32_t species = 0; species < std::min<std::size_t>(models.size(), MaxSpecies); ++species) {
            const GpuModel* litter = models[species].litter;
            if (!loaded(models[species]) || !litter || litter->primitives.empty()) {
                continue;
            }
            if (m_commands.size() >= MaxCommands) {
                dropped = true;
                break;
            }
            const GpuMaterial& material = litter->materials[litter->primitives[0].material];
            data.commandLists[m_commands.size()] = Near * MaxSpecies + species;
            m_litter.push_back({static_cast<std::uint32_t>(m_commands.size()), material.index, 0.5f * litter->bounds.GetSize().x});
            m_commands.push_back({LitterIndices, 0, 0, 0, 0});
        }
        // Sinon, seul signe à l'écran : des ombres ou des litières manquantes. Dit une fois dans le journal.
        if (dropped && !std::exchange(m_commandsFull, true)) {
            Log::Warning("Arbres : plus de {} appels de dessin (primitives x espèces x listes), les derniers sont sautés",
                         MaxCommands);
        }
        // Les commandes de l'image, puis les compteurs à zéro (les places de commandes inutilisées ne sont pas lues).
        frame.commands->Write(m_commands.data(), m_commands.size() * sizeof(RHI::DrawIndexedCommand));
        constexpr std::array<std::uint32_t, CounterCount> zeros{};
        frame.commands->Write(zeros.data(), sizeof(zeros), CounterOffset * sizeof(std::uint32_t));

        const auto vector = [](const Math::Vector3f& v, float w) { return std::array{v.x, v.y, v.z, w}; };
        data.forward = vector(view.forward, view.tanX);
        data.right = vector(view.right, view.tanY);
        data.up = vector(view.up, 1.0f / std::sqrt(1.0f + view.tanX * view.tanX));
        data.distances = {m_lodDistance, m_farDistance, m_range, 1.0f / std::sqrt(1.0f + view.tanY * view.tanY)};
        // Sphère du modèle détaillé de chaque espèce : les autres ont la même silhouette. Pas chargée : celle d'un
        // arbre de 30 m, assez pour le tri.
        for (std::uint32_t species = 0; species < MaxSpecies; ++species) {
            data.spheres[species] = {0.0f, 15.0f, 0.0f, 16.0f};
            if (species < models.size() && models[species].near) {
                const Math::Vector3f half = models[species].near->bounds.GetSize() * 0.5f;
                data.spheres[species] = vector(models[species].near->bounds.GetCenter(), Math::Length(half));
            }
        }
        data.tints = m_tints;
        data.widths = m_widths;
        data.leans = m_leans;
        data.rotation = {m_rotation.x, m_rotation.y, m_rotation.z, m_rotation.w};
        for (std::size_t c = 0; c < ShadowCascadeCount; ++c) {
            data.cascades[c] = cascades[c].lightViewProjection;
            // Comme MeshRenderer::CastsShadow : pas plus petit que 1,5 texel de la carte.
            data.cascadeLimits[c] = {1.0f / std::max(cascades[c].radius, 1.0e-3f), 1.0f / std::max(cascades[c].depthRange, 1.0e-3f),
                                     1.5f * cascades[c].texelSize, ShadowCascadeEnds[c]};
        }
        for (std::size_t side = 0; side < 4; ++side) {
            data.receiverSides[side] = vector(receivers.GetSides()[side], 0.0f);
        }
        data.toSun = vector(receivers.GetToSun(), ShadowCasterDistance);
        data.counts = {static_cast<std::uint32_t>(m_commands.size()), frame.culled, m_plants, 0};
        // Comme MeshRenderer : du dernier dixième de la dernière cascade proche à la portée.
        data.forest = {0.9f * ShadowCascadeEnds[ShadowCascadeCount - 1], m_range, m_understoryRange, 0.0f};
        data.keep = {m_keep[0], m_keep[1], 0.0f, 0.0f};
        frame.keep = m_keep;
        const RHI::Buffer* pyramid = m_pyramid.buffer ? m_pyramid.buffer : frame.cells.get();
        if (m_pyramid.buffer) {
            data.previousViewProjection = m_previousViewProjection;
            data.cameraDelta = vector(m_cameraDelta, 0.0f);
            data.pyramidSize = {m_pyramid.size.width, m_pyramid.size.height, m_pyramid.levels, 1u};
            data.pyramidOffsets = m_pyramid.offsets;
        }
        // Le GPU a fini l'image précédente de même indice (BeginFrame) : le groupe peut changer.
        if (frame.boundPyramid != pyramid) {
            frame.boundPyramid = pyramid;
            frame.cullGroup->SetBuffer(CullPyramidSlot, *pyramid);
        }
        frame.cullFrame->Write(&data, sizeof(data));
    }

    bool VegetationRenderer::ReadTrees(TileKey key, std::vector<Tree>& trees) const {
        const auto stored = m_stored.find(key.Pack());
        if (stored == m_stored.end()) {
            return false;
        }
        const std::uint32_t slot = stored->second.slot;
        std::uint32_t count = 0;
        m_treeCounts->Read(&count, sizeof(count), slot * sizeof(count));
        trees.resize(std::min(count, TreesPerPlain));
        if (!trees.empty()) {
            m_trees->Read(trees.data(), trees.size() * sizeof(Tree), std::uint64_t{slot} * TreesPerPlain * sizeof(Tree));
        }
        return true;
    }

    void VegetationRenderer::Sow(RHI::CommandList& commands, std::uint32_t frameIndex) {
        const Frame& frame = m_frames[frameIndex];
        if (frame.sown == 0) {
            return;
        }
        // Compteurs des plaines à zéro, puis TreesPerPlain / 256 groupes par plaine (une place par thread ; la moitié,
        // celle des arbres, sans sous-bois) : sans barrière entre les plaines, le GPU les mène de front.
        commands.BindPipeline(*m_clearCounts);
        commands.SetBindGroup(0, *frame.sowGroup);
        const SowConstants count{frame.sown};
        commands.PushConstants(&count, sizeof(count));
        commands.Dispatch(1);
        commands.ComputeBarrier(RHI::ComputeReaders::Compute);
        commands.BindPipeline(*m_sow);
        commands.SetBindGroup(0, *frame.sowGroup);
        for (std::uint32_t job = 0; job < frame.sown; ++job) {
            const SowConstants constants{job};
            commands.PushConstants(&constants, sizeof(constants));
            commands.Dispatch(m_understory ? SowGroupsPerPlain : SowGroupsPerPlain / 2);
        }
        commands.ComputeBarrier(RHI::ComputeReaders::Host);
    }

    void VegetationRenderer::Cull(RHI::CommandList& commands, std::uint32_t frameIndex) {
        Frame& frame = m_frames[frameIndex];
        if (frame.culled == 0) {
            return;
        }
        commands.BindPipeline(*m_cull);
        commands.SetBindGroup(0, *frame.cullGroup);
        commands.Dispatch(frame.culled);
        commands.ComputeBarrier(RHI::ComputeReaders::Compute);
        commands.BindPipeline(*m_finalize);
        commands.SetBindGroup(0, *frame.cullGroup);
        commands.Dispatch(1);
        commands.ComputeBarrier(RHI::ComputeReaders::Compute);
        // Rangement par espèce : un fil par place de liste, ceux au-delà des arbres retenus s'arrêtent tout de suite.
        commands.BindPipeline(*m_scatter);
        commands.SetBindGroup(0, *frame.cullGroup);
        commands.Dispatch((InstanceCount() + 255) / 256);
        commands.ComputeBarrier(RHI::ComputeReaders::Draw | RHI::ComputeReaders::Host);
        frame.counted = true;
    }
}
