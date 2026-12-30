// Tuiles des planètes calculées par le GPU (shaders/PlanetTile.slang) comparées à la référence en double du CPU
// (Planetology::BuildTile) : mêmes sommets, normales et glissements, à quelques centimètres près. Ignorés (réussis) sur
// une machine sans GPU Vulkan 1.3, sauf avec FLUX_TESTS_GPU=1 (la CI, sur le GPU logiciel lavapipe).
#include "Check.hpp"

#include "Flux/Planetology/Planet.hpp"
#include "Planetology/PlanetRenderer.hpp"
#include "Planetology/PlanetTileCompute.hpp"
#include "Planetology/ReliefWetness.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <expected>
#include <format>
#include <string>
#include <cmath>
#include <numbers>
#include <utility>
#include <vector>

using namespace Flux;

namespace {
    // Sol sous une caméra qui tourne sur place (PlanetRenderer) : un enfant pas encore calculé qui entre dans le champ
    // ne remplace que son quart de la parente, pas toute la parente. Elle revenait pour une image jusque sous la caméra :
    // le sol clignotait, plus grossier, penché et sans arbres, à chaque mouvement de caméra au début du jeu. Le sol
    // proche hors du champ est calculé en avance (GroundAroundRange) : après un quart de tour, celui à 150 m dans la
    // nouvelle direction est déjà aussi fin qu'une fois tout calculé.
    bool CheckTurningCamera(RHI::Device& device) {
        auto created = Planetology::PlanetRenderer::Create(device);
        if (!created) {
            std::printf("ÉCHEC %s\n", created.error().c_str());
            return false;
        }
        Planetology::PlanetRenderer& renderer = **created;
        const PlanetComponent planet{.radius = 60000.0f, .relief = 800.0f, .seed = 5};
        const Planetology::Terrain terrain(planet);
        // Pas au centre de la face : c'est le coin commun de quatre tuiles à tous les niveaux.
        const Math::Vector3d up = Math::Normalize(Math::Vector3d{0.13, 1.0, 0.07});
        const double ground = planet.radius + terrain.GetHeight(up, terrain.GetOctaves(terrain.GetMaxLevel()));
        const Math::Vector3d position = up * -(ground + 2.0); // centre de la planète, relatif à la caméra
        const auto frame = [&](const Math::Vector3d& forward, std::vector<Planetology::PlanetRenderer::Tile>& tiles) {
            // Champ de 100° autour de `forward`.
            const auto inView = [&forward](const Math::Vector3f& center, float radius) {
                const double distance = Math::Length(Math::Vector3d(center));
                if (distance <= radius) {
                    return true;
                }
                const double angle = std::acos(std::clamp(Math::Dot(Math::Vector3d(center), forward) / distance, -1.0, 1.0));
                return angle - std::asin(std::min(static_cast<double>(radius) / distance, 1.0)) < 50.0 * std::numbers::pi / 180.0;
            };
            tiles.clear();
            renderer.BeginFrame(0);
            renderer.Collect(static_cast<Entity>(1), planet, nullptr, nullptr, position, Math::Quaternionf{}, inView, tiles);
            renderer.EndFrame(0);
            return device.Submit([&](RHI::CommandList& commands) { renderer.Compute(commands, 0); });
        };
        // Niveau le plus fin dessiné au point de direction `point` (entière ou quart).
        const auto drawnLevel = [](const std::vector<Planetology::PlanetRenderer::Tile>& tiles, const Math::Vector3d& point) {
            int level = -1;
            for (const Planetology::PlanetRenderer::Tile& tile : tiles) {
                if (Planetology::FindTile(point, tile.key.level) == tile.key) {
                    level = std::max(level, static_cast<int>(tile.key.level));
                }
            }
            return level;
        };
        std::vector<Planetology::PlanetRenderer::Tile> tiles;
        const auto settle = [&](const Math::Vector3d& forward) {
            for (int n = 0; n < 300; ++n) {
                if (!frame(forward, tiles)) {
                    return false;
                }
                if (n > 2 && renderer.GetPendingTileCount() == 0) {
                    break;
                }
            }
            return renderer.GetPendingTileCount() == 0;
        };

        const Math::Vector3d east{1.0, 0.0, 0.0};
        const Math::Vector3d north{0.0, 0.0, 1.0};
        const Math::Vector3d nearby = Math::Normalize(up * ground + north * 150.0);
        CHECK(settle(east));
        const int settled = drawnLevel(tiles, up);
        CHECK(settled >= 10);
        // Un quart de tour : le sol sous la caméra et celui proche dans la nouvelle direction étaient déjà calculés.
        CHECK(frame(north, tiles));
        const int turned = drawnLevel(tiles, up);
        const int turnedNear = drawnLevel(tiles, nearby);
        if (turned != settled) {
            std::printf("ÉCHEC sol sous la caméra au niveau %d après un quart de tour (%d avant)\n", turned, settled);
            return false;
        }
        CHECK(settle(north));
        const int settledNear = drawnLevel(tiles, nearby);
        if (turnedNear != settledNear) {
            std::printf("ÉCHEC sol à 150 m au niveau %d juste après un quart de tour (%d une fois calculé)\n", turnedNear, settledNear);
            return false;
        }
        return true;
    }

