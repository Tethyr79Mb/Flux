// Carte d'érosion des planètes (ErosionMap) : même carte quel que soit le nombre de fils, l'eau de chaque maille
// arrive à une sortie, le débit se conserve, les vallées se creusent là où l'eau se rassemble, et le cache relit la
// même carte.
#include "Check.hpp"

#include "Flux/Planetology/ErosionMap.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <memory>
#include <numbers>

using namespace Flux;
using Planetology::ErosionMap;

namespace {
    bool SameMap(const ErosionMap& a, const ErosionMap& b) {
        if (a.GetResolution() != b.GetResolution() || a.GetKey() != b.GetKey()) {
            return false;
        }
        for (std::uint32_t node = 0; node < a.GetNodeCount(); ++node) {
            const float ca = a.GetCarve(node), cb = b.GetCarve(node), fa = a.GetFlow(node), fb = b.GetFlow(node);
            const float da = a.GetFill(node), db = b.GetFill(node);
            if (std::memcmp(&ca, &cb, sizeof(float)) != 0 || std::memcmp(&fa, &fb, sizeof(float)) != 0
                || std::memcmp(&da, &db, sizeof(float)) != 0
                || a.GetFlowDirection(node) != b.GetFlowDirection(node) || a.GetLakeLevel(node) != b.GetLakeLevel(node)
                || a.GetWaterLevel(node) != b.GetWaterLevel(node)) {
                return false;
            }
        }
        return true;
    }
}

