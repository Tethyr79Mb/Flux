#include "Renderer/LawnTestRenderer.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Renderer/LightingRenderer.hpp"
#include "Renderer/MeshRenderer.hpp"
#include "Planetology/PlanetTileCompute.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

namespace Flux {
    namespace {
        constexpr std::uint32_t MaxBlades = 18432;  // par carré, LawnMaxBlades dans Lawn.slang
        constexpr std::uint32_t MaxVariants = 16;
        constexpr float FlatPatchSize = 2.0f;       // m, côté d'un carré de la pelouse à plat (planète : la maille des tuiles)
        constexpr std::uint32_t CullGroup = 64;     // LawnCullGroup
        constexpr std::uint32_t GroundQuads = 256;  // LawnGroundQuads
        constexpr std::uint32_t GroundIndices = GroundQuads * GroundQuads * 6;
        constexpr std::uint64_t BladeBytes = 3 * 16;
        constexpr std::uint64_t InstanceBytes = 32; // LawnInstance
        constexpr std::uint64_t PlanetInstanceBytes = 96; // LawnPlanetInstance
        constexpr std::uint32_t TileGroups = Planetology::TileQuads * Planetology::TileQuads / CullGroup; // par tuile

        // Doit correspondre à LawnData dans Lawn.slang.
        struct LawnFrame
        {
            std::array<float, 4> origin;
            std::array<float, 4> blade;
            std::array<float, 4> distances;
            std::array<float, 4> relief;
            std::array<float, 4> green;
            std::array<float, 4> dry;
            std::array<float, 4> earth;
            std::array<float, 4> tuft;
            std::array<float, 4> up;
            std::array<std::int32_t, 4> cells;
            std::array<std::uint32_t, 4> counts;
            std::array<std::array<std::uint32_t, 4>, 16> lods;
            std::array<std::array<std::uint32_t, 4>, 16> places;
        };
        static_assert(sizeof(LawnFrame) == 11 * 16 + 2 * 16 * 16);

        // Emplacements du groupe 3 : le même buffer en écriture (calcul) et en lecture (sommets).
        constexpr std::uint32_t PageSlot = 0; // sommets d'une page de tuiles, planète seulement
        constexpr std::uint32_t FrameSlot = 1;
        constexpr std::uint32_t BladeWriteSlot = 2;
        constexpr std::uint32_t BladeReadSlot = 3;
        constexpr std::uint32_t CommandSlot = 4;
        constexpr std::uint32_t InstanceWriteSlot = 5;
        constexpr std::uint32_t InstanceReadSlot = 6;

        // DrawParams de Mesh.slang : tous les shaders d'ici le déclarent.
        constexpr std::uint32_t PushConstantBytes = 80;
        constexpr std::size_t DrawParam = 16; // DrawParams::draw, en mots : lu par computeLawnPlanet

        constexpr std::uint32_t IndicesPerBlade(std::uint32_t segments) { return 3 * (2 * segments - 1); }

        // Premier indice des brins de `segments` segments (rangés 3, 2, 1).
        constexpr std::uint32_t FirstIndex(std::uint32_t segments) {
            std::uint32_t first = 0;
            for (std::uint32_t s = 3; s > segments; --s) {
                first += MaxBlades * IndicesPerBlade(s);
            }
            return first;
        }

        // Deux sommets par étage (gauche, droite), puis la pointe (LawnVertex).
        std::vector<std::uint32_t> BuildBladeIndices() {
            std::vector<std::uint32_t> indices;
            indices.reserve(FirstIndex(0));
            for (std::uint32_t segments = 3; segments > 0; --segments) {
                for (std::uint32_t blade = 0; blade < MaxBlades; ++blade) {
                    const std::uint32_t first = blade * (2 * segments + 1);
                    for (std::uint32_t level = 0; level < segments; ++level) {
                        const std::uint32_t a = first + 2 * level;
                        if (level + 1 == segments) {
                            indices.insert(indices.end(), {a, a + 1, a + 2});
                        } else {
                            indices.insert(indices.end(), {a, a + 1, a + 3, a, a + 3, a + 2});
                        }
                    }
                }
            }
            return indices;
        }

