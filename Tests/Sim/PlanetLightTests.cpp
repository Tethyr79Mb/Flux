// Lumière renvoyée par une planète (Flux/Planetology/PlanetLight.hpp) : l'approximation comparée à une intégration
// exacte sur la sphère éclairée (Monte-Carlo), égale au rebond du sol plat au ras du sol, phase de Lambert de loin ;
// éclipse du soleil ; albédo estimé plausible.
#include "Check.hpp"

#include "Flux/Planetology/PlanetLight.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <random>

using namespace Flux;

namespace {
    struct V
    {
        double x, y, z;
    };
    double Dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

    // Éclairement exact (unités du moteur, albédo 1, soleil d'éclairement 1) reçu par la face de normale n, au point
    // (0, 0, d) au-dessus d'une sphère de rayon 1 éclairée depuis la direction toSun : directions tirées dans le cône
    // de la sphère, chacune voit un point du sol de luminance max(0, m·s) / π (Lambert).
    double ExactIrradiance(double d, V toSun, V n, std::mt19937& random) {
        std::uniform_real_distribution<double> unit(0.0, 1.0);
        const double cosAngle = std::sqrt(1.0 - 1.0 / (d * d));
        const double solidAngle = 2.0 * std::numbers::pi * (1.0 - cosAngle);
        constexpr int Samples = 50000;
        double sum = 0.0;
        for (int i = 0; i < Samples; ++i) {
            const double cz = 1.0 - unit(random) * (1.0 - cosAngle);
            const double sz = std::sqrt(1.0 - cz * cz);
            const double phi = 2.0 * std::numbers::pi * unit(random);
            const V w{sz * std::cos(phi), sz * std::sin(phi), -cz};
            const double b = d * w.z;
            const double t = -b - std::sqrt(std::max(b * b - (d * d - 1.0), 0.0));
            const V m{t * w.x, t * w.y, d + t * w.z};
            sum += std::max(Dot(m, toSun), 0.0) / std::numbers::pi * std::max(Dot(w, n), 0.0);
        }
        return solidAngle * sum / Samples;
    }

    // Le calcul du shader (PlanetLight dans Mesh.slang), albédo et soleil à 1.
    double Approximate(double d, V toSun, V n) {
        const float sinAngle = static_cast<float>(1.0 / d);
        return Planetology::PlanetLitShare(static_cast<float>(toSun.z), sinAngle)
               * Planetology::SphereIrradiance(static_cast<float>(-n.z), sinAngle * sinAngle);
    }
}

bool RunPlanetLightTests() {
    std::mt19937 random(5);
    constexpr double Pi = std::numbers::pi;

    // Partout (du ras du sol à 10 rayons, du plein jour à la nuit, faces tournées de toutes parts) : écart sous 6 % de
    // l'éclairement d'une sphère uniforme à cette distance (le maximum possible).
    for (const double d : {1.001, 1.05, 1.2, 2.0, 10.0}) {
        for (const double sunDegrees : {0.0, 60.0, 90.0, 120.0, 180.0}) {
            const double a = sunDegrees * Pi / 180.0;
            const V toSun{std::sin(a), 0.0, std::cos(a)};
            for (const double tilt : {0.0, 45.0, 90.0, 135.0}) {
                for (const double azimuth : {0.0, 90.0, 180.0}) {
                    const double t = tilt * Pi / 180.0;
                    const double p = azimuth * Pi / 180.0;
                    const V n{std::sin(t) * std::cos(p), std::sin(t) * std::sin(p), -std::cos(t)};
                    const double exact = ExactIrradiance(d, toSun, n, random);
                    if (std::abs(exact - Approximate(d, toSun, n)) > 0.06 / (d * d)) {
                        std::printf("  distance %.3f, soleil %.0f°, face %.0f°/%.0f° : exact %.4f, calculé %.4f\n", d, sunDegrees,
                                    tilt, azimuth, exact, Approximate(d, toSun, n));
                        CHECK(false);
                    }
                }
            }
        }
    }

    // Au sol : le rebond du sol plat d'avant (soleil au cosinus sous le point, 0,5 - 0,5 n·haut).
    for (const float c : {-0.3f, 0.2f, 0.7f, 1.0f}) {
        CHECK(std::abs(Planetology::PlanetLitShare(c, 1.0f) - std::max(c, 0.0f)) < 1.0e-6f);
    }
    for (const float c : {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f}) {
        CHECK(std::abs(Planetology::SphereIrradiance(c, 1.0f) - (0.5f + 0.5f * c)) < 0.01f);
    }
    // De très loin, face tournée vers elle : (2/3) (R/d)² en pleine phase, rien en nouvelle planète.
    CHECK(std::abs(Planetology::PlanetLitShare(1.0f, 0.0f) - 2.0f / 3.0f) < 1.0e-5f);
    CHECK(Planetology::PlanetLitShare(-1.0f, 0.0f) < 1.0e-5f);
    CHECK(std::abs(Planetology::SphereIrradiance(1.0f, 0.01f) - 0.01f) < 1.0e-6f);
    CHECK(Planetology::SphereIrradiance(-1.0f, 0.01f) == 0.0f);

    // Éclipse : soleil entièrement caché, à moitié au bord, entièrement visible.
    const float sun = 0.0047f;
    CHECK(Planetology::SunOutsidePlanet(0.5f, 0.6f, sun) == 0.0f);
    CHECK(std::abs(Planetology::SunOutsidePlanet(0.6f, 0.6f, sun) - 0.5f) < 1.0e-4f);
    CHECK(Planetology::SunOutsidePlanet(0.7f, 0.6f, sun) == 1.0f);

    // Albédo estimé : une Terre par défaut (nuages compris) entre 0,25 et 0,45, bleutée ; une lune de roche sans air
    // ni mer, sa roche ; le champ du composant quand l'estimation est décochée.
    const PlanetComponent earth{};
    const CloudsComponent clouds{};
    const Math::LinearColor e = Planetology::GetSpaceAlbedo(earth, &clouds);
    const float mean = (e.r + e.g + e.b) / 3.0f;
    CHECK(mean > 0.25f && mean < 0.45f && e.b > e.r);
    const PlanetComponent moon{.zones = false, .ocean = false, .atmosphere = 0.0f};
    const Math::LinearColor m = Planetology::GetSpaceAlbedo(moon, nullptr);
    CHECK(m == (Math::LinearColor{moon.color.r, moon.color.g, moon.color.b}));
    const PlanetComponent forced{.autoSpaceAlbedo = false, .spaceAlbedo = {0.1f, 0.2f, 0.3f}};
    CHECK(Planetology::GetSpaceAlbedo(forced, &clouds) == (Math::LinearColor{0.1f, 0.2f, 0.3f}));
    return true;
}
