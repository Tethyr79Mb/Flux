#include "Planetology/ErosionTestRenderer.hpp"

#include "Flux/Assets/LayeredMaterial.hpp"
#include "Flux/Core/Log.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace Flux::Planetology {
    ErosionTestRenderer::~ErosionTestRenderer() {
        // Les fils finissent leur calcul (jthread attend) avant que les modèles ne partent.
        for (auto& [entity, surface] : m_surfaces) {
            if (surface.worker.joinable()) {
                surface.worker.join();
            }
        }
    }

    ErosionTestRenderer::Key ErosionTestRenderer::MakeKey(const ErosionTestComponent& component,
                                                         const std::filesystem::path& assetsDirectory) {
        Key key;
        TileErosionSettings& s = key.settings;
        s.seed = static_cast<std::uint32_t>(std::max(component.seed, 0));
        s.tiles = static_cast<std::uint32_t>(std::clamp(component.tiles, 1, 16));
        s.tileCells = static_cast<std::uint32_t>(std::clamp(component.tileCells, 16, 512));
        // Au plus 2 048 mailles par côté (4 millions de points, environ 130 Mo de sommets et d'indices).
        while (s.tiles * s.tileCells > 2048 && s.tileCells > 16) {
            s.tileCells /= 2;
        }
        s.cellSize = std::max(component.cellSize, 0.25f);
        s.height = component.height;
        s.scale = component.scale;
        s.ridges = component.ridges;
        s.octaves = static_cast<std::uint32_t>(std::clamp(component.octaves, 1, 16));
        s.coarseCell = component.coarseCell;
        s.coarseDrops = component.coarseDrops;
        s.drops = component.drops;
        s.life = static_cast<std::uint32_t>(std::clamp(component.life, 1, 1024));
        s.inertia = component.inertia;
        s.capacity = component.capacity;
        s.erosion = component.erosion;
        s.deposition = component.deposition;
        s.evaporation = component.evaporation;
        s.radius = component.radius;
        s.seam = component.seam;
        s.overlap = component.overlap;
        s.filterDepth = component.filterDepth;
        s.filterSpacing = component.filterSpacing;
        s.filterOctaves = static_cast<std::uint32_t>(std::clamp(component.filterOctaves, 0, 8));
        s.motifs = static_cast<std::uint32_t>(std::clamp(component.motifs, 1, 16));
        s.motifCells = static_cast<std::uint32_t>(std::clamp(component.motifCells, 16, 1024));
        s.motifSlope = component.motifSlope;
        s.motifDrops = component.motifDrops;
        s.motifStrength = component.motifStrength;
        key.view = component.view;
        key.showTiles = component.showTiles;
        key.color = component.color;
        key.roughness = component.roughness;
        key.textured = component.textured && !assetsDirectory.empty();
        if (key.textured) {
            key.rockAngle = component.rockAngle;
            key.rockBlend = component.rockBlend;
            key.textureSize = std::max(component.textureSize, 0.25f);
            key.assets = assetsDirectory;
        }
        return key;
    }

    namespace {
        // Herbe partout, roche là où le dit le rouge du masque (pente, en degrés, lue sur les normales des sommets) :
        // les textures du sol des planètes, en matériau multicouche répété tous les textureSize mètres.
        void Texture(const ErosionTestRenderer::TextureJob& job, ModelData& data, std::uint32_t size, float extent) {
            const auto matter = [&](const char* name, const char* title, int maskChannel) {
                LayeredMaterialLayer layer;
                layer.name = title;
                const std::string folder = std::format("Textures/Sol/{}/{}", name, name);
                layer.colorImage = folder + "-couleur.jpg";
                layer.normalImage = folder + "-normales.jpg";
                layer.roughnessImage = folder + "-rugosite.jpg";
                layer.settings.metallic = 0.0f;
                layer.settings.tiling = extent / job.textureSize;
                layer.settings.maskChannel = maskChannel;
                layer.settings.sharpness = 2.0f;
                layer.settings.rotation = 180.0f; // comme les planètes : la roche répétée faisait des écailles
                return layer;
            };
            LayeredMaterial material;
            material.layers = {matter("herbe", "Herbe", -1), matter("roche", "Roche", 0)};
            ImageData mask;
            mask.size = {static_cast<int>(size), static_cast<int>(size)};
            mask.rgba.assign(static_cast<std::size_t>(size) * size * 4, 0);
            const float start = std::cos(std::clamp(job.rockAngle - 0.5f * job.rockBlend, 0.0f, 90.0f) * 0.0174532925f);
            const float end = std::cos(std::clamp(job.rockAngle + 0.5f * job.rockBlend, 0.0f, 90.0f) * 0.0174532925f);
            for (std::size_t k = 0; k < data.vertices.size(); ++k) {
                // Normale verticale (cos de la pente) : start (herbe) -> end (roche).
                const float up = data.vertices[k].normal.y;
                const float t = start > end ? std::clamp((start - up) / (start - end), 0.0f, 1.0f) : (up < start ? 1.0f : 0.0f);
                mask.rgba[k * 4] = static_cast<std::uint8_t>(t * t * (3.0f - 2.0f * t) * 255.0f + 0.5f);
                mask.rgba[k * 4 + 3] = 255;
            }
            ApplyLayeredMaterial(data, 0, material, job.assets, mask);
            ApplyLayeredMaterial(data, 1, material, job.assets, std::move(mask));
            data.materials[0].baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
            for (ModelMaterialLayer& layer : data.materials[1].layers) {
                layer.tint = {0.6f, 0.6f, 0.6f, 1.0f}; // damier des tuiles
            }
        }
    }

    // Dans le fil de calcul : relief, puis maillage (normales par différences centrées), centré sur l'entité.
    void ErosionTestRenderer::Compute(Job& job) {
        const auto start = std::chrono::steady_clock::now();
        const TileErosion erosion(job.key.settings);
        const std::vector<float> heights = erosion.Build(job.key.view);
        const std::uint32_t size = erosion.GetSize();
        const TileErosionSettings& s = erosion.GetSettings();
        const auto cell = static_cast<float>(s.cellSize);
        const float half = 0.5f * cell * static_cast<float>(size - 1);
        const auto at = [&](std::uint32_t i, std::uint32_t j) { return heights[static_cast<std::size_t>(j) * size + i]; };

        ModelData& data = job.data;
        data.vertices.resize(static_cast<std::size_t>(size) * size);
        float low = heights.empty() ? 0.0f : heights[0], high = low;
        for (std::uint32_t j = 0; j < size; ++j) {
            for (std::uint32_t i = 0; i < size; ++i) {
                const float h = at(i, j);
                low = std::min(low, h);
                high = std::max(high, h);
                const std::uint32_t i0 = i > 0 ? i - 1 : i, i1 = std::min(i + 1, size - 1);
                const std::uint32_t j0 = j > 0 ? j - 1 : j, j1 = std::min(j + 1, size - 1);
                const float dx = (at(i1, j) - at(i0, j)) / (cell * static_cast<float>(i1 - i0));
                const float dz = (at(i, j1) - at(i, j0)) / (cell * static_cast<float>(j1 - j0));
                const float length = std::sqrt(dx * dx + 1.0f + dz * dz);
                ModelVertex& vertex = data.vertices[static_cast<std::size_t>(j) * size + i];
                vertex.position = {static_cast<float>(i) * cell - half, h, static_cast<float>(j) * cell - half};
                vertex.normal = {-dx / length, 1.0f / length, -dz / length};
                vertex.uv = {static_cast<float>(i) / static_cast<float>(size - 1),
                             static_cast<float>(j) / static_cast<float>(size - 1)};
            }
        }
        data.bounds = {{-half, low, -half}, {half, high, half}};

        // Une primitive et un bloc par tuile ; damier de deux matériaux si showTiles.
        ModelMaterial light;
        light.name = "Érosion";
        light.metallic = 0.0f;
        light.roughness = std::clamp(job.key.roughness, 0.0f, 1.0f);
        light.baseColor = job.key.color;
        ModelMaterial dark = light;
        dark.name = "Érosion (tuile sombre)";
        dark.baseColor = {job.key.color.r * 0.6f, job.key.color.g * 0.6f, job.key.color.b * 0.6f, 1.0f};
        data.materials = {light, dark};
        if (job.key.textured) {
            Texture({job.key.rockAngle, job.key.rockBlend, job.key.textureSize, job.key.assets}, data, size,
                    cell * static_cast<float>(size - 1));
        }
        const std::uint32_t cells = s.tileCells;
        data.indices.reserve(static_cast<std::size_t>(size - 1) * (size - 1) * 6);
        for (std::uint32_t tileY = 0; tileY < s.tiles; ++tileY) {
            for (std::uint32_t tileX = 0; tileX < s.tiles; ++tileX) {
                const auto first = static_cast<std::uint32_t>(data.indices.size());
                Math::Box3f box{{1.0e30f, 1.0e30f, 1.0e30f}, {-1.0e30f, -1.0e30f, -1.0e30f}};
                for (std::uint32_t j = tileY * cells; j < (tileY + 1) * cells; ++j) {
                    for (std::uint32_t i = tileX * cells; i < (tileX + 1) * cells; ++i) {
                        const std::uint32_t a = j * size + i, b = a + size, c = a + 1, d = b + 1;
                        // Antihoraire vu d'en haut (+y).
                        data.indices.insert(data.indices.end(), {a, b, c, c, b, d});
                        for (const std::uint32_t corner : {a, d}) {
                            const Math::Vector3f p = data.vertices[corner].position;
                            box.min = {std::min(box.min.x, p.x), std::min(box.min.y, p.y), std::min(box.min.z, p.z)};
                            box.max = {std::max(box.max.x, p.x), std::max(box.max.y, p.y), std::max(box.max.z, p.z)};
                        }
                        const Math::Vector3f pb = data.vertices[b].position, pc = data.vertices[c].position;
                        box.min.y = std::min({box.min.y, pb.y, pc.y});
                        box.max.y = std::max({box.max.y, pb.y, pc.y});
                    }
                }
                const auto cluster = static_cast<std::uint32_t>(data.clusters.size());
                const std::uint32_t material = job.key.showTiles && (tileX + tileY) % 2 == 1 ? 1u : 0u;
                const auto count = static_cast<std::uint32_t>(data.indices.size()) - first;
                data.primitives.push_back({first, count, material, cluster});
                data.shadowPrimitives.push_back({first, count, material, cluster});
                data.clusters.push_back(box);
            }
        }
        job.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        job.done.store(true, std::memory_order_release);
    }

    void ErosionTestRenderer::Start(Surface& surface) {
        if (surface.worker.joinable()) {
            surface.worker.join();
        }
        surface.job = std::make_unique<Job>();
        surface.job->key = surface.key;
        surface.computed = true;
        surface.worker = std::jthread([job = surface.job.get()] { Compute(*job); });
    }

    const GpuModel* ErosionTestRenderer::Find(entt::entity entity, const ErosionTestComponent& component,
                                              const std::filesystem::path& assetsDirectory) {
        Surface& surface = m_surfaces[entity];
        surface.seen = true;
        const Key key = MakeKey(component, assetsDirectory);
        if (!surface.computed || !(key == surface.key)) {
            surface.key = key;
            surface.computed = false;
        }
        // Un envoi à la fois : le suivant attend que le précédent soit visible.
        if (surface.job && !surface.uploading && surface.job->done.load(std::memory_order_acquire)) {
            Job& job = *surface.job;
            const auto& s = job.key.settings;
            const std::uint32_t side = s.tiles * s.tileCells;
            auto uploaded = m_models.UploadGenerated(job.data, "érosion par tuile");
            if (uploaded) {
                surface.uploading = std::make_unique<GpuModel>(std::move(uploaded->model));
                surface.ticket = uploaded->ticket;
                Log::Info("Érosion par tuile : {} x {} mailles de {} m en {:.2f} s", side, side, s.cellSize, job.seconds);
            } else {
                Log::Error("Érosion par tuile : {}", uploaded.error());
            }
            surface.worker.join();
            surface.job.reset();
        }
        if (!surface.computed && !surface.job) {
            Start(surface);
        }
        if (surface.uploading && m_models.GetDevice().IsUploadReady(surface.ticket)) {
            if (surface.hasModel) {
                m_models.RetireGenerated(std::move(surface.model));
            }
            surface.model = std::move(*surface.uploading);
            surface.uploading.reset();
            surface.hasModel = true;
        }
        return surface.hasModel ? &surface.model : nullptr;
    }

    void ErosionTestRenderer::EndFrame() {
        for (auto it = m_surfaces.begin(); it != m_surfaces.end();) {
            Surface& surface = it->second;
            if (surface.seen) {
                surface.seen = false;
                ++it;
                continue;
            }
            if ((surface.job && !surface.job->done.load(std::memory_order_acquire))
                || (surface.uploading && !m_models.GetDevice().IsUploadReady(surface.ticket))) {
                ++it; // calcul ou envoi en cours : rendue à la fin
                continue;
            }
            if (surface.worker.joinable()) {
                surface.worker.join();
            }
            if (surface.uploading) {
                m_models.RetireGenerated(std::move(*surface.uploading));
            }
            if (surface.hasModel) {
                m_models.RetireGenerated(std::move(surface.model));
            }
            it = m_surfaces.erase(it);
        }
    }
}