        std::vector<std::uint32_t> BuildGroundIndices() {
            std::vector<std::uint32_t> indices;
            indices.reserve(GroundIndices);
            for (std::uint32_t z = 0; z < GroundQuads; ++z) {
                for (std::uint32_t x = 0; x < GroundQuads; ++x) {
                    const std::uint32_t a = z * (GroundQuads + 1) + x;
                    const std::uint32_t b = a + GroundQuads + 1;
                    indices.insert(indices.end(), {a, b, a + 1, a + 1, b, b + 1});
                }
            }
            return indices;
        }

        std::array<float, 4> ToArray(const Math::LinearColor& color) { return {color.r, color.g, color.b, 0.0f}; }
    }

    LawnTestRenderer::LawnTestRenderer(RHI::Device& device, const MeshRenderer& meshes, RHI::Format colorFormat,
                                       RHI::Format motionFormat, RHI::Format depthFormat)
        : m_device(device), m_meshes(meshes), m_colorFormat(colorFormat), m_motionFormat(motionFormat), m_depthFormat(depthFormat) {}

    LawnTestRenderer::~LawnTestRenderer() {
        for (Frame& frame : m_frames) {
            frame.group.reset(); // avant leur layout
            frame.pages.clear();
        }
    }

    std::expected<void, std::string> LawnTestRenderer::CreateResources() {
        constexpr auto compute = RHI::ShaderStage::Compute;
        constexpr auto vertex = RHI::ShaderStage::Vertex;
        constexpr std::array bindings{
            RHI::Binding{PageSlot, RHI::BindingType::StorageBuffer, compute},
            RHI::Binding{FrameSlot, RHI::BindingType::StorageBuffer, compute | vertex | RHI::ShaderStage::Fragment},
            RHI::Binding{BladeWriteSlot, RHI::BindingType::StorageBuffer, compute},
            RHI::Binding{BladeReadSlot, RHI::BindingType::StorageBuffer, vertex},
            RHI::Binding{CommandSlot, RHI::BindingType::StorageBuffer, compute},
            RHI::Binding{InstanceWriteSlot, RHI::BindingType::StorageBuffer, compute},
            RHI::Binding{InstanceReadSlot, RHI::BindingType::StorageBuffer, vertex},
        };
        // Chaque étape range ce qu'elle crée, ou rend l'erreur.
        const auto take = [](auto& member, auto created) -> std::expected<void, std::string> {
            if (!created) {
                return std::unexpected(created.error());
            }
            member = std::move(*created);
            return {};
        };
        if (auto made = take(m_layout, m_device.CreateBindGroupLayout({.bindings = bindings, .maxGroups = RHI::FramesInFlight * (1 + Planetology::PlanetTileCompute::MaxPages)})); !made) {
            return made;
        }
        const std::array<const RHI::BindGroupLayout*, 3> scene = m_meshes.GetSceneLayouts();
        const std::array<const RHI::BindGroupLayout*, 4> layouts{scene[0], scene[1], scene[2], m_layout.get()};
        const auto shaders = Platform::GetExecutableDirectory() / "shaders";
        const auto flat = shaders / "LawnTest.spv";
        const auto planet = shaders / "LawnPlanet.spv";

        RHI::PipelineDesc draw;
        draw.bindGroupLayouts = layouts;
        draw.pushConstantsSize = PushConstantBytes;
        draw.colorFormat = m_colorFormat;
        // Cibles de la passe « G-buffer », comme l'herbe des planètes (MeshRenderer, setGBufferTargets).
        draw.extraColors[0] = {m_motionFormat, true};
        draw.extraColors[1] = {LightingRenderer::BaseFormat, true};
        draw.extraColors[2] = {LightingRenderer::NormalFormat, true};
        draw.extraColors[3] = {LightingRenderer::SurfaceFormat, true};
        draw.extraColors[4] = {m_device.HasRayTracing() ? MeshRenderer::SunFormat : RHI::Format::Undefined, false};
        draw.depthFormat = m_depthFormat;
        draw.depthTest = true;
        draw.depthWrite = true;
        draw.depthCompare = RHI::CompareOp::Greater;
        const auto graphics = [&](std::unique_ptr<RHI::Pipeline>& pipeline, const std::filesystem::path& shader, const char* vertexEntry, const char* fragmentEntry) {
            draw.shaderPath = shader;
            draw.vertexEntryPoint = vertexEntry;
            draw.fragmentEntryPoint = fragmentEntry;
            return take(pipeline, m_device.CreatePipeline(draw));
        };
        const auto calculation = [&](std::unique_ptr<RHI::Pipeline>& pipeline, const std::filesystem::path& shader, const char* entry) {
            return take(pipeline, m_device.CreateComputePipeline({shader, entry, layouts, PushConstantBytes}));
        };
        const auto buffer = [&](std::unique_ptr<RHI::Buffer>& target, std::uint64_t size, RHI::BufferUsage usage, const void* data = nullptr) {
            return take(target, m_device.CreateBuffer({size, usage, RHI::MemoryType::GpuOnly}, data));
        };
        const std::vector<std::uint32_t> bladeIndices = BuildBladeIndices();
        const std::vector<std::uint32_t> groundIndices = BuildGroundIndices();
        constexpr std::uint64_t commandBytes = Lods * sizeof(RHI::DrawIndexedCommand);
        auto made = calculation(m_makeBlades, flat, "computeLawnBlades")
                        .and_then([&] { return calculation(m_clear, flat, "computeLawnClear"); })
                        .and_then([&] { return calculation(m_cull, flat, "computeLawnCull"); })
                        .and_then([&] { return graphics(m_stored, flat, "vertexLawn", "fragmentLawn"); })
                        .and_then([&] { return graphics(m_direct, flat, "vertexLawnDirect", "fragmentLawn"); })
                        .and_then([&] { return graphics(m_storedGeometry, flat, "vertexLawn", "fragmentLawnGeometry"); })
                        .and_then([&] { return graphics(m_directGeometry, flat, "vertexLawnDirect", "fragmentLawnGeometry"); })
                        .and_then([&] { return graphics(m_ground, flat, "vertexLawnGround", "fragmentLawnGround"); })
                        .and_then([&] { return calculation(m_planetCull, planet, "computeLawnPlanet"); })
                        .and_then([&] { return graphics(m_planetBlades, planet, "vertexLawnPlanet", "fragmentLawnPlanet"); })
                        .and_then([&] { return graphics(m_planetGeometry, planet, "vertexLawnPlanet", "fragmentLawnPlanetGeometry"); })
                        .and_then([&] { return buffer(m_blades, MaxVariants * MaxBlades * BladeBytes, RHI::BufferUsage::Storage); })
                        .and_then([&] { return buffer(m_commands, commandBytes, RHI::BufferUsage::Storage | RHI::BufferUsage::Indirect); })
                        .and_then([&] {
                            return buffer(m_bladeIndices, bladeIndices.size() * sizeof(std::uint32_t), RHI::BufferUsage::Index,
                                          bladeIndices.data());
                        })
                        .and_then([&] {
                            return buffer(m_groundIndices, groundIndices.size() * sizeof(std::uint32_t), RHI::BufferUsage::Index,
                                          groundIndices.data());
                        });
        for (Frame& frame : m_frames) {
            made = made.and_then([&] {
                             return take(frame.data, m_device.CreateBuffer({sizeof(LawnFrame), RHI::BufferUsage::Storage, RHI::MemoryType::Upload}));
                         })
                       .and_then([&] {
                           return take(frame.stats, m_device.CreateBuffer({commandBytes, RHI::BufferUsage::Storage, RHI::MemoryType::Readback}));
                       });
            if (!made) {
                return made;
            }
            frame.group = CreateGroup(frame);
            if (!frame.group) {
                return std::unexpected("allocation des groupes de la pelouse d'essai");
            }
        }
        return made;
    }

