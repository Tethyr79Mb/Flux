// Arbres semés par le GPU (computeTrees dans shaders/PlanetTrees.slang) : posés sur le relief de la référence du CPU
// (Terrain::GetHeight au détail le plus fin), droits, aux mêmes places d'une fois à l'autre, absents là où la pente
// les refuse, chacun d'une espèce de son biome (zones du relief, parts des espèces). Ignorés (réussis) sans GPU
// Vulkan 1.3, sauf avec FLUX_TESTS_GPU=1 (la CI, sur lavapipe). Le semis refait par le CPU pour la collision
// (Planetology::SowPlain) retrouve les mêmes arbres.
#include "Check.hpp"

#include "Flux/Planetology/Planet.hpp"
#include "Planetology/TreeSowing.hpp"
#include "Planetology/VegetationRenderer.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <initializer_list>
#include <utility>
#include <iterator>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <vector>

using namespace Flux;
using Planetology::VegetationRenderer;

namespace {
    using Planetology::VegetationSet;

    // Une espèce de tailles [minScale, maxScale].
    // Espacement d'1 m : chaque place de la grille peut avoir son arbre.
    VegetationSet::Species Species(float minScale, float maxScale, float maxSlope, float spacing = 1.0f) {
        return {{"a.glb", "a.glb", "a.glb"}, minScale, maxScale, maxSlope, 0.0f, 0.3f, 10.0f, spacing, {}, false};
    }

    // Un biome partout (zones, climat et altitude sans limite), de couverture et densité données ; ses espèces (une
    // variante chacune) et leurs parts. Bosquets de 20 m : beaucoup sur une plaine, les parts s'y retrouvent.
    // ranges : altitude (fraction du relief) et température ; humidity : humidité.
    void AddBiome(VegetationSet& set, std::array<float, 3> zones, float cover, float density,
                  std::initializer_list<std::pair<std::uint32_t, float>> species,
                  std::array<float, 4> ranges = {-10.0f, 10.0f, -1000.0f, 1000.0f}, std::array<float, 2> humidity = {-10.0f, 10.0f}) {
        std::array<std::uint32_t, 4> entries{};
        std::array<float, 4> shares{1.0f, 1.0f, 1.0f, 1.0f};
        float total = 0.0f;
        for (const auto& [index, share] : species) {
            total += share;
        }
        float sum = 0.0f;
        std::uint32_t used = 0;
        for (const auto& [index, share] : species) {
            sum += share;
            entries[used] = index | (1u << 8);
            shares[used] = sum / total;
            ++used;
        }
        for (std::uint32_t s = used; s < 4; ++s) {
            entries[s] = entries[used - 1];
            shares[s] = 1.0f;
        }
        set.biomes.push_back({{zones[0], zones[1], zones[2], cover}, ranges, {humidity[0], humidity[1], density, 1.0f}, {0.0f, 0.0f, 0.0f, 20.0f}});
        set.biomeSpecies.push_back(entries);
        set.biomeShares.push_back(shares);
        ++set.revision;
    }

    // Espèce d'un arbre semé, et s'il est du sous-bois (espèce + MaxSpecies).
    std::uint32_t SpeciesOf(const VegetationRenderer::Tree& tree) {
        return static_cast<std::uint32_t>(tree.speciesAngle / 8.0f) % VegetationRenderer::MaxSpecies;
    }

    bool IsUnderstory(const VegetationRenderer::Tree& tree) {
        return static_cast<std::uint32_t>(tree.speciesAngle / 8.0f) >= VegetationRenderer::MaxSpecies;
    }

    // Planète neuve à chaque semis : le renderer partagé oublie les plaines semées avant (autre relief, autres biomes).
    Entity NextPlanet() {
        static std::uint32_t next = 1;
        return static_cast<Entity>(next++);
    }