    // Caméra qui file au ras du sol (vaisseau) : le sol devant elle est calculé en avance (PlanetRenderer::LookAhead),
    // plus fin qu'à la même place sans vitesse, mais dessiné comme sans vitesse : sinon le détail retombe d'un coup à
    // l'arrêt. Sans vitesse (images à plus d'une demi-seconde d'écart), rien d'avance.
    bool CheckMovingCamera(RHI::Device& device) {
        const PlanetComponent planet{.radius = 60000.0f, .relief = 800.0f, .seed = 5};
        const Planetology::Terrain terrain(planet);
        const Math::Vector3d start = Math::Normalize(Math::Vector3d{0.13, 1.0, 0.07});
        const Math::Vector3d east = Math::Normalize(Math::Cross(start, Math::Vector3d{0.0, 0.0, 1.0}));
        const double altitude = planet.radius + terrain.GetHeight(start, terrain.GetOctaves(terrain.GetMaxLevel())) + 300.0;
        // Direction du centre de la planète vers la caméra après `meters` le long du sol vers `east`.
        const auto along = [&](double meters) {
            const double angle = meters / planet.radius;
            return start * std::cos(angle) + east * std::sin(angle);
        };
        constexpr double Speed = 3000.0; // m/s
        constexpr int Frames = 40;
        struct Ahead
        {
            int drawn;  // niveau dessiné 4 km devant
            bool ready; // la tuile deux niveaux plus fine, là, est calculée
            bool crowded; // plus de tuiles demandées en une image que le GPU n'en calcule
        };
        const auto run = [&](std::chrono::duration<double> step) -> std::expected<Ahead, std::string> {
            auto created = Planetology::PlanetRenderer::Create(device);
            if (!created) {
                return std::unexpected(created.error());
            }
            Planetology::PlanetRenderer& renderer = **created;
            const auto inView = [&](const Math::Vector3f& center, float radius) {
                const double distance = Math::Length(Math::Vector3d(center));
                if (distance <= radius) {
                    return true;
                }
                const double angle = std::acos(std::clamp(Math::Dot(Math::Vector3d(center), east) / distance, -1.0, 1.0));
                return angle - std::asin(std::min(static_cast<double>(radius) / distance, 1.0)) < 60.0 * std::numbers::pi / 180.0;
            };
            std::vector<Planetology::PlanetRenderer::Tile> tiles;
            auto time = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
            std::uint32_t scheduled = 0;
            bool crowded = false;
            for (int n = 0; n < 200 + Frames; ++n) {
                // Immobile jusqu'à ce que le sol soit prêt, puis en route.
                const int moving = std::max(n - 200, 0);
                const Math::Vector3d position = along(Speed * moving / 60.0) * -altitude;
                time += std::chrono::duration_cast<std::chrono::steady_clock::duration>(moving > 0 ? step : std::chrono::duration<double>(1.0 / 60.0));
                tiles.clear();
                renderer.BeginFrame(0, time);
                renderer.Collect(static_cast<Entity>(1), planet, nullptr, nullptr, position, Math::Quaternionf{}, inView, tiles);
                renderer.EndFrame(0);
                if (!device.Submit([&](RHI::CommandList& commands) { renderer.Compute(commands, 0); })) {
                    return std::unexpected(std::string("envoi au GPU"));
                }
                // Image pleine : aucune case prise en trop. La tuile refusée en prenait une ; les cases toutes prises
                // (après quelques sauts de la caméra), elle en réclamait au-delà du maximum (« trop de tuiles »).
                scheduled += renderer.GetScheduledTileCount();
                crowded = crowded || renderer.GetPendingTileCount() > Planetology::PlanetTileCompute::MaxTilesPerFrame;
                if (renderer.GetTiles().GetTileCount() > scheduled) {
                    return std::unexpected(std::format("{} cases prises pour {} tuiles calculées", renderer.GetTiles().GetTileCount(), scheduled));
                }
            }
            // Le sol 4 km devant la caméra.
            const Math::Vector3d ahead = along(Speed * Frames / 60.0 + 4000.0);
            int level = -1;
            for (const Planetology::PlanetRenderer::Tile& tile : tiles) {
                if (Planetology::FindTile(ahead, tile.key.level) == tile.key) {
                    level = std::max(level, static_cast<int>(tile.key.level));
                }
            }
            if (level < 0) {
                return std::unexpected(std::string("sol 4 km devant non dessiné"));
            }
            return Ahead{level, renderer.IsTileReady(static_cast<Entity>(1), Planetology::FindTile(ahead, static_cast<std::uint32_t>(level) + 2u)),
                         crowded};
        };
        const auto flying = run(std::chrono::duration<double>(1.0 / 60.0));
        const auto jumping = run(std::chrono::duration<double>(1.0));
        if (!flying || !jumping) {
            std::printf("ÉCHEC %s\n", (!flying ? flying.error() : jumping.error()).c_str());
            return false;
        }
        if (!flying->crowded) {
            std::printf("ÉCHEC jamais plus de tuiles demandées que l'image n'en calcule : le cas de l'image pleine n'est pas vérifié\n");
            return false;
        }
        if (flying->drawn != jumping->drawn || !flying->ready || jumping->ready) {
            std::printf("ÉCHEC sol 4 km devant dessiné au niveau %d en vol, %d sans vitesse ; plus fin calculé : %s en vol, %s sans vitesse\n",
                        flying->drawn, jumping->drawn, flying->ready ? "oui" : "non", jumping->ready ? "oui" : "non");
            return false;
        }
        return true;
    }