    std::unique_ptr<RHI::BindGroup> LawnTestRenderer::CreateGroup(const Frame& frame) const {
        std::unique_ptr<RHI::BindGroup> group = m_device.CreateBindGroup(*m_layout);
        if (group) {
            group->SetBuffer(FrameSlot, *frame.data);
            group->SetBuffer(BladeWriteSlot, *m_blades);
            group->SetBuffer(BladeReadSlot, *m_blades);
            group->SetBuffer(CommandSlot, *m_commands);
            if (frame.instances) {
                group->SetBuffer(InstanceWriteSlot, *frame.instances);
                group->SetBuffer(InstanceReadSlot, *frame.instances);
            }
        }
        return group;
    }

    // Un groupe par page de tuiles à herbe de l'image (ses sommets ne changent jamais de buffer).
    std::expected<void, std::string> LawnTestRenderer::PreparePages(Frame& frame) {
        for (const Planetology::PlanetTileDraws::Batch& batch : m_meshes.GetTileDraws().GetGrassBatches()) {
            if (batch.page >= frame.pages.size()) {
                frame.pages.resize(batch.page + 1);
            }
            if (!frame.pages[batch.page]) {
                frame.pages[batch.page] = CreateGroup(frame);
                if (!frame.pages[batch.page]) {
                    return std::unexpected("allocation du groupe d'une page de tuiles");
                }
                frame.pages[batch.page]->SetBuffer(PageSlot, m_meshes.GetTilePage(batch.page));
            }
        }
        return {};
    }

