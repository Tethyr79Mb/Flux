#include "Planetology/PlanetGpu.hpp"

#include "Flux/Planetology/Planet.hpp"
#include "Flux/Planetology/PlanetLight.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Planetology/TreeSowing.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>

namespace Flux::Planetology {
    PlanetGpu MakePlanetGpu(const PlanetComponent& planet, bool textured, float lawnDistance) {
        // Son sol, lu par fragmentPlanet ; sans zones, roche partout.
        const float roughness = std::clamp(planet.roughness, 0.0f, 1.0f);
        // Avec les textures du sol, la teinte de chaque matière à la place de sa couleur.
        const auto material = [&](const Math::LinearColor& color, const Math::LinearColor& tint, float materialRoughness) {
            if (textured) {
                return std::array{tint.r, tint.g, tint.b, materialRoughness};
            }
            return planet.zones ? std::array{color.r, color.g, color.b, materialRoughness}
                                : std::array{planet.color.r, planet.color.g, planet.color.b, roughness};
        };
        PlanetGpu data{{std::max(planet.radius, 1.0f), planet.relief, planet.snowLevel * 0.01f * planet.relief, 0.0f},
                       material(planet.color, planet.rockTint, roughness),
                       material(planet.grassColor, planet.grassTint, 0.95f),
                       material(planet.sandColor, planet.sandTint, 0.9f),
                       material(planet.snowColor, planet.snowTint, 0.55f),
                       {planet.waterColor.r, planet.waterColor.g, planet.waterColor.b, 0.0f},
                       material(planet.soilColor, planet.soilTint, 0.95f),
                       {planet.temperature, planet.poleTemperature, std::clamp(planet.humidity, 0.0f, 1.0f),
                       textured ? 1.0f : 0.0f},
                       {planet.seaLevel * 0.01f * planet.relief, std::max(planet.beachHeight, 0.0f), planet.zones ? 0.0f : 1.0f,
                       std::clamp(planet.lithologyTint, 0.0f, 1.0f)}};
        data.shape[3] = lawnDistance; // le sol s'y assombrit entre les touffes (PlanetGBuffer)
        // Strates de la roche (RockStrata dans PlanetRock.slang) ; pas sur les planètes sans zones (lunes : régolithe).
        if (planet.zones && planet.strata > 0.0f) {
            data.strata = {std::min(planet.strata, 1.0f), std::max(planet.strataThickness, 0.2f),
                           std::max(planet.strataFolds, 0.0f), 0.0f};
        }
        data.rocks = {planet.rockLine * 0.01f * planet.relief, GetRockCosine(planet),
                      std::clamp(planet.litter, 0.0f, 2.0f), std::clamp(planet.dryGround, 0.0f, 2.0f)};
        // Textures du sol à plusieurs échelles : la plus petite en puissance de 2 (de 1 à 8 m), pour que ses
        // quatre tailles (x1 à x64) divisent GroundPeriod un nombre pair de fois (pavage sans couture entre tuiles).
        const float groundScale = std::exp2(std::round(std::log2(std::clamp(planet.groundScale, 1.0f, 8.0f))));
        const float scaleDistance = std::clamp(planet.groundScaleDistance, 5.0f, 500.0f);
        data.ground = {groundScale, scaleDistance,
                       std::max(planet.groundAverageDistance, 2.0f * scaleDistance),
                       std::clamp(planet.groundMacroTint, 0.0f, 2.0f)};
        data.shallowWater = {planet.shallowWaterColor.r, planet.shallowWaterColor.g, planet.shallowWaterColor.b,
                             std::max(planet.shallowWaterDepth, 0.5f)};
        data.dry = {planet.dryClimate ? 1.0f : 0.0f, planet.frostTemperature,
                    std::clamp(planet.spaceVegetation, 0.0f, 2.0f), std::clamp(planet.spaceColors, 0.0f, 2.0f)};
        return data;
    }

    void SetPlanetLight(PlanetGpu& data, const PlanetComponent& planet, const CraterComponent* craters, const ErosionComponent* erosion,
                        const CloudsComponent* clouds, const Math::Vector3d& position) {
        // Lumière qu'elle renvoie sur les vaisseaux et les lunes (PlanetBounce dans Mesh.slang). Le soleil caché
        // derrière son sol le plus bas : jamais d'ombre de trop sur une plaine au couchant.
        const double lowest = std::max(static_cast<double>(planet.radius) - planet.relief
                                           - GetCraterDepth(planet, craters, erosion), 1.0);
        const Math::LinearColor albedo = GetSpaceAlbedo(planet, clouds);
        data.body = {static_cast<float>(position.x), static_cast<float>(position.y),
                     static_cast<float>(position.z), static_cast<float>(lowest)};
        data.light = {albedo.r, albedo.g, albedo.b,
                      planet.atmosphere > 0.0f ? std::max(planet.atmosphereHeight, 100.0f) : 0.0f};
    }