    // Caméra 5 m sous une mer profonde, qui regarde vers le haut : le fond est derrière elle, mais la surface au-dessus
    // d'elle, dessinée avec les tuiles de ce fond, doit l'être partout dans le champ (sinon des trous carrés, bleu nuit).
    bool CheckSeaFromBelow(RHI::Device& device) {
        auto created = Planetology::PlanetRenderer::Create(device);
        CHECK(created.has_value());
        Planetology::PlanetRenderer& renderer = **created;
        PlanetComponent planet{.radius = 60000.0f, .relief = 800.0f, .seed = 5};
        planet.ocean = true;
        planet.seaLevel = 100.0f; // au-dessus de tout le relief ordinaire : des centaines de mètres d'eau
        const double sea = Planetology::PlanetRenderer::GetSeaRadius(planet);
        const Math::Vector3d up = Math::Normalize(Math::Vector3d{0.13, 1.0, 0.07});
        const Math::Vector3d east = Math::Normalize(Math::Cross(up, Math::Vector3d{0.0, 0.0, 1.0}));
        const Math::Vector3d north = Math::Cross(east, up);
        const Math::Vector3d position = up * -(sea - 5.0);
        // Champ de 80° autour de la verticale.
        const double half = 40.0 * std::numbers::pi / 180.0;
        const auto inView = [&](const Math::Vector3f& center, float radius) {
            const double distance = Math::Length(Math::Vector3d(center));
            if (distance <= radius) {
                return true;
            }
            const double angle = std::acos(std::clamp(Math::Dot(Math::Vector3d(center), up) / distance, -1.0, 1.0));
            return angle - std::asin(std::min(static_cast<double>(radius) / distance, 1.0)) < half;
        };
        // Avec les ombres (le reste du sol hors du champ écarté) et sans.
        const Planetology::PlanetRenderer::ViewTest noShadow = [](const Math::Vector3f&, float) { return false; };
        for (const Planetology::PlanetRenderer::ViewTest* castsShadow : {static_cast<const Planetology::PlanetRenderer::ViewTest*>(nullptr), &noShadow}) {
            std::vector<Planetology::PlanetRenderer::Tile> tiles;
            for (int n = 0; n < 300; ++n) {
                tiles.clear();
                renderer.BeginFrame(0);
                renderer.Collect(static_cast<Entity>(1), planet, nullptr, nullptr, position, Math::Quaternionf{}, inView, tiles,
                                 nullptr, 0, 0.0, castsShadow);
                renderer.EndFrame(0);
                CHECK(device.Submit([&](RHI::CommandList& commands) { renderer.Compute(commands, 0); }));
                if (n > 2 && renderer.GetPendingTileCount() == 0) {
                    break;
                }
            }
            CHECK(renderer.GetPendingTileCount() == 0);
            const double reach = 5.0 * std::tan(0.95 * half);
            for (const Math::Vector3d& side : {Math::Vector3d{}, east * reach, east * -reach, north * reach, north * -reach}) {
                const Math::Vector3d point = Math::Normalize(up * sea + side);
                if (!std::ranges::any_of(tiles, [&](const Planetology::PlanetRenderer::Tile& tile) {
                        return Planetology::FindTile(point, tile.key.level) == tile.key;
                    })) {
                    std::printf("ÉCHEC surface de la mer absente au-dessus de la caméra (%zu tuiles)\n", tiles.size());
                    return false;
                }
            }
        }
        return true;
    }