    std::expected<void, std::string> LawnTestRenderer::ReserveInstances(std::uint64_t instances, std::uint64_t instanceBytes) {
        const std::uint64_t bytes = instances * instanceBytes;
        if (m_instances && bytes <= m_instances->GetSize()) {
            return {};
        }
        auto created = m_device.CreateBuffer({bytes, RHI::BufferUsage::Storage, RHI::MemoryType::GpuOnly});
        if (!created) {
            return std::unexpected(created.error());
        }
        if (m_instances) {
            m_device.Retire([old = std::move(m_instances)] {}); // encore lu par l'image d'avant
        }
        m_instances = std::move(*created);
        return {};
    }

    void LawnTestRenderer::Prepare(std::uint32_t frameIndex) {
        m_active = false;
        m_stats = {};
        const MeshRenderer::LawnTestDraw& lawn = m_meshes.GetLawnTest();
        if (!lawn.component || m_failed) {
            m_frames[frameIndex].counted = false;
            return;
        }
        const auto fail = [&](const std::string& error) {
            Log::Error("Pelouse d'essai : {}", error);
            m_failed = true;
        };
        if (!m_ready) {
            if (auto created = CreateResources(); !created) {
                fail(created.error());
                return;
            }
            m_ready = true;
        }
        Frame& frame = m_frames[frameIndex];
        if (frame.counted) {
            std::array<RHI::DrawIndexedCommand, Lods> drawn{};
            frame.stats->Read(drawn.data(), sizeof(drawn));
            for (const RHI::DrawIndexedCommand& command : drawn) {
                m_stats.patches += command.instanceCount;
                m_stats.triangles += command.instanceCount * (command.indexCount / 3);
            }
        }
        frame.counted = false;

        const LawnTestComponent& c = *lawn.component;
        const float half = 0.5f * std::clamp(c.size, 4.0f, 2000.0f);
        m_planet = lawn.planet;
        const float range = m_planet ? m_meshes.GetTileDraws().GetGrass().range : std::clamp(c.range, 5.0f, 400.0f);
        // Planète : le carré fabriqué à la taille d'une maille des tuiles les plus fines, étiré ensuite sur chacune.
        const float patchSize = m_planet ? std::clamp(lawn.cellSize, 0.5f, 4.0f) : FlatPatchSize;
        m_method = c.method;
        m_settings = {.variants = static_cast<std::uint32_t>(std::clamp(c.variants, 1, static_cast<std::int32_t>(MaxVariants))),
                      .blades = std::clamp(static_cast<std::uint32_t>(std::max(c.density, 0.0f) * patchSize * patchSize), 1u, MaxBlades),
                      .patchSize = patchSize,
                      .height = std::clamp(c.height, 0.01f, 1.0f),
                      .width = std::clamp(c.width, 0.001f, 0.1f),
                      .disorder = std::clamp(c.disorder, 0.0f, 1.0f),
                      .tuftBlades = std::clamp(c.tuftBlades, 1.0f, 500.0f),
                      .tuftRadius = std::clamp(c.tuftRadius, 0.0f, 0.5f)};

        // Cases à portée de la caméra, coupées au bord de la pelouse.
        const auto bounds = [&](float eye) {
            const auto first = static_cast<std::int32_t>(std::floor(std::max(eye - range, -half) / patchSize));
            const auto last = static_cast<std::int32_t>(std::ceil(std::min(eye + range, half) / patchSize));
            return std::pair{first, std::max(last - first, 0)};
        };
        const auto [firstX, countX] = bounds(-lawn.position.x);
        const auto [firstZ, countZ] = bounds(-lawn.position.z);
        m_cells = static_cast<std::uint32_t>(countX) * static_cast<std::uint32_t>(countZ);
        // Part des brins d'un niveau : tous, puis 0,7 fois moins à chacun (le premier et le deuxième n'ont que leurs segments
        // de différents).
        const auto shareOf = [](std::uint32_t lod) { return std::pow(0.5f, 0.5f * static_cast<float>(lod > 0 ? lod - 1 : 0)); };
        // Places de chaque niveau : toutes les cases du disque où LawnChooseLod le prend, d'où qu'on regarde. Réservé pour les
        // réglages, pas pour les cases de cette image : la caméra qui avance n'agrandit rien. Marge : les mailles d'une
        // planète font jusqu'à 20 % de moins que leur moyenne, et une pente en porte davantage.
        const float fullDistance = std::clamp(c.fullDistance, 1.0f, 100.0f);
        std::array<std::array<std::uint32_t, 4>, Lods> places{};
        std::uint32_t instances = 0;
        for (std::uint32_t lod = 0; lod < Lods; ++lod) {
            const float reach = lod == 0 ? 5.0f : lod + 1 == Lods ? range : fullDistance * std::pow(1.25f / shareOf(lod + 1), 2.0f / 3.0f);
            const float radius = (1.25f * std::min(reach, range) + 5.0f) / patchSize + 2.0f;
            places[lod] = {instances, static_cast<std::uint32_t>(std::numbers::pi_v<float> * radius * radius), 0, 0};
            instances += places[lod][1];
        }
        if (auto reserved = ReserveInstances(instances, m_planet ? PlanetInstanceBytes : InstanceBytes); !reserved) {
            fail(reserved.error());
            return;
        }
        if (frame.instances != m_instances.get()) {
            frame.group->SetBuffer(InstanceWriteSlot, *m_instances);
            frame.group->SetBuffer(InstanceReadSlot, *m_instances);
            for (const std::unique_ptr<RHI::BindGroup>& page : frame.pages) {
                if (page) {
                    page->SetBuffer(InstanceWriteSlot, *m_instances);
                    page->SetBuffer(InstanceReadSlot, *m_instances);
                }
            }
            frame.instances = m_instances.get();
        }
        if (m_planet) {
            if (auto pages = PreparePages(frame); !pages) {
                fail(pages.error());
                return;
            }
        }

        LawnFrame data{};
        data.origin = {lawn.position.x, lawn.position.y, lawn.position.z, half};
        data.blade = {static_cast<float>(m_settings.blades), m_settings.height, m_settings.width, m_settings.disorder};
        data.distances = {fullDistance, range, std::max(c.windDistance, 0.0f), std::clamp(c.wind, 0.0f, 1.0f)};
        data.relief = {c.reliefHeight, 2.0f * std::numbers::pi_v<float> / std::max(c.reliefLength, 1.0f), m_planet ? 0.0f : std::clamp(c.bare, 0.0f, 1.0f),
                       std::clamp(c.dry, 0.0f, 1.0f)};
        data.green = ToArray(c.green);
        data.dry = ToArray(c.dryColor);
        data.earth = ToArray(c.earth);
        data.tuft = {m_settings.tuftBlades, m_settings.tuftRadius, patchSize, 0.0f};
        data.up = {lawn.up.x, lawn.up.y, lawn.up.z, 0.0f};
        data.cells = {firstX, firstZ, std::max(countX, 1), static_cast<std::int32_t>(m_cells)};
        data.counts = {m_settings.variants, 0, 0, 0};
        // Le premier niveau en 3 segments, puis tous les brins en 2, puis à chaque niveau 0,7 fois moins : une case ne
        // dessine jamais beaucoup plus de brins qu'elle n'en garde. Un seul segment sous un tiers des brins.
        data.places = places;
        for (std::uint32_t lod = 0; lod < Lods; ++lod) {
            const float share = shareOf(lod);
            const std::uint32_t segments = lod == 0 ? 3 : share > 0.36f ? 2 : 1;
            const auto blades = std::max(static_cast<std::uint32_t>(std::ceil(static_cast<float>(m_settings.blades) * share)), 1u);
            data.lods[lod] = {blades * IndicesPerBlade(segments), FirstIndex(segments), blades, segments};
        }
        frame.data->Write(&data, sizeof(data));
        m_active = m_planet ? !m_meshes.GetTileDraws().GetGrassBatches().empty() : m_cells > 0;
    }