bool RunErosionTests() {
    const double radius = 60000.0;
    const double relief = 3000.0;
    const Planetology::Terrain terrain(radius, relief, 5);
    Planetology::ErosionSettings settings;
    settings.sea = true;
    settings.seaHeight = -0.1 * relief;

    // Même carte avec 1 fil ou 4.
    const ErosionMap one = ErosionMap::Build(terrain, settings, 1);
    const ErosionMap four = ErosionMap::Build(terrain, settings, 4);
    CHECK(one.GetLevel() == ErosionMap::GetLevel(terrain, settings));
    CHECK(one.GetResolution() == 128);
    CHECK(SameMap(one, four));
    {
        // Le niveau relevé le long des cours d'eau aussi (BuildRiverProfile).
        Planetology::ErosionSettings withRivers = settings;
        withRivers.riverArea = 50.0;
        const ErosionMap a = ErosionMap::Build(terrain, withRivers, 1);
        const ErosionMap b = ErosionMap::Build(terrain, withRivers, 4);
        CHECK(a.GetKey() != one.GetKey() && SameMap(a, b));
    }
    {
        // Part des lacs : les plus grands creux gardés jusqu'à lakeShare % des terres, les autres percés.
        const auto lakeShare = [&](const ErosionMap& map) {
            std::uint32_t land = 0, wet = 0;
            for (std::uint32_t node = 0; node < map.GetNodeCount(); ++node) {
                if (map.GetCanonical(node) == node && map.GetFlowDirection(node) != ErosionMap::Outlet) {
                    ++land;
                    wet += map.GetLakeLevel(node) != ErosionMap::NoLake
                                   && terrain.GetReliefHeight(map.GetNodeDirection(node), terrain.GetOctaves(map.GetLevel())) + map.GetCarve(node)
                                          < map.GetLakeLevel(node) - ErosionMap::MinLakeDepth
                               ? 1u
                               : 0u;
                }
            }
            return 100.0 * wet / std::max(land, 1u);
        };
        Planetology::ErosionSettings fewer = settings;
        fewer.lakeArea = 0.0;
        fewer.lakeDepth = 1.0;
        const ErosionMap all = ErosionMap::Build(terrain, fewer, 4);
        fewer.lakeShare = 1.0;
        const ErosionMap some = ErosionMap::Build(terrain, fewer, 4);
        std::printf("  lacs : %.2f %% des terres sans limite, %.2f %% avec 1 %%\n", lakeShare(all), lakeShare(some));
        // Les lacs remplissent maintenant leur part au point près : 0,01 % de marge pour la surface lue sur 16 bits.
        CHECK(lakeShare(all) > 2.0 && lakeShare(some) <= 1.01 && lakeShare(some) > 0.0);
        CHECK(SameMap(some, ErosionMap::Build(terrain, fewer, 1)));
    }
    {
        // Dépôts : même carte avec 1 fil ou 4 ; la matière se pose là où le courant faiblit (pentes plus douces que celles
        // des lits qui creusent), jamais plus haut que GetRise au-dessus du départ ; sans dépôt, aucune épaisseur.
        CHECK(!one.HasDeposits());
        Planetology::ErosionSettings deposits = settings;
        deposits.deposition = 1.0;
        const ErosionMap a = ErosionMap::Build(terrain, deposits, 1);
        CHECK(a.GetKey() != one.GetKey() && SameMap(a, ErosionMap::Build(terrain, deposits, 4)));
        CHECK(a.HasDeposits() && a.GetRise() > 0.0 && a.GetRise() <= 0.1 * relief + 1e-6);
        const std::uint32_t octaves = terrain.GetOctaves(a.GetLevel());
        const double cell = 0.5 * std::numbers::pi * radius / a.GetResolution();
        std::uint32_t land = 0, thick = 0, carving = 0;
        double depositSlope = 0.0, channelSlope = 0.0;
        for (std::uint32_t node = 0; node < a.GetNodeCount(); ++node) {
            CHECK(a.GetFill(node) >= 0.0f && a.GetCarve(node) <= static_cast<float>(a.GetRise()) + 1e-3f);
            const std::uint32_t down = a.GetReceiver(node);
            if (a.GetCanonical(node) != node || down == node) {
                continue;
            }
            ++land;
            CHECK(std::abs(a.GetDeposit(a.GetNodeDirection(node)) - Planetology::DepositWeight(a.GetFill(node))) < 1e-6);
            const double drop = (terrain.GetReliefHeight(a.GetNodeDirection(node), octaves) + a.GetCarve(node)
                                 - terrain.GetReliefHeight(a.GetNodeDirection(down), octaves) - a.GetCarve(down)) / cell;
            if (a.GetFill(node) > 5.0f) {
                ++thick;
                depositSlope += drop;
            } else if (a.GetFlow(node) >= 50.0f && a.GetCarve(node) < -20.0f) {
                ++carving;
                channelSlope += drop;
            }
        }
        depositSlope /= std::max(thick, 1u);
        channelSlope /= std::max(carving, 1u);
        std::printf("  dépôts : %.2f %% des terres sous plus de 5 m, montent %.0f m au plus ; pente %.3f (lits qui creusent %.3f)\n",
                    100.0 * thick / land, a.GetRise(), depositSlope, channelSlope);
        CHECK(thick > land / 200 && depositSlope < channelSlope);
    }
    const std::uint32_t count = one.GetNodeCount();
    CHECK(count == 6 * 129 * 129);

    // Représentants : un point d'arête a la même direction sur chaque face qui le porte, et ses copies les mêmes valeurs.
    std::uint32_t canonicals = 0;
    for (std::uint32_t node = 0; node < count; ++node) {
        const std::uint32_t canonical = one.GetCanonical(node);
        CHECK(canonical <= node);
        canonicals += canonical == node ? 1u : 0u;
        CHECK(Math::Length(one.GetNodeDirection(node) - one.GetNodeDirection(canonical)) < 1e-9);
        CHECK(one.GetCarve(node) == one.GetCarve(canonical) && one.GetFlow(node) == one.GetFlow(canonical));
    }
    // Sommets d'un cube subdivisé : 6n² + 2.
    CHECK(canonicals == 6 * 128 * 128 + 2);

    // Voisinage symétrique, coutures comprises.
    std::uint32_t corners = 0;
    for (std::uint32_t node = 0; node < count; ++node) {
        if (one.GetCanonical(node) != node) {
            continue;
        }
        std::uint32_t neighbors[8];
        one.GetNeighbors(node, neighbors);
        std::uint32_t valid = 0;
        for (const std::uint32_t other : neighbors) {
            if (other == ErosionMap::NoNode) {
                continue;
            }
            ++valid;
            CHECK(other < count && other != node);
            std::uint32_t back[8];
            one.GetNeighbors(other, back);
            CHECK(std::find(back, back + 8, node) != back + 8);
        }
        // 8 voisins, 6 aux huit coins du cube.
        CHECK(valid == 8 || valid == 6);
        corners += valid == 6 ? 1u : 0u;
    }
    CHECK(corners == 8);

    // L'eau de chaque maille arrive à une sortie (pas de boucle), le débit grossit vers l'aval et se conserve.
    double outletFlow = 0.0;
    std::uint32_t outlets = 0;
    for (std::uint32_t node = 0; node < count; ++node) {
        if (one.GetCanonical(node) != node) {
            continue;
        }
        std::uint32_t at = node;
        std::uint32_t steps = 0;
        while (one.GetReceiver(at) != at && steps <= count) {
            const std::uint32_t down = one.GetReceiver(at);
            CHECK(one.GetFlow(down) >= one.GetFlow(at) + 0.99f * static_cast<float>(settings.rain));
            at = down;
            ++steps;
        }
        CHECK(steps <= count);
        if (one.GetFlowDirection(node) == ErosionMap::Outlet) {
            outletFlow += one.GetFlow(node);
            ++outlets;
        }
    }
    CHECK(outlets > 0);
    CHECK(std::abs(outletFlow - canonicals * settings.rain) < 1e-3 * canonicals);

    // Creusement borné, nul en mer ; des vallées là où l'eau se rassemble, presque rien sur les crêtes.
    double riverCarve = 0.0, ridgeCarve = 0.0;
    std::uint32_t rivers = 0, ridges = 0;
    float deepest = 0.0f;
    for (std::uint32_t node = 0; node < count; ++node) {
        const float carve = one.GetCarve(node);
        CHECK(carve <= 0.0f && carve >= -static_cast<float>(settings.valleyDepth * relief) - 0.01f);
        deepest = std::min(deepest, carve);
        if (one.GetFlow(node) >= 200.0f) {
            riverCarve += carve;
            ++rivers;
        } else if (one.GetFlow(node) <= 2.0f) {
            ridgeCarve += carve;
            ++ridges;
        }
    }
    CHECK(rivers > 0 && ridges > 0);
    riverCarve /= rivers;
    ridgeCarve /= ridges;
    std::printf("  érosion 60 km : %u sorties, creusement moyen rivières %.0f m, crêtes %.1f m, au plus %.0f m\n", outlets,
                riverCarve, ridgeCarve, deepest);
    CHECK(riverCarve < -50.0 && ridgeCarve > -1.0);

    // Interpolée : la valeur du point en ce point, et sans saut aux coutures des faces.
    for (std::uint32_t node = 0; node < count; node += 97) {
        const ErosionMap::Sample sample = one.Get(one.GetNodeDirection(node));
        CHECK(std::abs(sample.carve - one.GetCarve(node)) < 1e-2);
    }
    for (std::uint32_t k = 0; k < 200; ++k) {
        const double t = -1.0 + 2.0 * (k + 0.5) / 200.0;
        const ErosionMap::Sample a = one.Get(Planetology::DirectionFromFace(0, 1.0 - 1e-9, t));
        const ErosionMap::Sample b = one.Get(Planetology::DirectionFromFace(0, 1.0 + 1e-9, t));
        CHECK(std::abs(a.carve - b.carve) < 1e-2);
    }

    // Lacs : plats, l'eau ne déborde pas (tous les voisins d'un point sous l'eau ont un niveau au moins aussi haut),
    // jamais en mer, les mêmes sur les copies (donc sur les sommets des tuiles des deux côtés d'une couture).
    std::uint32_t lakeNodes = 0, shoreNodes = 0;
    const std::uint32_t mapOctaves = terrain.GetOctaves(one.GetLevel());
    for (std::uint32_t node = 0; node < count; ++node) {
        CHECK(one.GetLakeLevel(node) == one.GetLakeLevel(one.GetCanonical(node)));
        if (one.GetCanonical(node) != node || one.GetLakeLevel(node) == ErosionMap::NoLake) {
            continue;
        }
        const double level = one.GetLakeLevel(node);
        const double ground = terrain.GetReliefHeight(one.GetNodeDirection(node), mapOctaves) + one.GetCarve(node);
        CHECK(level > settings.seaHeight);
        CHECK(std::abs(one.SampleLake(node / (129 * 129), node % 129, (node / 129) % 129) - level) < 1e-9);
        if (ground > level - ErosionMap::MinLakeDepth - 0.1) { // la hauteur de la carte est arrondie
            ++shoreNodes;
            continue;
        }
        ++lakeNodes;
        std::uint32_t neighbors[8];
        one.GetNeighbors(node, neighbors);
        for (const std::uint32_t other : neighbors) {
            CHECK(other == ErosionMap::NoNode || one.GetLakeLevel(other) >= level);
        }
    }
    std::printf("  lacs 60 km : %u points sous l'eau, %u sur les rives\n", lakeNodes, shoreNodes);
    CHECK(lakeNodes > 0 && shoreNodes > lakeNodes / 4);

    // Planète sans mer : toute l'eau finit au point le plus bas.
    Planetology::ErosionSettings dry;
    dry.iterations = 4;
    const ErosionMap desert = ErosionMap::Build(terrain, dry, 4);
    std::uint32_t dryOutlets = 0;
    for (std::uint32_t node = 0; node < desert.GetNodeCount(); ++node) {
        dryOutlets += desert.GetCanonical(node) == node && desert.GetFlowDirection(node) == ErosionMap::Outlet ? 1u : 0u;
    }
    CHECK(dryOutlets == 1);
    CHECK(ErosionMap::GetKey(terrain, dry) != ErosionMap::GetKey(terrain, settings));
    CHECK(ErosionMap::GetKey(Planetology::Terrain(radius, relief, 6), settings) != ErosionMap::GetKey(terrain, settings));

    // Cache : relu à l'identique, refusé sous une autre clé, refait par LoadOrBuild s'il est abîmé.
    const std::filesystem::path directory = std::filesystem::temp_directory_path() / "flux-erosion-tests";
    std::error_code error;
    std::filesystem::remove_all(directory, error);
    const ErosionMap built = ErosionMap::LoadOrBuild(terrain, settings, directory, 4);
    CHECK(SameMap(built, one));
    const std::filesystem::path file = directory / std::format("erosion-{:016x}.bin", one.GetKey());
    CHECK(std::filesystem::exists(file));
    ErosionMap loaded;
    CHECK(loaded.Load(file, one.GetKey()));
    CHECK(SameMap(loaded, one));
    CHECK(!loaded.Load(file, one.GetKey() + 1));
    std::filesystem::resize_file(file, 100, error);
    CHECK(!loaded.Load(file, one.GetKey()));
    CHECK(SameMap(ErosionMap::LoadOrBuild(terrain, settings, directory, 4), one));
    std::filesystem::remove_all(directory, error);

    // Terrain d'une planète avec ErosionComponent : la carte (calculée une fois, partagée) s'ajoute au relief ; ce
    // que reçoit le GPU pour une tuile est ce que GetHeight ajoute à ses sommets.
    PlanetComponent planet;
    planet.radius = static_cast<float>(radius);
    planet.relief = static_cast<float>(relief);
    planet.seed = 6; // avec les dépôts et le percement, la graine 5 ne garde plus aucun lac de plus de 2 m (vérifiés plus bas)
    planet.ocean = true;
    planet.seaLevel = -10.0f;
    ErosionComponent erosion;
    CHECK(!Planetology::GetReliefShape(planet).eroded && Planetology::GetReliefShape(planet, nullptr, &erosion).eroded);
    CHECK(Planetology::GetCraterDepth(planet, nullptr, &erosion) == static_cast<double>(erosion.valleyDepth) * relief + ErosionMap::MaxRiverDepth);
    const auto plain = Planetology::MakeTerrain(planet, nullptr, nullptr, false);
    CHECK(plain && !plain->GetErosion());
    const auto carved = Planetology::MakeTerrain(planet, nullptr, &erosion, true);
    const Planetology::ErosionSettings valleys = Planetology::GetReliefShape(planet, nullptr, &erosion).valleys;
    CHECK(valleys.sea && valleys.seaHeight == -0.1 * relief && valleys.valleyDepth == static_cast<double>(erosion.valleyDepth));
    CHECK(carved && carved->GetErosion() && carved->GetErosion()->GetKey() == ErosionMap::GetKey(Planetology::Terrain(planet), valleys));
    CHECK(Planetology::MakeTerrain(planet, nullptr, &erosion, false)->GetErosion() == carved->GetErosion());
    const ErosionMap& map = *carved->GetErosion();
    std::uint32_t river = 0;
    for (std::uint32_t node = 0; node < map.GetNodeCount(); ++node) {
        river = map.GetCarve(node) < map.GetCarve(river) ? node : river;
    }
    // Une tuile sur la rivière la plus creusée, une au bord d'une face (rangées prises sur la voisine), une racine.
    const std::uint32_t edgeLevel = map.GetLevel() + 1;
    const Planetology::TileKey keys[] = {Planetology::FindTile(map.GetNodeDirection(river), map.GetLevel() + 2),
                                         {2, static_cast<std::uint8_t>(edgeLevel), (1u << edgeLevel) - 1u, 1u},
                                         {4, 0, 0, 0}};
    auto inputs = std::make_unique<Planetology::TileGpuInputs>();
    for (const Planetology::TileKey& key : keys) {
        Planetology::PrepareTileGpu(*carved, key, *inputs);
        CHECK(key.level != keys[0].level || (inputs->wetness[3] & 1u) != 0);
        const std::uint32_t octaves = carved->GetOctaves(key.level);
        const double cells = 32.0 * static_cast<double>(1u << key.level);
        const auto at = [&](std::uint32_t tile, std::uint32_t k) { return -1.0 + 2.0 * (32.0 * tile + k - 2.0) / cells; };
        for (std::uint32_t j = 0; j < Planetology::TileGpuInputs::Columns; ++j) {
            for (std::uint32_t i = 0; i < Planetology::TileGpuInputs::Columns; ++i) {
                const Math::Vector3d d = Planetology::DirectionFromFace(key.face, at(key.x, i), at(key.y, j));
                // Le creusement, puis la forme du sol autour des lacs (ApplyLake), comme le GPU les reçoit.
                const std::uint32_t p = j * Planetology::TileGpuInputs::Columns + i;
                const double detailed = carved->GetReliefHeight(d, octaves);
                const double sent = (inputs->wetness[3] & 1u) != 0 ? inputs->carve[p] : 0.0;
                CHECK(std::abs(map.GetCarve(d) - sent) < 1e-3);
                const Planetology::LakePoint lake = carved->GetLakePoint(d);
                // Vallée et lit des rivières (Terrain::GetShapedHeight) : dépôts et plaine lissés, plaine remontée, lac,
                // lit, bornés.
                const double coarse = carved->GetReliefHeight(d, std::min(octaves, carved->GetMapOctaves()));
                const auto shaped = [&](double carve, const Planetology::LakePoint& lakePoint, double deposit) {
                    Planetology::RiverPoint riverPoint = carved->GetRiver(d, octaves);
                    riverPoint.ceiling = Planetology::KeepLakeShore(riverPoint.ceiling, lakePoint);
                    const double settled = deposit > 0.0 ? detailed + (coarse - detailed) * deposit : detailed;
                    const double base = Planetology::ApplyLake(settled + carve, lakePoint);
                    if (riverPoint.smooth <= 0.0 && riverPoint.flat <= 0.0 && riverPoint.ceiling >= 1.0e7
                        && riverPoint.bound <= Planetology::NoRiverBound) {
                        return base;
                    }
                    double h = settled + carve;
                    if (riverPoint.smooth > 0.0) {
                        h += (coarse - detailed) * std::max(riverPoint.smooth - deposit, 0.0);
                        h = Planetology::LiftPlain(h, riverPoint);
                    }
                    // Plancher des berges, sauf dans l'eau d'un lac.
                    h = std::max(Planetology::ApplyLake(h, lakePoint), Planetology::RiverBound(riverPoint, lakePoint));
                    return Planetology::BoundRiver(Planetology::ApplyRiver(h, riverPoint), base);
                };
                const double deposit = map.GetDeposit(d);
                const double sentDeposit = (inputs->wetness[3] & 16u) != 0 ? inputs->deposit[p] : 0.0;
                CHECK(std::abs(deposit - sentDeposit) < 1e-6);
                CHECK(carved->GetHeight(d, octaves) == shaped(map.GetCarve(d), lake, deposit));
                if ((inputs->wetness[3] & 8u) != 0) {
                    const Planetology::LakePoint gpu{inputs->lakeLevel[p], inputs->lakeGround[p], inputs->lakeWeight[p]};
                    CHECK(std::abs(shaped(sent, gpu, sentDeposit) - carved->GetHeight(d, octaves)) < 1e-2);
                } else {
                    CHECK(lake.weight == 0.0);
                }
            }
        }
    }

    // Lacs du terrain : ceux de la carte, coupés avec ErosionComponent::lakes ; une tuile sur un lac reçoit leur surface
    // à ses sommets (PrepareTileGpu) et BuildTile la pose au-dessus de son sol.
    {
        std::uint32_t lakeNode = 0;
        double lakeDepth = 0.0;
        for (std::uint32_t node = 0; node < map.GetNodeCount(); ++node) {
            const double level = map.GetLakeLevel(node);
            const double depth = level - carved->GetHeight(map.GetNodeDirection(node), 8);
            if (level != ErosionMap::NoLake && depth > lakeDepth) {
                lakeNode = node;
                lakeDepth = depth;
            }
        }
        CHECK(lakeDepth > 2.0 && carved->HasLakes());
        const Math::Vector3d lakeDirection = map.GetNodeDirection(lakeNode);
        CHECK(carved->GetLakeLevel(lakeDirection) == map.GetLakeLevel(lakeNode));
        ErosionComponent dryErosion = erosion;
        dryErosion.lakes = false;
        const auto dryLakes = Planetology::MakeTerrain(planet, nullptr, &dryErosion, true);
        CHECK(!dryLakes->HasLakes() && dryLakes->GetLakeLevel(lakeDirection) == ErosionMap::NoLake);
        const Planetology::TileKey key = Planetology::FindTile(lakeDirection, map.GetLevel() + 2);
        Planetology::PrepareTileGpu(*carved, key, *inputs);
        CHECK((inputs->wetness[3] & 4u) != 0);
        Planetology::TileMesh mesh;
        Planetology::BuildTile(*carved, key, mesh);
        std::uint32_t under = 0;
        std::uint32_t shore = 0;
        for (std::uint32_t j = 0; j < Planetology::TileSide; ++j) {
            for (std::uint32_t i = 0; i < Planetology::TileSide; ++i) {
                const Math::Vector3d d = Planetology::DirectionInTile(key, i, j);
                const double level = carved->GetLakeLevel(d);
                CHECK(static_cast<double>(inputs->lake[j * Planetology::TileSide + i]) == static_cast<double>(static_cast<float>(level)));
                const float lake = mesh.morph[j * Planetology::TileSide + i].lake;
                if (level == ErosionMap::NoLake) {
                    // Sec : sans eau, ou au bord de l'eau (ShoreDepth, pour que la surface ne descende pas en paroi).
                    CHECK(lake == Planetology::NoLakeDepth || lake == Planetology::ShoreDepth);
                } else {
                    CHECK(std::abs(lake - (level - carved->GetHeight(d, carved->GetOctaves(key.level)))) < 1e-2);
                    under += lake > 0.0f ? 1u : 0u;
                    // Sur la rive (sol de la carte au-dessus de l'eau), le sol remonté cache l'eau : elle ne déborde pas.
                    const Planetology::LakePoint point = carved->GetLakePoint(d);
                    CHECK(point.level < point.ground + 1e-9 ? lake <= 1e-3f : point.weight > 0.0);
                    shore += point.level < point.ground ? 1u : 0u;
                }
            }
        }
        CHECK(under > 0 && shore > 0);
    }

    // Lits des rivières : creusés là où passe un cours d'eau assez gros, nuls loin de tout, continus (coutures des faces
    // comprises), appliqués par GetHeight, les mêmes sur une carte relue ; leur eau ne remonte jamais vers l'aval.
    const Planetology::RiverSettings& riverSettings = carved->GetRiverSettings();
    CHECK(riverSettings.width == static_cast<double>(erosion.riverWidth) && riverSettings.minFlow > 1.0 && riverSettings.fullFlow > riverSettings.minFlow);
    std::uint32_t riverNodes = 0, dryNodes = 0;
    for (std::uint32_t node = 0; node < map.GetNodeCount(); ++node) {
        if (map.GetCanonical(node) != node) {
            continue;
        }
        const Planetology::RiverPoint at = carved->GetRiver(map.GetNodeDirection(node));
        CHECK(at.depth >= 0.0 && at.depth <= ErosionMap::MaxRiverDepth && at.bed >= 0.0 && at.bed <= 1.0 && at.bank >= 0.0 && at.bank <= 1.0);
        CHECK(at.bed <= at.bank + 1e-9);
        CHECK(at.water == ErosionMap::NoLake || at.flat > 0.0); // de l'eau dans le lit et sur le talus seulement
        // Jamais d'eau au-dessus des flancs d'une vallée plus basse (mur d'eau).
        CHECK(at.water == ErosionMap::NoLake || at.water <= at.ceiling - Planetology::RiverBankRise + 1e-9);
        if (map.GetFlow(node) >= 2.0f * static_cast<float>(riverSettings.minFlow) && map.GetFlowDirection(node) != ErosionMap::Outlet) {
            // Le tracé passe par le point : au fond du lit, sous l'eau, au niveau du cours d'eau en ce point.
            CHECK(at.depth >= 0.5 && at.bed > 0.99 && at.bank > 0.99 && at.flat == 1.0);
            CHECK(at.floor < at.water && at.water - at.floor <= ErosionMap::MaxRiverDepth);
            CHECK(at.water <= map.GetWaterLevel(node) + 1e-6 && at.water >= map.GetWaterLevel(node) - 0.3 * ErosionMap::MaxRiverDepth - 1e-6);
            ++riverNodes;
        }
        dryNodes += at.bank == 0.0 ? 1u : 0u;
    }
    CHECK(riverNodes > 20 && dryNodes > canonicals / 2);
    std::uint32_t downhill = 0;
    for (std::uint32_t node = 0; node < map.GetNodeCount(); ++node) {
        const std::uint32_t down = map.GetReceiver(node);
        if (map.GetCanonical(node) == node && down != node && map.GetLakeLevel(down) == ErosionMap::NoLake) {
            CHECK(map.GetWaterLevel(down) <= map.GetWaterLevel(node) + 0.5 * map.GetWaterStep());
            downhill += map.GetWaterLevel(down) < map.GetWaterLevel(node) ? 1u : 0u;
        }
    }
    CHECK(downhill > canonicals / 4);
    // La carte creusée jusqu'au niveau le long des cours d'eau qui ont un lit : pas de seuil que seules les tuiles fines
    // entaillent.
    std::uint32_t carvedRivers = 0;
    for (std::uint32_t node = 0; node < map.GetNodeCount(); ++node) {
        if (map.GetCanonical(node) != node || map.GetFlow(node) < static_cast<float>(riverSettings.minFlow)
            || map.GetFlowDirection(node) == ErosionMap::Outlet || map.GetLakeLevel(node) != ErosionMap::NoLake) {
            continue;
        }
        const double ground = carved->GetReliefHeight(map.GetNodeDirection(node), carved->GetMapOctaves()) + map.GetCarve(node);
        CHECK(ground <= map.GetWaterLevel(node) + Planetology::RiverBankRise + 2.0 * map.GetWaterStep() || map.GetCarve(node) <= -map.GetDepth());
        ++carvedRivers;
    }
    CHECK(carvedRivers > 20);
    // Profil en travers d'une rivière, au mètre : sans marche.
    std::uint32_t across = 0;
    for (std::uint32_t node = 0; node < map.GetNodeCount() && across < 40; node += 7) {
        if (map.GetCanonical(node) != node || map.GetFlow(node) < 2.0f * static_cast<float>(riverSettings.minFlow)
            || map.GetFlowDirection(node) == ErosionMap::Outlet) {
            continue;
        }
        ++across;
        const Math::Vector3d a = map.GetNodeDirection(node);
        const Math::Vector3d down = map.GetNodeDirection(map.GetReceiver(node));
        const Math::Vector3d side = Math::Normalize(Math::Cross(down - a, a));
        double previous = carved->GetRiver(a - side * (300.0 / radius)).depth;
        for (int k = -299; k <= 300; ++k) {
            const double depth = carved->GetRiver(Math::Normalize(a + side * (k / radius))).depth;
            CHECK(std::abs(depth - previous) < 0.4);
            previous = depth;
        }
    }
    CHECK(across > 10);
    std::uint32_t seamBanks = 0;
    for (std::uint32_t k = 0; k < 20000; ++k) {
        const double t = -1.0 + 2.0 * (k + 0.5) / 20000.0;
        for (std::uint32_t face = 0; face < 6; ++face) {
            const Planetology::RiverPoint a = carved->GetRiver(Planetology::DirectionFromFace(face, 1.0 - 1e-10, t));
            const Planetology::RiverPoint b = carved->GetRiver(Planetology::DirectionFromFace(face, 1.0 + 1e-10, t));
            CHECK(std::abs(a.depth - b.depth) < 1e-3 && std::abs(a.bed - b.bed) < 1e-3 && std::abs(a.bank - b.bank) < 1e-3);
            CHECK(a.flat == b.flat && (a.flat == 0.0 || std::abs(a.floor - b.floor) < 1e-2));
            seamBanks += a.bank > 0.0 ? 1u : 0u;
        }
    }
    CHECK(seamBanks > 0);
    // Ruban de l'eau (BuildRiverRibbon) : à sa surface, l'eau que GetRiver donne ; il s'arrête au bord (profondeur
    // négative) ; ses triangles tournés comme ceux des tuiles (même face vue d'en haut, CullMode::Back).
    {
        std::uint32_t riverNode = ErosionMap::NoNode;
        for (std::uint32_t node = 0; node < map.GetNodeCount() && riverNode == ErosionMap::NoNode; ++node) {
            if (map.GetCanonical(node) == node && map.GetFlow(node) >= 2.0f * static_cast<float>(riverSettings.minFlow)
                && map.GetFlowDirection(node) != ErosionMap::Outlet && map.GetLakeLevel(node) == ErosionMap::NoLake) {
                riverNode = node;
            }
        }
        CHECK(riverNode != ErosionMap::NoNode);
        const Math::Vector3d a = map.GetNodeDirection(riverNode);
        const Math::Vector3d origin = a * radius;
        Planetology::RiverRibbon ribbon;
        map.BuildRiverRibbon(a, 3000.0, riverSettings, origin, ribbon);
        CHECK(!ribbon.indices.empty() && ribbon.indices.size() % 3 == 0);
        CHECK(ribbon.positions.size() == ribbon.depths.size() && ribbon.positions.size() == ribbon.ups.size());
        std::size_t wet = 0, same = 0, edges = 0, spilled = 0;
        const std::uint32_t fine = carved->GetOctaves(carved->GetMaxLevel());
        for (std::size_t k = 0; k < ribbon.positions.size(); ++k) {
            const Math::Vector3d up(ribbon.ups[k]);
            const Math::Vector3d surface = origin + Math::Vector3d(ribbon.positions[k]) + up * static_cast<double>(ribbon.depths[k]);
            if (ribbon.depths[k] <= 0.0f) {
                // Au bord, les berges (RiverPoint::bound) au-dessus de l'eau des deux côtés, sauf dans un lac.
                ++edges;
                const Math::Vector3d d = Math::Normalize(surface);
                const Planetology::LakePoint lake = carved->GetLakePoint(d);
                spilled += !Planetology::HasLakeWater(lake) && carved->GetHeight(d, fine) < Math::Length(surface) - radius - 1.0 ? 1u : 0u;
                continue;
            }
            ++wet;
            const Planetology::RiverPoint at = carved->GetRiver(Math::Normalize(surface));
            same += at.water != ErosionMap::NoLake && std::abs(at.water - (Math::Length(surface) - radius)) < 0.05 ? 1u : 0u;
        }
        std::printf("  ruban : %zu sommets dans l'eau, %zu à la surface de GetRiver, %zu au bord dont %zu au-dessus du sol\n", wet, same,
                    edges, spilled);
        CHECK(wet > 100 && edges > 50 && same * 10 >= wet * 9 && spilled * 100 <= edges);
        const std::vector<std::uint32_t> tileIndices = Planetology::BuildTileIndices();
        Planetology::TileMesh tile;
        Planetology::BuildTile(*carved, Planetology::FindTile(a, map.GetLevel() + 2), tile);
        const auto facing = [](const Math::Vector3d& p0, const Math::Vector3d& p1, const Math::Vector3d& p2, const Math::Vector3d& up) {
            return Math::Dot(Math::Cross(p1 - p0, p2 - p0), up) > 0.0;
        };
        const Math::Vector3d tileUp = Math::Normalize(tile.center);
        const bool tileFacing = facing(Math::Vector3d(tile.vertices[tileIndices[0]].position), Math::Vector3d(tile.vertices[tileIndices[1]].position),
                                       Math::Vector3d(tile.vertices[tileIndices[2]].position), tileUp);
        for (std::size_t k = 0; k < ribbon.indices.size(); k += 3) {
            const std::uint32_t i0 = ribbon.indices[k];
            CHECK(facing(Math::Vector3d(ribbon.positions[i0]), Math::Vector3d(ribbon.positions[ribbon.indices[k + 1]]),
                         Math::Vector3d(ribbon.positions[ribbon.indices[k + 2]]), Math::Vector3d(ribbon.ups[i0])) == tileFacing);
        }
    }
    // Pas de lit sur les tuiles grossières (sommets à plus de MaxRiverSpacing m) : ni coût ni bandes vues de loin.
    CHECK(carved->HasRiverDetail(carved->GetOctaves(carved->GetMaxLevel())) && !carved->HasRiverDetail(carved->GetOctaves(0)));
    {
        std::array<std::uint32_t, Planetology::TileGpuInputs::RiverWords> coarseWords{};
        CHECK(!Planetology::GetTileRivers(*carved, Planetology::FindTile(map.GetNodeDirection(0), 0), coarseWords));
    }
    for (std::uint32_t node = 0; node < map.GetNodeCount(); node += 31) {
        const Math::Vector3d d = map.GetNodeDirection(node);
        const std::uint32_t fine = carved->GetOctaves(carved->GetMaxLevel());
        Planetology::RiverPoint stream = carved->GetRiver(d);
        stream.ceiling = Planetology::KeepLakeShore(stream.ceiling, carved->GetLakePoint(d));
        // Dépôts et plaine de la rivière : le détail fin s'efface vers le relief aux octaves de la carte.
        const double detailed = carved->GetReliefHeight(d, fine);
        const double coarse = carved->GetReliefHeight(d, std::min(fine, carved->GetMapOctaves()));
        const double deposit = map.GetDeposit(d);
        const double settled = deposit > 0.0 ? detailed + (coarse - detailed) * deposit : detailed;
        double filled = settled + map.GetCarve(d);
        if (stream.smooth > 0.0) {
            filled += (coarse - detailed) * std::max(stream.smooth - deposit, 0.0);
            filled = Planetology::LiftPlain(filled, stream);
        }
        const double ground = std::max(Planetology::ApplyLake(filled, carved->GetLakePoint(d)), Planetology::RiverBound(stream, carved->GetLakePoint(d)));
        const double base = Planetology::ApplyLake(settled + map.GetCarve(d), carved->GetLakePoint(d));
        const double height = carved->GetHeight(d, fine);
        // Ce que la rivière change est borné : les tuiles grossières, sans rivière, restent à portée des jupes.
        CHECK(height == Planetology::BoundRiver(Planetology::ApplyRiver(ground, stream), base));
        CHECK(height >= base - Planetology::RiverMaxCut && height <= base + Planetology::RiverMaxLift);
        CHECK(stream.flat == 0.0 || height >= std::min(ground, stream.floor) - 1e-9);
    }
    {
        const std::filesystem::path riverDirectory = std::filesystem::temp_directory_path() / "flux-erosion-river-tests";
        std::filesystem::remove_all(riverDirectory, error);
        std::filesystem::create_directories(riverDirectory, error);
        CHECK(map.Save(riverDirectory / "map.bin"));
        ErosionMap reread;
        CHECK(reread.Load(riverDirectory / "map.bin", map.GetKey()));
        for (std::uint32_t node = 0; node < map.GetNodeCount(); node += 3) {
            const Math::Vector3d d = Math::Normalize(map.GetNodeDirection(node) + Math::Vector3d{1e-4, -2e-4, 3e-4});
            const Planetology::RiverPoint a = map.GetRiver(d, riverSettings);
            const Planetology::RiverPoint b = reread.GetRiver(d, riverSettings);
            CHECK(a.depth == b.depth && a.bed == b.bed && a.bank == b.bank && a.flat == b.flat && a.floor == b.floor && a.water == b.water);
        }
        std::filesystem::remove_all(riverDirectory, error);
    }
    {
        const auto begin = std::chrono::steady_clock::now();
        double sum = 0.0;
        std::uint32_t samples = 0;
        for (std::uint32_t node = 0; node < map.GetNodeCount(); node += 5) {
            sum += carved->GetRiver(Math::Normalize(map.GetNodeDirection(node) + Math::Vector3d{3e-4, 1e-4, -2e-4})).depth;
            ++samples;
        }
        const double micro = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count() / samples;
        // Près des rivières seulement (le cas cher : tout le voisinage est lu).
        const auto nearBegin = std::chrono::steady_clock::now();
        std::uint32_t nearSamples = 0;
        for (std::uint32_t node = 0; node < map.GetNodeCount(); ++node) {
            if (map.GetCanonical(node) == node && map.GetFlow(node) >= static_cast<float>(riverSettings.minFlow)) {
                for (std::uint32_t k = 0; k < 8; ++k) {
                    sum += carved->GetRiver(Math::Normalize(map.GetNodeDirection(node) + Math::Vector3d{1e-3 * k, 0.0, -1e-3 * k})).depth;
                    ++nearSamples;
                }
            }
        }
        const double nearMicro = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - nearBegin).count()
                               / std::max(nearSamples, 1u);
        // Une tuile : ses points tombent presque tous dans la même maille (tracés gardés d'un point à l'autre).
        std::array<std::uint32_t, Planetology::TileGpuInputs::RiverWords> words{};
        std::array<double, 4> tileMicro{};
        for (std::uint32_t extra = 0; extra < 4; ++extra) {
            const auto tileBegin = std::chrono::steady_clock::now();
            std::uint32_t tiles = 0;
            for (std::uint32_t node = 0; node < map.GetNodeCount() && tiles < 200; node += 13) {
                if (map.GetCanonical(node) == node && map.GetFlow(node) >= static_cast<float>(riverSettings.minFlow)) {
                    Planetology::GetTileRivers(*carved, Planetology::FindTile(map.GetNodeDirection(node), map.GetLevel() + 1 + 2 * extra), words);
                    ++tiles;
                }
            }
            tileMicro[extra] = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - tileBegin).count() / std::max(tiles, 1u);
        }
        std::printf("  rivières : une tuile sur une rivière, niveaux +1/+3/+5/+7 : %.0f / %.0f / %.0f / %.0f µs\n", tileMicro[0],
                    tileMicro[1], tileMicro[2], tileMicro[3]);
        std::printf("  rivières : %u points au fond d'un lit, %u loin de tout ; %.2f µs par point, %.2f près d'une rivière (somme %.0f)\n",
                    riverNodes, dryNodes, micro, nearMicro, sum);
    }

    // Temps de calcul d'une planète de 200 km (256 mailles par face), pour suivre le coût.
    const Planetology::Terrain large(200000.0, 4500.0, 3);
    Planetology::ErosionSettings largeSettings;
    largeSettings.sea = true;
    largeSettings.seaHeight = -0.1 * 4500.0;
    const auto begin = std::chrono::steady_clock::now();
    const ErosionMap big = ErosionMap::Build(large, largeSettings);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
    std::printf("  érosion 200 km : %u mailles par face, %.2f s\n", big.GetResolution(), seconds);
    CHECK(big.GetResolution() == 256);
    return true;
}