    // Cases toutes prises (la caméra a parcouru la planète), puis la forme change (réglage de l'inspecteur, carte
    // d'érosion arrivée) : toutes les tuiles sont rendues d'un coup, mais le GPU les lit encore quelques images. Les
    // racines de la nouvelle forme attendaient ces cases, et l'éditeur affichait « trop de tuiles de planète ».
    bool CheckFullPoolReshaped(RHI::Device& device) {
        PlanetComponent planet{.radius = 60000.0f, .relief = 800.0f, .seed = 7};
        const Planetology::Terrain terrain(planet);
        auto created = Planetology::PlanetRenderer::Create(device);
        CHECK(created.has_value());
        Planetology::PlanetRenderer& renderer = **created;
        renderer.SetGroundDetail(GroundDetail::Ultra);
        const auto everywhere = [](const Math::Vector3f&, float) { return true; };
        std::vector<Planetology::PlanetRenderer::Tile> tiles;
        auto time = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
        Math::Vector3d camera{};
        const auto frame = [&]() {
            tiles.clear();
            time += std::chrono::seconds(1); // sans vitesse : pas de sol demandé en avance
            renderer.BeginFrame(0, time);
            renderer.Collect(static_cast<Entity>(1), planet, nullptr, nullptr, -camera, Math::Quaternionf{}, everywhere, tiles);
            renderer.EndFrame(0);
            return device.Submit([&](RHI::CommandList& commands) { renderer.Compute(commands, 0); });
        };
        constexpr std::uint32_t Capacity = Planetology::PlanetTileCompute::MaxPages * Planetology::PlanetTileCompute::TilesPerPage;
        // Sauts de la caméra à 30 m du sol, d'un point à l'autre, jusqu'à ce que toutes les cases soient prises.
        int n = 0;
        for (; n < 4000 && renderer.GetTiles().GetTileCount() < Capacity; ++n) {
            if (n % 40 == 0) {
                const double a = 0.7 * n / 40.0;
                const Math::Vector3d direction = Math::Normalize(Math::Vector3d{std::cos(a), std::sin(1.3 * a), std::sin(a)});
                camera = direction * (planet.radius + terrain.GetHeight(direction, terrain.GetOctaves(terrain.GetMaxLevel())) + 30.0);
            }
            CHECK(frame());
        }
        if (renderer.GetTiles().GetTileCount() < Capacity) {
            std::printf("ÉCHEC %u cases prises sur %u après %d images : le cas des cases pleines n'est pas vérifié\n",
                        renderer.GetTiles().GetTileCount(), Capacity, n);
            return false;
        }
        CHECK(!renderer.HasRunOutOfTiles());
        planet.relief += 50.0f;
        for (int k = 0; k < 10; ++k) {
            CHECK(frame());
        }
        if (renderer.HasRunOutOfTiles()) {
            std::printf("ÉCHEC « trop de tuiles de planète » quand la forme change, cases toutes prises\n");
            return false;
        }
        for (std::uint8_t face = 0; face < 6; ++face) {
            CHECK(renderer.IsTileReady(static_cast<Entity>(1), {face, 0, 0, 0}));
        }
        return true;
    }

    struct Case
    {
        const Planetology::Terrain* terrain;
        Planetology::TileKey key;
    };
}