    // Sème les plaines `keys` (caméra au centre de la planète) et relit leurs arbres. Un seul renderer pour tout le
    // groupe : lavapipe compile le gros shader du semis au premier envoi de chaque pipeline (2 à 3 min sur les machines
    // lentes de la CI, puis 0,1 s par semis), un renderer par scénario le recompilait 14 fois.
    bool Sow(RHI::Device& device, VegetationRenderer& renderer, const Planetology::Terrain& terrain, const PlanetComponent& planet,
             const VegetationSet& biomes, std::span<const Planetology::TileKey> keys,
             std::vector<std::vector<VegetationRenderer::Tree>>& trees) {
        const auto start = std::chrono::steady_clock::now();
        std::vector<Planetology::PlanetRenderer::Plain> plains;
        for (const Planetology::TileKey key : keys) {
            plains.push_back({key, Planetology::GetTileBounds(terrain, key).origin, 0.0});
        }
        renderer.BeginFrame(0);
        renderer.SetPlanet(NextPlanet(), terrain, planet, VegetationComponent{}, biomes, Math::Quaternionf{}, plains);
        renderer.EndFrame(0, {{0.0f, 0.0f, -1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 1.0f, 1.0f}, {}, {}, {});
        CHECK(device.Submit([&](RHI::CommandList& commands) {
            renderer.Sow(commands, 0);
            renderer.Cull(commands, 0);
        }));
        std::printf("       semis de %zu plaine(s) : %.1f s\n", keys.size(),
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        trees.assign(keys.size(), {});
        for (std::size_t k = 0; k < keys.size(); ++k) {
            CHECK(renderer.ReadTrees(keys[k], trees[k]));
        }
        return true;
    }

    // Le semis du CPU (SowPlain) retrouve les arbres du GPU : mêmes places (à 5 cm), espèces, tailles et normales du sol. Seuls
    // quelques-uns au ras d'un seuil (plage, neige, pente, bord d'une forêt, d'un biome ou d'un bosquet) peuvent
    // manquer d'un côté, ou changer d'espèce ou de biome (taille) à la même place, le relief et la position du GPU
    // étant en float : 0,5 % au plus, comptés ensemble.
    bool SameAsCpu(const Planetology::Terrain& terrain, const PlanetComponent& planet, const VegetationSet& biomes,
                   std::span<const Planetology::TileKey> keys, const std::vector<std::vector<VegetationRenderer::Tree>>& gpu,
                   const char* name) {
        const auto start = std::chrono::steady_clock::now();
        const Planetology::SowSettings settings = Planetology::GetSowSettings(terrain, planet);
        std::vector<Planetology::SownTree> cpu;
        std::size_t total = 0;
        std::size_t missing = 0;
        for (std::size_t k = 0; k < keys.size(); ++k) {
            Planetology::SowPlain(terrain, settings, biomes, keys[k], cpu);
            const Math::Vector3d origin = Planetology::GetTileBounds(terrain, keys[k]).origin;
            std::vector<VegetationRenderer::Tree> sorted = gpu[k];
            std::ranges::sort(sorted, {}, [](const VegetationRenderer::Tree& t) { return t.position.x; });
            std::vector<bool> used(sorted.size(), false);
            std::size_t matched = 0;
            for (const Planetology::SownTree& tree : cpu) {
                const Math::Vector3d local = tree.position - origin;
                auto it = std::ranges::lower_bound(sorted, local.x - 0.05, {}, [](const VegetationRenderer::Tree& t) { return t.position.x; });
                for (; it != sorted.end() && it->position.x <= local.x + 0.05; ++it) {
                    const auto index = static_cast<std::size_t>(it - sorted.begin());
                    if (!used[index] && Math::Length(Math::Vector3d(it->position) - local) < 0.05) {
                        used[index] = true;
                        // Normale du sol : celle du test de pente des deux côtés (relief en float sur le GPU).
                        if (SpeciesOf(*it) == tree.species && IsUnderstory(*it) == tree.understory
                            && std::abs(it->scale - tree.scale) <= 1.0e-3f && Math::Dot(it->ground, tree.ground) > 0.999f) {
                            ++matched;
                        } else {
                            std::printf("  %s : arbre d'espèce %u, taille %.4f sur le GPU ; %u, %.4f sur le CPU\n", name,
                                        SpeciesOf(*it), it->scale, tree.species, tree.scale);
                        }
                        break;
                    }
                }
            }
            total += std::max(cpu.size(), sorted.size());
            missing += cpu.size() + sorted.size() - 2 * matched;
        }
        std::printf("  %s : %zu arbres, %zu d'un seul côté (CPU ou GPU) ou différents (CPU %.1f s)\n", name, total, missing,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
        if (static_cast<double>(missing) > 0.005 * static_cast<double>(total) + 2.0) {
            std::printf("ÉCHEC %s : trop d'arbres différents entre le CPU et le GPU\n", name);
            return false;
        }
        return true;
    }
}

bool RunVegetationGpuTests() {
    // Liste des imposteurs trop petite : la part gardée la remplit à KeepMargin, d'un coup ; elle tient compte de la
    // part déjà appliquée aux arbres comptés et ne remonte que doucement quand il y a de nouveau la place.
    {
        constexpr float margin = VegetationRenderer::KeepMargin;
        CHECK(VegetationRenderer::NextKeep(1.0f, 1.0f, 1000, 2000) == 1.0f);
        CHECK(std::abs(VegetationRenderer::NextKeep(1.0f, 1.0f, 4000, 2000) - 0.5f * margin) < 1.0e-6f);
        CHECK(std::abs(VegetationRenderer::NextKeep(0.45f, 0.5f, 2000, 2000) - 0.5f * margin) < 1.0e-6f);
        CHECK(std::abs(VegetationRenderer::NextKeep(0.5f, 0.5f, 100, 2000) - (0.5f + VegetationRenderer::KeepRecovery)) < 1.0e-6f);
        CHECK(VegetationRenderer::NextKeep(0.0f, 0.0f, 0, 2000) == VegetationRenderer::KeepRecovery);
    }

    auto device = RHI::Device::CreateHeadless();
    if (!device) {
        return GpuMissing("GPU", device.error().c_str());
    }
    auto sower = VegetationRenderer::Create(**device, RHI::MemoryType::Readback);
    CHECK(sower.has_value());

    // Partout chaud et humide, ni mer ni neige à portée : seuls les biomes, les forêts et la pente décident.
    PlanetComponent planet;
    planet.radius = 60000.0f;
    planet.relief = 800.0f;
    planet.seed = 5;
    planet.temperature = 25.0f;
    planet.poleTemperature = 25.0f;
    planet.humidity = 1.0f;
    planet.seaLevel = -200.0f;
    planet.snowLevel = 1000.0f;
    planet.rockLine = 1000.0f; // ni étage rocheux
    planet.rockSlope = 90.0f;  // ni roche des pentes
    VegetationSet everywhere;
    everywhere.species = {Species(0.7f, 1.3f, 90.0f)};
    // Couverture au-dessus de 1 : forêt partout, même sur les croupes sèches des vallons (ReliefForest les éclaircit).
    AddBiome(everywhere, {1.0f, 1.0f, 1.0f}, 1.5f, 1.0f, {{0, 1.0f}});
    const Planetology::Terrain terrain(planet);
    const std::uint32_t level = VegetationRenderer::GetPlainLevel(terrain);
    CHECK(level > 0 && level < terrain.GetMaxLevel());
    const std::vector<Planetology::TileKey> keys{Planetology::FindTile(Math::Normalize(Math::Vector3d{0.3, 0.8, -0.5}), level),
                                                 Planetology::FindTile(Math::Normalize(Math::Vector3d{-0.9, -0.2, 0.4}), level)};

    std::vector<std::vector<VegetationRenderer::Tree>> first;
    CHECK(Sow(**device, **sower, terrain, planet, everywhere, keys, first));
    CHECK(SameAsCpu(terrain, planet, everywhere, keys, first, "partout"));

    // Rivières (ErosionComponent) : pas d'arbre dans leur lit (Terrain::GetRiver) ; le CPU retrouve les mêmes arbres.
    {
        const ErosionComponent erosion;
        const auto rivers = Planetology::MakeTerrain(planet, nullptr, &erosion, true);
        CHECK(rivers && rivers->GetErosion() && rivers->GetRiverSettings().width > 0.0);
        const Planetology::ErosionMap& map = *rivers->GetErosion();
        std::vector<Planetology::TileKey> onRivers;
        for (std::uint32_t node = 0; node < map.GetNodeCount() && onRivers.size() < VegetationRenderer::MaxSownPerFrame; node += 101) {
            if (map.GetCanonical(node) == node && map.GetFlowDirection(node) != Planetology::ErosionMap::Outlet
                && map.GetFlow(node) >= 3.0f * static_cast<float>(rivers->GetRiverSettings().minFlow)) {
                onRivers.push_back(Planetology::FindTile(map.GetNodeDirection(node), level));
            }
        }
        CHECK(onRivers.size() == VegetationRenderer::MaxSownPerFrame);
        std::vector<std::vector<VegetationRenderer::Tree>> sown;
        CHECK(Sow(**device, **sower, *rivers, planet, everywhere, onRivers, sown));
        std::size_t trees = 0;
        std::size_t inBed = 0;
        for (std::size_t k = 0; k < onRivers.size(); ++k) {
            const Math::Vector3d origin = Planetology::GetTileBounds(*rivers, onRivers[k]).origin;
            for (const VegetationRenderer::Tree& tree : sown[k]) {
                inBed += rivers->GetRiver(Math::Normalize(origin + Math::Vector3d(tree.position))).bed > 0.5 ? 1u : 0u;
                ++trees;
            }
        }
        std::printf("  rivières : %zu arbres, %zu dans un lit\n", trees, inBed);
        CHECK(trees > 1000 && inBed == 0);
        CHECK(SameAsCpu(*rivers, planet, everywhere, onRivers, sown, "rivières"));
    }

    // Sous-bois : un second étage d'une autre espèce, plus petit, marqué ; le CPU le retrouve aussi (collision des jeunes
    // arbres). Les arbres, eux, ne changent pas.
    {
        VegetationSet underwood;
        underwood.species = {Species(0.7f, 1.3f, 90.0f, 12.0f), Species(1.0f, 1.0f, 90.0f)};
        AddBiome(underwood, {1.0f, 1.0f, 1.0f}, 1.0f, 1.0f, {{0, 1.0f}});
        underwood.biomes[0].soil[2] = 0.4f;
        underwood.biomes[0].soil[3] = 0.25f;
        underwood.understorySpecies = {{1u | (1u << 8), 1u | (1u << 8), 1u | (1u << 8), 1u | (1u << 8)}};
        underwood.understoryShares = {{1.0f, 1.0f, 1.0f, 1.0f}};
        std::vector<std::vector<VegetationRenderer::Tree>> sown;
        CHECK(Sow(**device, **sower, terrain, planet, underwood, keys, sown));
        std::size_t young = 0;
        std::size_t grown = 0;
        for (const std::vector<VegetationRenderer::Tree>& plain : sown) {
            for (const VegetationRenderer::Tree& tree : plain) {
                if (IsUnderstory(tree)) {
                    CHECK(SpeciesOf(tree) == 1 && tree.scale == 0.25f);
                    ++young;
                } else {
                    CHECK(SpeciesOf(tree) == 0);
                    ++grown;
                }
            }
        }
        CHECK(young > 200 && grown > 200);
        CHECK(SameAsCpu(terrain, planet, underwood, keys, sown, "sous-bois"));
    }

    // Listes de dessin : au loin, l'imposteur d'une espèce (une commande, un carré par arbre) à la place des primitives
    // de son modèle lointain ; une espèce sans imposteur garde son modèle lointain.
    {
        auto renderer = VegetationRenderer::Create(**device);
        CHECK(renderer.has_value());
        GpuModel detailed;
        detailed.primitives = {{0, 300, 0}, {300, 600, 1}};
        GpuModel simplified;
        simplified.primitives = {{0, 30, 0}};
        GpuModel distant;
        distant.primitives = {{0, 12, 0}, {12, 12, 1}};
        const std::array models{VegetationRenderer::Models{&detailed, &simplified, nullptr, 7},
                                VegetationRenderer::Models{&detailed, &simplified, &distant, 0}};
        const std::vector<Planetology::PlanetRenderer::Plain> plains{{keys[0], Planetology::GetTileBounds(terrain, keys[0]).origin, 0.0}};
        (*renderer)->BeginFrame(0);
        (*renderer)->SetPlanet(static_cast<Entity>(1), terrain, planet, VegetationComponent{}, everywhere, Math::Quaternionf{}, plains);
        (*renderer)->EndFrame(0, {{0.0f, 0.0f, -1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 1.0f, 1.0f}, {}, {}, models);
        const auto lastList = (*renderer)->GetDraws(VegetationRenderer::Far);
        CHECK(lastList.size() == 3);
        CHECK(lastList[0].impostor == 7 && lastList[0].model == &detailed);
        CHECK(lastList[1].impostor == 0 && lastList[1].model == &distant && lastList[2].model == &distant && lastList[2].primitive == 1);
        CHECK((*renderer)->GetDraws(VegetationRenderer::Near).size() == 4);
        CHECK((*renderer)->GetDraws(VegetationRenderer::Middle).size() == 2);
    }
    // Arbres cachés : derrière une pyramide de profondeur pleine du plan proche, aucun arbre en vue n'est dessiné ; chacun
    // de ceux que la caméra dessinait sans elle est compté caché. Caméra 300 m au-dessus d'une plaine, regard vers le
    // centre de la planète (-z du repère de la caméra, qui est celui de la planète).
    {
        const Planetology::TileKey key = Planetology::FindTile({0.0, 0.0, 1.0}, level);
        const Math::Vector3d origin = Planetology::GetTileBounds(terrain, key).origin;
        const Math::Vector3d camera = origin + Math::Normalize(origin) * 300.0;
        const std::vector<Planetology::PlanetRenderer::Plain> plains{{key, origin - camera, 0.0}};
        GpuModel detailed;
        detailed.primitives = {{0, 300, 0}};
        detailed.bounds = {{-3.0f, 0.0f, -3.0f}, {3.0f, 20.0f, 3.0f}};
        const std::array models{VegetationRenderer::Models{&detailed, &detailed, &detailed, 0}};
        // 64 x 64 pixels, niveaux de 32 x 32 à 1 x 1, tous à 1 (reverse-Z : le plan proche).
        OcclusionCulling::SourcePyramid pyramid;
        pyramid.size = {64, 64};
        std::uint32_t texels = 0;
        for (std::uint32_t side = 32; side >= 1; side /= 2) {
            pyramid.offsets[pyramid.levels++] = texels;
            texels += side * side;
        }
        auto buffer = (*device)->CreateBuffer({texels * sizeof(float), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
        CHECK(buffer.has_value());
        const std::vector<float> near(texels, 1.0f);
        (*buffer)->Write(near.data(), near.size() * sizeof(float));
        pyramid.buffer = buffer->get();
        const Math::Matrix4f projection = Math::Matrix4f::PerspectiveReverseZ(std::numbers::pi_v<float> / 2.0f, 1.0f, 0.1f);

        // Sans puis avec la pyramide : arbres des listes de la caméra, et cachés.
        const auto cull = [&](bool occlusion, VegetationRenderer::Stats& stats) {
            VegetationRenderer& renderer = **sower;
            const Entity planetEntity = NextPlanet();
            // Première image : la plaine est semée, ses arbres pas encore apparus (FadeTime) ; la seconde, une seconde
            // plus tard, les trie tous.
            const auto start = std::chrono::steady_clock::now();
            for (int image = 0; image < 2; ++image) {
                renderer.BeginFrame(0, start + std::chrono::seconds(image));
                renderer.SetPlanet(planetEntity, terrain, planet, VegetationComponent{}, everywhere, Math::Quaternionf{}, plains);
                if (occlusion) {
                    renderer.SetOcclusion(pyramid, projection, {});
                }
                renderer.EndFrame(0, {{0.0f, 0.0f, -1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, 1.0f, 1.0f}, {}, {}, models);
                CHECK((*device)->Submit([&](RHI::CommandList& commands) {
                    renderer.Sow(commands, 0);
                    renderer.Cull(commands, 0);
                }));
            }
            renderer.BeginFrame(0, start + std::chrono::seconds(2)); // relit les compteurs de la seconde
            stats = renderer.GetStats();
            return true;
        };
        const auto seen = [](const VegetationRenderer::Stats& stats) {
            return stats.trees[VegetationRenderer::Near] + stats.trees[VegetationRenderer::Middle] + stats.trees[VegetationRenderer::Far];
        };
        VegetationRenderer::Stats open;
        VegetationRenderer::Stats hidden;
        CHECK(cull(false, open));
        CHECK(cull(true, hidden));
        CHECK(open.hidden == 0);
        CHECK(seen(open) > 100);
        CHECK(hidden.hidden > 0 && hidden.hidden + seen(hidden) == seen(open));
        // Le bord de l'image peut garder quelques arbres (boîte en partie hors de l'image précédente), pas plus.
        CHECK(seen(hidden) * 10 < seen(open));
    }
    const std::uint32_t octaves = terrain.GetOctaves(terrain.GetMaxLevel());
    for (std::size_t k = 0; k < keys.size(); ++k) {
        // Forêt partout et densité 1 : presque toutes les places de la grille des arbres (sans sous-bois ici).
        CHECK(first[k].size() > Planetology::TreeGrid * Planetology::TreeGrid * 3 / 4);
        const Math::Vector3d origin = Planetology::GetTileBounds(terrain, keys[k]).origin;
        double worst = 0.0;
        for (const VegetationRenderer::Tree& tree : first[k]) {
            const Math::Vector3d local = origin + Math::Vector3d(tree.position);
            const Math::Vector3d direction = Math::Normalize(local);
            const double error = std::abs(Math::Length(local) - terrain.GetRadius() - terrain.GetHeight(direction, octaves));
            worst = std::max(worst, error);
            // Normale du sol : unitaire, et au plus de la pente permise loin du haut (radial).
            CHECK(std::abs(Math::Length(tree.ground) - 1.0f) < 1.0e-4f);
            CHECK(Math::Dot(Math::Vector3d(tree.ground), direction) > std::cos(everywhere.species[0].maxSlope * std::numbers::pi / 180.0) - 1.0e-4);
            CHECK(tree.scale >= 0.7f && tree.scale <= 1.3f);
            CHECK(SpeciesOf(tree) == 0 && tree.speciesAngle >= 0.0f && tree.speciesAngle < 6.3f);
        }
        // Le float de la position (à quelques centaines de mètres du point de référence) et celui du relief.
        if (worst > 0.01) {
            std::printf("ÉCHEC plaine %zu : arbre à %.3f m du sol\n", k, worst);
            return false;
        }
    }

    // Mêmes places et mêmes arbres une seconde fois (l'ordre, lui, dépend du GPU).
    std::vector<std::vector<VegetationRenderer::Tree>> second;
    CHECK(Sow(**device, **sower, terrain, planet, everywhere, keys, second));
    const auto byPlace = [](const VegetationRenderer::Tree& a, const VegetationRenderer::Tree& b) {
        return a.position.x != b.position.x ? a.position.x < b.position.x : a.position.z < b.position.z;
    };
    for (std::size_t k = 0; k < keys.size(); ++k) {
        CHECK(second[k].size() == first[k].size());
        std::ranges::sort(first[k], byPlace);
        std::ranges::sort(second[k], byPlace);
        for (std::size_t t = 0; t < first[k].size(); ++t) {
            CHECK(first[k][t].position == second[k][t].position && first[k][t].scale == second[k][t].scale
                  && first[k][t].speciesAngle == second[k][t].speciesAngle);
        }
    }

    // Aucune pente permise : plus aucun arbre ; forêts à moitié : moins d'arbres.
    VegetationSet flat = everywhere;
    flat.species[0].maxSlope = 0.0f;
    CHECK(Sow(**device, **sower, terrain, planet, flat, keys, second));
    CHECK(second[0].empty() && second[1].empty());
    VegetationSet half;
    half.species = everywhere.species;
    AddBiome(half, {1.0f, 1.0f, 1.0f}, 0.5f, 1.0f, {{0, 1.0f}});
    CHECK(Sow(**device, **sower, terrain, planet, half, keys, second));
    CHECK(second[0].size() + second[1].size() < first[0].size() + first[1].size());

    // Parts des espèces d'un biome : un quart de l'une, trois quarts de l'autre (de tailles différentes), par bosquets.
    // Les arbres au bord d'un bosquet de l'autre espèce sont écartés : l'espèce minoritaire, aux bosquets plus isolés,
    // en perd un peu plus. Presque chaque arbre a pour plus proche voisin un arbre de son espèce.
    VegetationSet mixed;
    mixed.species = {Species(0.7f, 1.3f, 90.0f), Species(2.0f, 3.0f, 90.0f)};
    AddBiome(mixed, {1.0f, 1.0f, 1.0f}, 1.0f, 1.0f, {{0, 1.0f}, {1, 3.0f}});
    CHECK(Sow(**device, **sower, terrain, planet, mixed, keys, second));
    CHECK(SameAsCpu(terrain, planet, mixed, keys, second, "deux espèces"));
    std::size_t total = 0;
    std::size_t large = 0;
    std::size_t together = 0;
    for (const auto& plain : second) {
        for (const VegetationRenderer::Tree& tree : plain) {
            ++total;
            const bool big = SpeciesOf(tree) == 1;
            large += big ? 1 : 0;
            CHECK(big ? tree.scale >= 2.0f && tree.scale <= 3.0f : tree.scale >= 0.7f && tree.scale <= 1.3f);
            double nearest = std::numeric_limits<double>::max();
            std::uint32_t neighbour = 0;
            for (const VegetationRenderer::Tree& other : plain) {
                const double distance = Math::Length(Math::Vector3d(other.position - tree.position));
                if (&other != &tree && distance < nearest) {
                    nearest = distance;
                    neighbour = SpeciesOf(other);
                }
            }
            together += neighbour == SpeciesOf(tree) ? 1 : 0;
        }
    }
    const double part = static_cast<double>(large) / static_cast<double>(std::max<std::size_t>(total, 1));
    CHECK(total > 1000 && part > 0.7 && part < 0.88);
    CHECK(static_cast<double>(together) > 0.95 * static_cast<double>(total));

    // Espacement par espèce (12 et 20 m), x 1,5 pour le biome : un arbre par bloc au plus, deux arbres d'une même
    // espèce jamais plus près que 40 % du côté de leur bloc (un peu moins : les cases rétrécissent vers les coins
    // de la face). Deux espèces : leurs blocs ne se voient pas, mais un arbre au bord du bosquet de l'autre est écarté.
    VegetationSet spaced;
    spaced.species = {Species(0.7f, 1.3f, 90.0f, 12.0f), Species(0.7f, 1.3f, 90.0f, 20.0f)};
    AddBiome(spaced, {1.0f, 1.0f, 1.0f}, 1.0f, 1.0f, {{0, 1.0f}, {1, 1.0f}});
    spaced.biomeSpacing = {1.5f};
    const Planetology::TreeBlocks blocks = Planetology::GetTreeBlocks(terrain, spaced);
    const double cell = 0.5 * std::numbers::pi * terrain.GetRadius() / std::ldexp(1.0, static_cast<int>(level)) / Planetology::TreeGrid;
    const std::array<std::uint32_t, 2> sides{blocks.sides[0] & 15u, blocks.sides[0] >> 4 & 15u};
    CHECK(sides[0] >= 2 && sides[1] > sides[0]);
    CHECK(Sow(**device, **sower, terrain, planet, spaced, keys, second));
    CHECK(SameAsCpu(terrain, planet, spaced, keys, second, "espacement"));
    for (std::size_t k = 0; k < keys.size(); ++k) {
        CHECK(!second[k].empty() && second[k].size() < first[k].size() / 3);
        for (std::size_t a = 0; a < second[k].size(); ++a) {
            for (std::size_t b = a + 1; b < second[k].size(); ++b) {
                const std::uint32_t species = SpeciesOf(second[k][a]);
                const std::uint32_t other = SpeciesOf(second[k][b]);
                const double distance = Math::Length(Math::Vector3d(second[k][a].position - second[k][b].position));
                CHECK(distance > (species == other ? 0.3 * sides[species] : 0.15 * (sides[species] + sides[other])) * cell);
            }
        }
    }

    // Zones du relief : un biome des montagnes, un des plaines, sur des plaines plus ou moins au pied d'une chaîne
    // (cherchées avec Terrain::Zones, sans collines). Chaque arbre est dans une zone de son biome, et chaque biome
    // prend sa part du sol : les montagnes m, les plaines (1 - m) de ce qui reste, 1 - m. Une même espèce, pour
    // qu'aucun arbre ne soit écarté au bord d'un bosquet ; celle des plaines 4 fois plus grande, pour les reconnaître.
    VegetationSet zoned;
    zoned.species = {Species(0.7f, 1.3f, 90.0f)};
    AddBiome(zoned, {0.0f, 0.0f, 1.0f}, 1.0f, 1.0f, {{0, 1.0f}});
    AddBiome(zoned, {1.0f, 0.0f, 0.0f}, 1.0f, 1.0f, {{0, 1.0f}});
    zoned.biomes[1].humidity[3] = 4.0f;
    constexpr std::array<std::array<double, 2>, 3> buckets{{{0.1, 0.3}, {0.4, 0.6}, {0.7, 0.9}}};
    std::vector<Planetology::TileKey> edges;
    std::vector<double> expected;
    for (const auto& [low, high] : buckets) {
        for (int i = 0; i < 8000; ++i) {
            const double a = i * 2.399963;
            const double y = 1.0 - (i + 0.5) / 4000.0;
            const double r = std::sqrt(1.0 - y * y);
            const Math::Vector3d direction{r * std::cos(a), y, r * std::sin(a)};
            Planetology::Terrain::Zones zones;
            terrain.GetHeight(direction, octaves, &zones);
            if (zones.mountains > low && zones.mountains < high && zones.hills < 0.02) {
                edges.push_back(Planetology::FindTile(direction, level));
                const double m = zones.mountains;
                expected.push_back(m / (m + (1.0 - m) * (1.0 - m)));
                break;
            }
        }
    }
    CHECK(edges.size() == buckets.size());
    CHECK(Sow(**device, **sower, terrain, planet, zoned, edges, second));
    CHECK(SameAsCpu(terrain, planet, zoned, edges, second, "zones"));
    for (std::size_t k = 0; k < edges.size(); ++k) {
        const Math::Vector3d origin = Planetology::GetTileBounds(terrain, edges[k]).origin;
        std::size_t mountain = 0;
        for (const VegetationRenderer::Tree& tree : second[k]) {
            Planetology::Terrain::Zones zones;
            terrain.GetHeight(Math::Normalize(origin + Math::Vector3d(tree.position)), octaves, &zones);
            const bool high = tree.scale < 2.0f;
            CHECK(SpeciesOf(tree) == 0);
            // Une zone de son biome : là où il ne prend rien, son poids est nul.
            CHECK(high ? zones.mountains > 0.0 : zones.mountains < 1.0);
            mountain += high ? 1 : 0;
        }
        CHECK(second[k].size() > 1000);
        // La zone change peu sur une plaine (quelques centaines de mètres) : sa valeur au point cherché suffit.
        const double share = static_cast<double>(mountain) / static_cast<double>(second[k].size());
        if (std::abs(share - expected[k]) > 0.1) {
            std::printf("ÉCHEC plaine %zu : %.2f d'arbres des montagnes, %.2f attendus\n", k, share, expected[k]);
            return false;
        }
    }

    // Une planète comme celle du jeu : océan, plages, neige, climat en bandes de latitude, forêts à moitié, des biomes
    // selon la température et l'humidité, des pentes refusées. Le semis du CPU suit celui du GPU sur toutes les plaines.
    PlanetComponent earth = planet;
    earth.temperature = 22.0f;
    earth.poleTemperature = -25.0f;
    earth.humidity = 0.4f;
    earth.ocean = true;
    earth.seaLevel = 0.0f;
    earth.beachHeight = 4.0f;
    earth.snowLevel = 55.0f;
    VegetationSet climates;
    climates.species = {Species(0.7f, 1.3f, 30.0f), Species(0.8f, 1.4f, 40.0f), Species(1.5f, 2.5f, 25.0f), Species(0.6f, 1.0f, 50.0f)};
    AddBiome(climates, {0.0f, 0.3f, 1.0f}, 0.6f, 0.7f, {{0, 1.0f}, {3, 1.0f}}, {0.2f, 0.9f, -1000.0f, 1000.0f});
    AddBiome(climates, {1.0f, 1.0f, 0.5f}, 0.4f, 0.6f, {{1, 1.0f}}, {-10.0f, 10.0f, -40.0f, 5.0f});
    AddBiome(climates, {1.0f, 1.0f, 1.0f}, 0.7f, 0.8f, {{2, 2.0f}, {0, 1.0f}}, {-10.0f, 10.0f, 5.0f, 45.0f}, {0.45f, 10.0f});
    AddBiome(climates, {1.0f, 1.0f, 1.0f}, 0.3f, 0.4f, {{3, 1.0f}}, {-10.0f, 10.0f, 5.0f, 45.0f}, {-10.0f, 0.45f});
    std::vector<Planetology::TileKey> world;
    for (int i = 0; i < 12; ++i) {
        const double a = i * 2.399963;
        const double y = 0.95 - 1.9 * (i + 0.5) / 12.0;
        const double r = std::sqrt(1.0 - y * y);
        world.push_back(Planetology::FindTile(Math::Vector3d{r * std::cos(a), y, r * std::sin(a)}, level));
    }
    // Par 4 : le renderer n'en sème pas plus par image (MaxSownPerFrame).
    second.clear();
    for (std::size_t start = 0; start < world.size(); start += VegetationRenderer::MaxSownPerFrame) {
        std::vector<std::vector<VegetationRenderer::Tree>> batch;
        const std::size_t count = std::min<std::size_t>(VegetationRenderer::MaxSownPerFrame, world.size() - start);
        CHECK(Sow(**device, **sower, terrain, earth, climates, std::span(world).subspan(start, count), batch));
        std::ranges::move(batch, std::back_inserter(second));
    }
    std::size_t sown = 0;
    for (const auto& plain : second) {
        sown += plain.size();
    }
    CHECK(sown > 2000);
    CHECK(SameAsCpu(terrain, earth, climates, world, second, "climats"));
    return true;
}