    void SetPlanetRim(PlanetGpu& data, const PlanetComponent& planet, const RimLightComponent& rim, float scale, const Math::Vector3d& position) {
        // Lumière de contour sur les corps sans air seulement : une atmosphère dessine déjà son halo vu de l'espace
        // (ciel et air du sol, diffusion multiple), un contour ajouté le doublait et brillait aussi côté nuit.
        // Effacée sous 5 % du rayon : au sol, presque tout le terrain est vu de biais et la prenait en plein.
        if (rim.intensity > 0.0f && planet.atmosphere <= 0.0f) {
            const double radius = std::max(static_cast<double>(planet.radius), 1.0);
            const double rimStart = 0.05 * radius;
            const double above = Math::Length(position) - radius;
            const double rimFade = std::clamp((above - rimStart) / rimStart, 0.0, 1.0);
            const float intensity = rim.intensity * scale * static_cast<float>(rimFade * rimFade * (3.0 - 2.0 * rimFade));
            if (intensity > 0.0f) {
                data.rim = {rim.color.r * intensity, rim.color.g * intensity, rim.color.b * intensity,
                            std::max(rim.sharpness, 0.5f)};
            }
        }
    }

    void SetPlanetForests(PlanetGpu& data, const VegetationSet& biomes, float start) {
        // Selon les biomes ; elles s'arrêtent sur les pentes trop raides pour toutes les espèces.
        float slope = 0.0f;
        for (const VegetationSet::Species& species : biomes.species) {
            slope = std::max(slope, species.maxSlope);
        }
        const auto count = std::min<std::size_t>(biomes.biomes.size(), VegetationSet::MaxBiomes);
        data.forest = {static_cast<float>(count), 1.0f, std::cos(slope * (std::numbers::pi_v<float> / 180.0f)),
                       start};
        std::copy_n(biomes.biomes.begin(), count, data.biomes.begin());
    }

    void SetPlanetClouds(PlanetGpu& data, const PlanetComponent& planet, const CloudsComponent& clouds, const Math::Vector3d& position,
                         const Math::Quaternionf& rotation, double seconds, std::uint32_t weatherLayer) {
        const float coverage = std::clamp(clouds.coverage, 0.0f, 1.0f);
        const float opacity = std::clamp(clouds.opacity, 0.0f, 1.0f);
        if (coverage <= 0.0f || opacity <= 0.0f) {
            return;
        }
        const double radius = std::max(planet.radius, 1.0f) + std::max(clouds.altitude, 0.0f);
        // Dérive : l'angle parcouru depuis le lancement, en double (les secondes grandissent sans fin) et ramené à un
        // tour pour le float. Vers l'est : autour de +y, dans le sens direct vu du pôle nord.
        const double drift = std::fmod(seconds * static_cast<double>(clouds.speed) / radius, 2.0 * std::numbers::pi);
        // Forme vue de haut : en entier au-dessus de la couche du sol, plus du tout aux deux tiers de l'altitude des
        // nuages. Entre les deux, le mélange se fait pendant que l'on traverse la couche : vus de côté, à leur hauteur, les
        // nuages du sol ne sont que des traits. En dessous, exactement les nuages du sol.
        const double aboveStart = -std::max(static_cast<double>(clouds.altitude), 0.0) / 3.0;
        const float thickness = std::max(clouds.thickness, 10.0f);
        const double way = std::clamp((Math::Length(position) - radius - aboveStart) / (thickness - aboveStart), 0.0, 1.0);
        const float above = clouds.spaceRelief > 0.0f ? static_cast<float>(way * way * (3.0 - 2.0 * way)) : 0.0f;
        data.clouds = {static_cast<float>(position.x), static_cast<float>(position.y),
                       static_cast<float>(position.z), static_cast<float>(radius)};
        data.cloudRotation = {rotation.x, rotation.y, rotation.z, rotation.w};
        data.cloudShape = {coverage, opacity, 1.0f / std::max(clouds.size, 100.0f), static_cast<float>(drift)};
        data.cloudColor = {clouds.color.r, clouds.color.g, clouds.color.b, thickness * (1.0f + above * (std::max(clouds.spaceRelief, 1.0f) - 1.0f))};
        // Aux extrêmes, la carte s'efface : une couverture de 1 reste un ciel couvert partout, une de 0,05 reste rare.
        const float contrast = 0.75f * std::clamp(clouds.weatherContrast, 0.0f, 2.0f) * std::min(5.0f * coverage * (1.0f - coverage), 1.0f);
        data.cloudRegions = {static_cast<float>(weatherLayer), contrast, thickness, above};
    }
}