    void LawnTestRenderer::Bind(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        m_meshes.BindScene(commands, frameIndex);
        commands.SetBindGroup(3, *m_frames[frameIndex].group);
    }

    void LawnTestRenderer::Compute(RHI::CommandList& commands, std::uint32_t frameIndex) {
        if (m_made != m_settings) {
            commands.BindPipeline(*m_makeBlades);
            Bind(commands, frameIndex);
            commands.Dispatch((m_settings.blades + CullGroup - 1) / CullGroup, m_settings.variants);
            m_made = m_settings;
        }
        commands.BindPipeline(*m_clear);
        Bind(commands, frameIndex);
        commands.Dispatch(1);
        commands.ComputeBarrier(RHI::ComputeReaders::Compute);
        if (m_planet) {
            commands.BindPipeline(*m_planetCull);
            m_meshes.BindScene(commands, frameIndex);
            // DrawParams::draw (Mesh.slang) : première commande du lot.
            std::array<std::uint32_t, PushConstantBytes / sizeof(std::uint32_t)> params{};
            for (const Planetology::PlanetTileDraws::Batch& batch : m_meshes.GetTileDraws().GetGrassBatches()) {
                params[DrawParam] = batch.first;
                commands.PushConstants(params.data(), PushConstantBytes);
                commands.SetBindGroup(3, *m_frames[frameIndex].pages[batch.page]);
                commands.Dispatch(TileGroups, batch.count);
            }
        } else {
            commands.BindPipeline(*m_cull);
            Bind(commands, frameIndex);
            commands.Dispatch((m_cells + CullGroup - 1) / CullGroup);
        }
        commands.ComputeBarrier(RHI::ComputeReaders::Draw);
        Frame& frame = m_frames[frameIndex];
        commands.CopyBuffer(*m_commands, 0, *frame.stats, 0, frame.stats->GetSize());
        frame.counted = true;
    }

    void LawnTestRenderer::DrawBlades(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        const bool direct = m_method == LawnTestMethod::Direct;
        const bool geometry = m_meshes.IsGroundGeometryOnly();
        commands.BindPipeline(m_planet   ? (geometry ? *m_planetGeometry : *m_planetBlades)
                              : geometry ? (direct ? *m_directGeometry : *m_storedGeometry) : (direct ? *m_direct : *m_stored));
        Bind(commands, frameIndex);
        commands.BindIndexBuffer(*m_bladeIndices);
        commands.DrawIndexedIndirect(*m_commands, 0, Lods);
    }

    void LawnTestRenderer::DrawGround(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        commands.BindPipeline(*m_ground);
        Bind(commands, frameIndex);
        commands.BindIndexBuffer(*m_groundIndices);
        commands.DrawIndexed(GroundIndices, 0);
    }
}