namespace {
// Les boîtes des paquets des mesh shaders (PlanetMesh.slang) contiennent chacun de leurs sommets, dans les deux formes
// du glissement, jupes comprises : sinon un morceau de sol visible serait écarté. Au demi-pas près des sommets compacts
// (TileVertex.hpp) : les boîtes viennent des positions d'avant, l'écart est bien plus petit qu'un pixel.
bool CheckMeshlets(const Planetology::PlanetTileCompute& compute, std::uint32_t tile, const std::vector<ModelVertex>& vertices,
                   const std::vector<Planetology::MorphVertex>& morph) {
    using namespace Planetology;
    std::array<PlanetTileCompute::Meshlet, TileMeshletCount> meshlets{};
    compute.ReadMeshlets(tile, meshlets.data());
    const TileBox tileBox = compute.ReadBox(tile);
    const auto inside = [&](const PlanetTileCompute::Meshlet& box, std::uint32_t v) {
        for (const Math::Vector3f p : {vertices[v].position, vertices[v].position + morph[v].offset}) {
            for (int axis = 0; axis < 3; ++axis) {
                const float value = axis == 0 ? p.x : axis == 1 ? p.y : p.z;
                const float step = axis == 0 ? tileBox.step.x : axis == 1 ? tileBox.step.y : tileBox.step.z;
                const float margin = 1.0e-4f * (1.0f + std::abs(value)) + 0.5f * (step + tileBox.morphStep);
                if (value < box.low[axis] - margin || value > box.high[axis] + margin) {
                    std::printf("ÉCHEC sommet %u hors de la boîte de son paquet : %.5f m, permis %.5f m\n", v,
                                std::max(box.low[axis] - value, value - box.high[axis]), margin);
                    return false;
                }
            }
        }
        return true;
    };
    for (std::uint32_t my = 0; my < TileMeshletSide; ++my) {
        for (std::uint32_t mx = 0; mx < TileMeshletSide; ++mx) {
            const PlanetTileCompute::Meshlet& box = meshlets[my * TileMeshletSide + mx];
            for (std::uint32_t j = my * TileMeshletQuads; j <= (my + 1) * TileMeshletQuads; ++j) {
                for (std::uint32_t i = mx * TileMeshletQuads; i <= (mx + 1) * TileMeshletQuads; ++i) {
                    if (!inside(box, j * TileSide + i)) {
                        return false;
                    }
                    // Jupes, dans l'ordre de BuildTile : bas, droite, haut, gauche.
                    const std::uint32_t skirts = TileSide * TileSide;
                    if ((j == 0 && !inside(box, skirts + i)) || (i == TileQuads && !inside(box, skirts + TileSide + j))
                        || (j == TileQuads && !inside(box, skirts + 2 * TileSide + (TileQuads - i)))
                        || (i == 0 && !inside(box, skirts + 3 * TileSide + (TileQuads - j)))) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}
}

bool RunPlanetGpuTests() {
    auto device = RHI::Device::CreateHeadless();
    if (!device) {
        return GpuMissing("GPU", device.error().c_str());
    }
    auto compute = Planetology::PlanetTileCompute::Create(**device, RHI::MemoryType::Readback);
    if (!compute) {
        std::printf("ÉCHEC %s\n", compute.error().c_str());
        return false;
    }

    // Une petite planète (celle des scènes de test), une grande aux montagnes de 20 km (couches décalées de 4 octaves)
    // et une de la taille de la Terre (décalées de 9) ; à chacune une racine, une tuile moyenne et une tuile du niveau
    // le plus fin, ailleurs sur une autre face.
    const Planetology::Terrain small(60000.0, 800.0, 5);
    // La grande planète a tous les réglages de la forme loin de leur valeur par défaut (le GPU les lit dans
    // TileInputs::shape), continents de 300 km compris (décalés de 2 octaves). Ravines et déformation sous 1 : l'écart
    // des floats du GPU grandit avec elles (la rugosité n'y change presque rien). À x 1,15 toutes deux, une tuile de
    // niveau 6 s'écartait de 0,165 m (permis 0,152 m) ; à x 1,8 et x 1,7, de 0,37 m.
    const Planetology::Terrain large(200000.0, 4500.0, 7,
                                     Planetology::ReliefShape{.mountainWidth = 20000.0, .zoneWidth = 420000.0,
                                                              .continentWidth = 300000.0, .mountainShare = 1.3, .hillShare = 1.3,
                                                              .hillHeight = 1.15, .peakDensity = 0.7, .plainRoughness = 1.1,
                                                              .reliefRoughness = 1.1, .gullies = 0.85, .erosion = 0.8, .warp = 0.85});
    const Planetology::Terrain earth(6.37e6, 8000.0, 42, 20000.0, 420000.0);
    CHECK(small.GetScaleShift() == 0 && large.GetScaleShift() == 4 && earth.GetScaleShift() == 9);
    CHECK(large.GetZoneShift() == 0 && earth.GetZoneShift() == 5); // zones, déformations et détail décalés de 5 sur la Terre
    CHECK(large.GetContinentShift() == 2);
    // Une lune au relief faible criblée de cratères (TileInputs::shape[3] et [4]), réglages loin des défauts : trois
    // réseaux par taille, grands cratères complexes (fond plat, pic central), petits de 4 m.
    const Planetology::Terrain moon(50000.0, 300.0, 9,
                                    Planetology::ReliefShape{.craters = {.density = 2.3, .maxRadius = 4000.0, .minRadius = 4.0,
                                                                         .smallShare = 1.2, .depth = 0.18, .rimHeight = 0.05,
                                                                         .wear = 0.6, .complexRadius = 1500.0}});
    CHECK(moon.GetCraterOctaves() == 10 && moon.GetCraterShift() == 5);
    // La petite planète creusée par sa carte d'érosion (TileInputs::carve), avec la mer, ses rivières
    // (TileInputs::river) et ses lacs (TileInputs::lake).
    Planetology::ErosionSettings valleys;
    valleys.sea = true;
    valleys.seaHeight = -0.1 * small.GetRelief();
    const Planetology::Terrain eroded = [&] {
        Planetology::Terrain terrain(60000.0, 800.0, 5, Planetology::ReliefShape{.eroded = true, .valleys = valleys, .riverWidth = 60.0, .lakes = true});
        terrain.SetErosion(std::make_shared<const Planetology::ErosionMap>(Planetology::ErosionMap::Build(small, valleys)));
        return terrain;
    }();
    CHECK(eroded.GetErosion() && eroded.GetErosionDepth() > 0.0 && eroded.GetRiverSettings().width > 0.0);
    // Paysages par région (TileInputs::shape[6] et [7]), réglages loin des défauts : plateaux à falaises et vallons.
    const Planetology::Terrain regions(200000.0, 2500.0, 11,
                                       Planetology::ReliefShape{.landscapes = 0.9, .landscapeWidth = 90000.0, .mesaHeight = 260.0,
                                                                .mesaWidth = 12000.0, .valeHeight = 130.0, .valeWidth = 6000.0});
    std::vector<Case> cases;
    for (const Planetology::Terrain* terrain : {&small, &large, &earth, &moon, &eroded, &regions}) {
        const std::uint32_t max = terrain->GetMaxLevel();
        const std::uint32_t middle = max / 2;
        cases.push_back({terrain, {0, 0, 0, 0}});
        cases.push_back({terrain, {3, static_cast<std::uint8_t>(middle), (1u << middle) / 3u, (1u << middle) / 2u}});
        cases.push_back({terrain, {4, static_cast<std::uint8_t>(max), (1u << max) / 3u, (1u << max) / 5u}});
        cases.push_back({terrain, {5, static_cast<std::uint8_t>(max), (1u << max) - 1u, 7u}});
        // Au plus haut d'un échantillon de directions : dans une chaîne de montagnes, où les sommets, les ravines et la
        // déformation comptent toutes.
        Math::Vector3d peak{0.0, 1.0, 0.0};
        double highest = -1.0e30;
        for (int k = 0; k < 2000; ++k) {
            const double z = 1.0 - 2.0 * (k + 0.5) / 2000.0;
            const double r = std::sqrt(1.0 - z * z);
            const Math::Vector3d direction{r * std::cos(2.39996 * k), z, r * std::sin(2.39996 * k)};
            if (const double height = terrain->GetHeight(direction, 8); height > highest) {
                highest = height;
                peak = direction;
            }
        }
        cases.push_back({terrain, Planetology::FindTile(peak, middle)});
        cases.push_back({terrain, Planetology::FindTile(peak, max)});
        if (terrain->GetCraterOctaves() > 0) {
            // Au fond d'un cratère, et sur une paroi (entre le fond et le rebord) au détail le plus fin.
            Math::Vector3d bottom{0.0, 1.0, 0.0};
            double lowest = 1.0e30;
            for (int k = 0; k < 2000; ++k) {
                const double z = 1.0 - 2.0 * (k + 0.5) / 2000.0;
                const double r = std::sqrt(1.0 - z * z);
                const Math::Vector3d direction{r * std::cos(2.39996 * k), z, r * std::sin(2.39996 * k)};
                if (const double height = terrain->GetHeight(direction, terrain->GetOctaves(middle)); height < lowest) {
                    lowest = height;
                    bottom = direction;
                }
            }
            cases.push_back({terrain, Planetology::FindTile(bottom, middle)});
            cases.push_back({terrain, Planetology::FindTile(bottom, max)});
            cases.push_back({terrain, Planetology::FindTile(Math::Normalize(bottom + Math::Vector3d{0.03, 0.0, 0.0}), max)});
        }
        if (const Planetology::ErosionMap* map = terrain->GetErosion()) {
            // Au plus creusé de la carte, au niveau de ses points, plus fin, et au plus fin ; et contre la couture de
            // deux faces (les rangées hors de la face y sont prises sur la voisine).
            std::uint32_t deepest = 0;
            for (std::uint32_t node = 0; node < map->GetNodeCount(); ++node) {
                deepest = map->GetCarve(node) < map->GetCarve(deepest) ? node : deepest;
            }
            const Math::Vector3d river = map->GetNodeDirection(deepest);
            CHECK(map->GetCarve(deepest) < -10.0f);
            cases.push_back({terrain, Planetology::FindTile(river, map->GetLevel())});
            cases.push_back({terrain, Planetology::FindTile(river, map->GetLevel() + 3)});
            cases.push_back({terrain, Planetology::FindTile(river, max)});
            // Sur le lit d'une rivière (un point d'où part un gros débit), au niveau des sommets de ~6 m.
            std::uint32_t biggest = 0;
            for (std::uint32_t node = 0; node < map->GetNodeCount(); ++node) {
                if (map->GetFlowDirection(node) != Planetology::ErosionMap::Outlet && map->GetFlow(node) > map->GetFlow(biggest)
                    && map->GetFlow(node) < 0.5f * static_cast<float>(terrain->GetRiverSettings().fullFlow)) {
                    biggest = node;
                }
            }
            CHECK(terrain->GetRiver(map->GetNodeDirection(biggest)).depth > 0.4);
            cases.push_back({terrain, Planetology::FindTile(map->GetNodeDirection(biggest), max - 2)});
            const std::uint32_t edge = map->GetLevel() + 1;
            cases.push_back({terrain, {1, static_cast<std::uint8_t>(edge), (1u << edge) - 1u, (1u << edge) / 3u}});
            // Sur le lac le plus profond, au niveau des points de la carte et au plus fin (sa rive).
            std::uint32_t lake = 0;
            double lakeDepth = 0.0;
            for (std::uint32_t node = 0; node < map->GetNodeCount(); ++node) {
                const double level = map->GetLakeLevel(node);
                const double depth = level - terrain->GetHeight(map->GetNodeDirection(node), 8);
                if (level != Planetology::ErosionMap::NoLake && depth > lakeDepth) {
                    lake = node;
                    lakeDepth = depth;
                }
            }
            CHECK(lakeDepth > 2.0);
            cases.push_back({terrain, Planetology::FindTile(map->GetNodeDirection(lake), map->GetLevel())});
            cases.push_back({terrain, Planetology::FindTile(map->GetNodeDirection(lake), max - 3)});
        }
    }

    // Toutes dans la même page : chacune doit écrire dans sa case.
    std::vector<std::uint32_t> tiles;
    for (const Case& c : cases) {
        auto tile = (*compute)->CreateTile();
        CHECK(tile.has_value());
        CHECK((*compute)->Add(0, *c.terrain, c.key, *tile));
        tiles.push_back(*tile);
    }
    CHECK((*device)->Submit([&](RHI::CommandList& commands) { (*compute)->Record(commands, 0); }));
    const auto stats = (*compute)->GetStats(0);
    CHECK(stats.size() == cases.size());

    std::vector<ModelVertex> vertices(Planetology::TileVertexCount);
    std::vector<Planetology::MorphVertex> morph(Planetology::TileVertexCount);
    std::uint32_t riverVertices = 0; // sommets au fond d'un lit
    std::uint32_t lakeVertices = 0;  // sommets sous un lac
    // Sommets au fond d'un lit sans eau de la tuile : celle des rivières est un ruban à part (BuildRiverRibbon).
    std::uint32_t riverBeds = 0;
    for (std::size_t n = 0; n < cases.size(); ++n) {
        const Case& c = cases[n];
        Planetology::TileMesh mesh;
        Planetology::BuildTile(*c.terrain, c.key, mesh);
        Planetology::WetnessGrid wetness;
        Planetology::BuildWetnessGrid(*c.terrain, c.key, wetness);
        std::array<std::uint32_t, Planetology::TileGpuInputs::RiverWords> rivers{};
        Planetology::GetTileRivers(*c.terrain, c.key, rivers);
        (*compute)->ReadTile(tiles[n], vertices.data(), morph.data());
        // Erreur permise : le float du relief, le millimètre, et celui de la position et de la déformation, relatifs au
        // centre de la tuile : quelques 1e-5 de sa taille aux pointes des sommets (30 cm sur une tuile de 20 km d'une
        // Terre, vue de plus de 20 km ; un millimètre sur celles du sol, où se fait la collision).
        const double tolerance = 0.005 + 3.0e-5 * mesh.radius + 4.0e-6 * (c.terrain->GetRelief() + c.terrain->GetCraterDepth() + c.terrain->GetErosionDepth());
        // Plus la quantification des sommets compacts (TileVertex.hpp) : un demi-pas de la boîte de la tuile par axe.
        const Planetology::TileBox box = (*compute)->ReadBox(tiles[n]);
        const double positionStep = 0.5 * Math::Length(Math::Vector3d(box.step));
        const double morphStep = 0.5 * std::sqrt(3.0) * box.morphStep;
        // Le pas reste petit devant la tuile : 1/65535 de sa boîte.
        CHECK(positionStep < 3.0e-5 * mesh.radius + 1.0e-3);
        double worst = 0.0;
        for (std::uint32_t v = 0; v < Planetology::TileVertexCount; ++v) {
            const double error = Math::Length(Math::Vector3d(vertices[v].position) - Math::Vector3d(mesh.vertices[v].position));
            const double morphError = Math::Length(Math::Vector3d(morph[v].offset) - Math::Vector3d(mesh.morph[v].offset));
            worst = std::max({worst, error, morphError});
            if (error > tolerance + positionStep || morphError > tolerance + morphStep) {
                std::printf("ÉCHEC tuile %zu (niveau %u), sommet %u : écart %.4f m, glissement %.4f m (permis %.4f m + %.4f m, %.4f m)\n", n,
                            static_cast<unsigned>(c.key.level), v, error, morphError, tolerance, positionStep, morphStep);
                return false;
            }
            CHECK(Math::Dot(vertices[v].normal, mesh.vertices[v].normal) > 0.999f);
            CHECK(Math::Dot(morph[v].normal, mesh.morph[v].normal) > 0.999f);
            // Surface d'un lac au-dessus du sommet : le niveau en float moins le sol.
            CHECK((morph[v].lake == Planetology::NoLakeDepth) == (mesh.morph[v].lake == Planetology::NoLakeDepth));
            if (std::abs(morph[v].lake - mesh.morph[v].lake) > tolerance + 1.0e-6 * mesh.lowest) {
                std::printf("ÉCHEC tuile %zu (niveau %u), sommet %u : lac %.4f m, CPU %.4f m\n", n, static_cast<unsigned>(c.key.level), v,
                            morph[v].lake, mesh.morph[v].lake);
                return false;
            }
            lakeVertices += v < Planetology::TileSide * Planetology::TileSide && mesh.morph[v].lake > 0.0f ? 1u : 0u;
            // Zones du relief (biomes) dans uv.x : demi-floats, puis 10 bits chacune sur le GPU (PackZones), sous les
            // 4 bits des plateaux.
            const float hills = std::fmod(std::floor(vertices[v].uv.x / 1024.0f), 1024.0f);
            CHECK(std::abs(hills / 1023.0f - mesh.vertices[v].uv.x) < 3.0e-3f);
            CHECK(std::abs(std::fmod(vertices[v].uv.x, 1024.0f) / 1023.0f - mesh.vertices[v].uv.y) < 3.0e-3f);
            // Sol dans uv.y (PackGround : humidité du relief, lit et berges, 8 bits chacun) : la grille d'humidité du
            // CPU, en double, et ses rivières (les jupes prennent celles de leur bord).
            if (v < Planetology::TileSide * Planetology::TileSide) {
                const double wet = Planetology::SampleWetness(wetness, v % Planetology::TileSide, v / Planetology::TileSide);
                const auto packed = static_cast<std::uint32_t>(vertices[v].uv.y);
                CHECK(static_cast<float>(packed) == vertices[v].uv.y && packed < (1u << 24));
                const double gpuWet = static_cast<double>(packed >> 16) * (2.0 / 255.0) - 1.0;
                const double gpuBed = static_cast<double>((packed >> 8) & 255u) / 255.0;
                const double gpuBank = static_cast<double>(packed & 255u) / 255.0;
                const Planetology::TileRiver river = Planetology::GetTileRiver(rivers, v % Planetology::TileSide + 2, v / Planetology::TileSide + 2);
                if (std::abs(gpuWet - wet) > 0.05 || std::abs(gpuBed - river.bed) > 0.01 || std::abs(gpuBank - river.bank) > 0.01) {
                    std::printf("ÉCHEC tuile %zu (niveau %u), sommet %u : humidité du relief %.3f, CPU %.3f ; lit %.3f, CPU %.3f ; "
                                "berges %.3f, CPU %.3f\n", n, static_cast<unsigned>(c.key.level), v, gpuWet, wet, gpuBed, river.bed,
                                gpuBank, river.bank);
                    return false;
                }
                riverVertices += river.bed > 0.5f ? 1u : 0u;
                riverBeds += river.flat == 1.0f && mesh.morph[v].lake == Planetology::NoLakeDepth ? 1u : 0u;
            }
        }
        CHECK(std::abs(stats[n].lowest - mesh.lowest) < 2.0 * tolerance + positionStep + morphStep + 1.0e-6 * mesh.lowest);
        CHECK(std::abs(stats[n].radius - mesh.radius) < 2.0 * tolerance + positionStep + morphStep);
        float lakeTop = 0.0f;
        double error = 0.0; // écart à la parente, qui règle la découpe (PlanetRenderer::ReliefFactor)
        for (std::uint32_t v = 0; v < Planetology::TileSide * Planetology::TileSide; ++v) {
            lakeTop = std::max(lakeTop, mesh.morph[v].lake);
            error = std::max(error, static_cast<double>(Math::Length(mesh.morph[v].offset)));
        }
        CHECK(std::abs(stats[n].lake - lakeTop) < tolerance + 1.0e-6 * mesh.lowest);
        CHECK(std::abs(stats[n].error - error) < 2.0 * tolerance);
        CHECK(CheckMeshlets(**compute, tiles[n], vertices, morph));
    }
    CHECK(riverVertices > 0 && lakeVertices > 0 && riverBeds > 0);
    return CheckTurningCamera(**device) && CheckSeaFromBelow(**device) && CheckMovingCamera(**device) && CheckFullPoolReshaped(**device);
}
