#include "Flux/Planetology/PlanetLight.hpp"

#include "Flux/Scene/Components.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Flux::Planetology {
    namespace {
        Math::LinearColor Mix(const Math::LinearColor& a, const Math::LinearColor& b, float t) {
            return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t};
        }
    }

    Math::LinearColor EstimateSpaceAlbedo(const PlanetComponent& planet, const CloudsComponent* clouds) {
        // Terres : la roche des pentes et des montagnes, ailleurs le climat (désert de sable, terre nue, prairie).
        Math::LinearColor land = planet.color;
        if (planet.zones) {
            const float humidity = std::clamp(planet.humidity, 0.0f, 1.0f);
            const Math::LinearColor plains = humidity < 0.5f ? Mix(planet.sandColor, planet.soilColor, humidity * 2.0f)
                                                             : Mix(planet.soilColor, planet.grassColor, humidity * 2.0f - 1.0f);
            land = Mix(plains, planet.color, 0.3f);
            // Calottes : d'autant plus grandes que les pôles sont froids (rien au-dessus de 0 °C).
            const float caps = std::clamp(-planet.poleTemperature / 300.0f, 0.0f, 0.15f);
            land = Mix(land, planet.snowColor, caps);
        }
        // Mer : la moitié de la surface au niveau zéro (relief symétrique), plus quand elle monte. Sa couleur de fond
        // plus le reflet du ciel et du soleil (5 % en moyenne).
        Math::LinearColor surface = land;
        if (planet.ocean) {
            const float sea = std::clamp(0.5f + planet.seaLevel * 0.005f, 0.0f, 0.95f);
            const Math::LinearColor water{planet.waterColor.r + 0.05f, planet.waterColor.g + 0.05f, planet.waterColor.b + 0.05f};
            surface = Mix(land, water, sea);
        }
        if (clouds) {
            const float cover = std::clamp(clouds->coverage, 0.0f, 1.0f) * std::clamp(clouds->opacity, 0.0f, 1.0f);
            // Les plus épais renvoient 70 à 80 % de la lumière, les bords et les voiles bien moins : 50 % en moyenne
            // (la Terre, deux tiers couverts, a un albédo de 0,3).
            const Math::LinearColor top{clouds->color.r * 0.5f, clouds->color.g * 0.5f, clouds->color.b * 0.5f};
            surface = Mix(surface, top, cover);
        }
        // L'air : il diffuse vers l'espace une part de la lumière dans sa couleur (une Terre sans nuages ni sol
        // paraîtrait d'albédo 0,1 environ, bleu), et en retire d'autant au sol.
        const float air = std::clamp(planet.atmosphere, 0.0f, 1.0f) * 0.1f;
        const float skyMax = std::max({planet.skyColor.r, planet.skyColor.g, planet.skyColor.b, 1.0e-3f});
        return {surface.r * (1.0f - air) + air * planet.skyColor.r / skyMax, surface.g * (1.0f - air) + air * planet.skyColor.g / skyMax,
                surface.b * (1.0f - air) + air * planet.skyColor.b / skyMax};
    }

    Math::LinearColor GetSpaceAlbedo(const PlanetComponent& planet, const CloudsComponent* clouds) {
        if (planet.autoSpaceAlbedo) {
            return EstimateSpaceAlbedo(planet, clouds);
        }
        const Math::LinearColor& a = planet.spaceAlbedo;
        return {std::clamp(a.r, 0.0f, 1.0f), std::clamp(a.g, 0.0f, 1.0f), std::clamp(a.b, 0.0f, 1.0f)};
    }

    float PlanetLitShare(float cosSun, float sinAngle) {
        const float c = std::clamp(cosSun, -1.0f, 1.0f);
        const float g = std::acos(c);
        // Phase de Lambert : flux renvoyé vers le point par la sphère éclairée, rapporté à son aire apparente.
        const float far = (2.0f / 3.0f) * ((std::numbers::pi_v<float> - g) * c + std::sin(g)) / std::numbers::pi_v<float>;
        const float near = std::max(c, 0.0f);
        return far + (near - far) * std::clamp(sinAngle, 0.0f, 1.0f);
    }

    float SphereIrradiance(float cosTheta, float sinSquared) {
        // Au ras du sol, sinSquared = 1 : la cotangente s'annule, bornée pour garder la formule finie.
        const float s = std::clamp(sinSquared, 0.0f, 0.9999f);
        const float c = std::clamp(cosTheta, -1.0f, 1.0f);
        if (c * c > s) {
            return s * std::max(c, 0.0f); // toute la sphère au-dessus de l'horizon de la face
        }
        const float sinTheta = std::max(std::sqrt(1.0f - c * c), 1.0e-4f);
        const float x = std::sqrt(1.0f / s - 1.0f);
        const float y = std::clamp(-x * c / sinTheta, -1.0f, 1.0f);
        const float q = sinTheta * std::sqrt(1.0f - y * y);
        return std::max(((c * std::acos(y) - x * q) * s + std::atan2(q, x)) / std::numbers::pi_v<float>, 0.0f);
    }

    float SunOutsidePlanet(float separation, float planetAngle, float sunAngle) {
        const float width = std::max(sunAngle, 1.0e-3f);
        const float t = std::clamp((separation - planetAngle + width) / (2.0f * width), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }
}
