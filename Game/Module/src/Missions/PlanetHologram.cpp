#include "Missions/PlanetHologram.hpp"

#include <Flux/Planetology/Planet.hpp>
#include <Flux/Scene/Components/Planet.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace Game {
    using namespace Flux;
    using Math::Vector3d;
    using Math::Vector3f;

    namespace {
        constexpr double Tilt = 24.0 * std::numbers::pi / 180.0;
        constexpr double MaxLean = 52.0 * std::numbers::pi / 180.0;

        Vector3f ToVector(const Math::LinearColor& color) { return {color.r, color.g, color.b}; }
        Vector3f Mix(const Vector3f& a, const Vector3f& b, float t) { return a + (b - a) * std::clamp(t, 0.0f, 1.0f); }
        float Smooth(float from, float to, float value) {
            const float t = std::clamp((value - from) / (to - from), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }
        std::uint8_t Encode(float linear) {
            return static_cast<std::uint8_t>(std::lround(255.0f * Math::LinearColor::LinearToSrgb(std::clamp(linear, 0.0f, 1.0f))));
        }

        // Couleur du sol, simplifiée du climat de la planète (shaders/PlanetGround.slang) : assez pour la reconnaître.
        Vector3f GroundColor(const PlanetComponent& planet, double height, double latitudeSine) {
            const float relief = std::max(planet.relief, 1.0f);
            const float level = static_cast<float>(height) / relief;
            if (!planet.zones) {
                return ToVector(planet.color) * (0.8f + 0.5f * level);
            }
            const float pole = static_cast<float>(latitudeSine * latitudeSine);
            const float temperature = planet.temperature + (planet.poleTemperature - planet.temperature) * pole
                                      - 6.5f * static_cast<float>(std::max(height, 0.0)) / 1000.0f;
            const float dry = planet.dryClimate ? 1.0f : Smooth(0.75f, 0.1f, planet.humidity) * Smooth(0.45f, 0.1f, pole);
            // L'herbe est sombre vue de l'espace ; éclaircie, elle se distingue de la mer.
            const Vector3f plain = Mix(ToVector(planet.grassColor) * 2.6f, ToVector(planet.sandColor) * 0.8f, dry);
            const Vector3f land = Mix(plain, ToVector(planet.color), Smooth(0.15f, 0.5f, level));
            return Mix(land, ToVector(planet.snowColor), Smooth(planet.frostTemperature, planet.frostTemperature - 9.0f, temperature));
        }
    }

    HologramView MakeHologramView(const Vector3d& station, const Vector3d& target) {
        const double distance = Math::Length(station);
        const Vector3d side = distance > 1.0 ? station / distance : Vector3d{1.0, 0.0, 0.0};
        // Part de target perpendiculaire à la station ; sans elle, le haut du monde (le nord des planètes).
        Vector3d above = target - side * Math::Dot(side, target);
        if (Math::Length(above) < 0.02 * std::max(distance, 1.0)) {
            const Vector3d north = std::abs(side.y) < 0.95 ? Vector3d{0.0, 1.0, 0.0} : Vector3d{0.0, 0.0, 1.0};
            above = north - side * Math::Dot(side, north);
        }
        above = Math::Normalize(above);
        // Vue par un pôle (station et but près de l'équateur), la planète ne montrerait que sa glace : la vue bascule autour de
        // la station vers l'équateur. Le but s'en trouve un peu rapproché à l'écran, sa distance est écrite à côté.
        const Vector3d axis = Math::Cross(side, above);
        const double tilt = MaxLean * std::abs(axis.y) * (axis.y * above.y > 0.0 ? 1.0 : -1.0);
        above = above * std::cos(tilt) + axis * std::sin(tilt);
        // La station un peu sous l'horizontale : le trajet monte vers le but.
        HologramView view;
        view.right = side * std::cos(Tilt) + above * std::sin(Tilt);
        view.up = above * std::cos(Tilt) - side * std::sin(Tilt);
        view.back = Math::Cross(view.right, view.up);
        return view;
    }

    ImageData DrawPlanetHologram(const PlanetComponent& planet, const CraterComponent* craters, const Math::Quaternionf& rotation,
                                 const HologramView& view, int size) {
        const Planetology::Terrain terrain(planet, craters);
        const auto side = static_cast<std::size_t>(size);
        const double radius = static_cast<double>(size) * HologramDiscShare; // pixels
        // Octaves plus fines qu'un pixel : du bruit, et du temps perdu.
        const double pixelsPerFace = 0.5 * std::numbers::pi * radius;
        const auto level = static_cast<std::uint32_t>(std::max(0.0, std::ceil(std::log2(pixelsPerFace / Planetology::TileQuads))));
        const std::uint32_t octaves = terrain.GetOctaves(level);
        const double sea = planet.ocean ? planet.seaLevel * 0.01 * planet.relief : -1.0e12;

        const Math::Quaternionf toPlanet = rotation.Conjugate();
        std::vector<float> heights(side * side, 0.0f);
        std::vector<float> latitudes(side * side, 0.0f);
        const auto offset = [&](std::size_t index) { return (static_cast<double>(index) + 0.5 - 0.5 * static_cast<double>(size)) / radius; };
        for (std::size_t row = 0; row < side; ++row) {
            for (std::size_t column = 0; column < side; ++column) {
                double x = offset(column);
                double y = -offset(row);
                // Un pixel de plus que le disque : la pente se calcule aussi sur son bord.
                const double reach = std::hypot(x, y);
                if (reach > 1.0 + 2.0 / radius) {
                    continue;
                }
                if (reach > 1.0) {
                    x /= reach;
                    y /= reach;
                }
                const double z = std::sqrt(std::max(0.0, 1.0 - x * x - y * y));
                const Vector3d direction = Math::Normalize(toPlanet.Rotate(view.right * x + view.up * y + view.back * z));
                const std::size_t index = row * side + column;
                heights[index] = static_cast<float>(terrain.GetHeight(direction, octaves));
                latitudes[index] = static_cast<float>(direction.y);
            }
        }

        ImageData image{{size, size}, std::vector<std::uint8_t>(side * side * 4)};
        const Vector3f light = Math::Normalize(Vector3f{-0.55f, 0.6f, 0.62f});
        const Vector3f glow{0.10f, 0.62f, 0.78f};
        // Relief exagéré : à l'échelle, les montagnes feraient moins d'un pixel.
        const float steepness = 0.045f * static_cast<float>(radius) / std::max(planet.relief, 1.0f);
        for (std::size_t row = 0; row < side; ++row) {
            for (std::size_t column = 0; column < side; ++column) {
                const auto x = static_cast<float>(offset(column));
                const auto y = static_cast<float>(-offset(row));
                const float reach = std::hypot(x, y);
                const float outside = (reach - 1.0f) * static_cast<float>(radius); // pixels hors du disque
                // Halo de l'air, éteint avant le bord de l'image.
                const float halo = 0.75f * std::exp(-std::max(outside, 0.0f) / (0.055f * static_cast<float>(radius)))
                                   * Smooth(0.5f / HologramDiscShare, 1.02f, reach);
                Vector3f color = glow;
                float alpha = halo;
                if (outside < 1.0f) {
                    const std::size_t index = row * side + column;
                    const double height = heights[index];
                    const bool water = height < sea;
                    const float z = std::sqrt(std::max(0.0f, 1.0f - reach * reach));
                    Vector3f normal{x, y, z};
                    if (!water && reach < 0.995f) {
                        const auto at = [&](std::size_t r, std::size_t c) { return std::max(heights[r * side + c], static_cast<float>(sea)); };
                        normal.x -= (at(row, column + 1) - at(row, column - 1)) * steepness;
                        normal.y -= (at(row - 1, column) - at(row + 1, column)) * steepness;
                        normal = Math::Normalize(normal);
                    }
                    const float shade = 0.16f + 1.0f * std::max(0.0f, Math::Dot(normal, light));
                    Vector3f surface;
                    if (water) {
                        // Côte claire : elle dessine les continents.
                        const float depth = static_cast<float>(sea - height) / std::max(planet.relief, 1.0f);
                        surface = Mix({0.05f, 0.24f, 0.29f}, {0.008f, 0.045f, 0.065f}, Smooth(0.0f, 0.12f, depth));
                    } else {
                        // Couleurs à demi effacées dans le bleu-vert de l'hologramme.
                        const Vector3f ground = GroundColor(planet, height, latitudes[index]);
                        const float luma = 0.2126f * ground.x + 0.7152f * ground.y + 0.0722f * ground.z;
                        surface = Mix(ground, Vector3f{0.62f, 1.12f, 1.16f} * luma, 0.55f) * 1.25f;
                    }
                    const float rim = std::pow(1.0f - z, 3.0f);
                    const Vector3f disc = surface * shade + glow * (0.03f + 0.75f * rim);
                    const float cover = std::clamp(0.5f - outside, 0.0f, 1.0f); // bord adouci sur un pixel
                    const float total = cover + halo * (1.0f - cover);
                    color = (disc * cover + glow * (halo * (1.0f - cover))) / std::max(total, 1.0e-4f);
                    alpha = total;
                }
                std::uint8_t* pixel = &image.rgba[(row * side + column) * 4];
                pixel[0] = Encode(color.x);
                pixel[1] = Encode(color.y);
                pixel[2] = Encode(color.z);
                pixel[3] = static_cast<std::uint8_t>(std::lround(255.0f * std::clamp(alpha, 0.0f, 1.0f)));
            }
        }
        return image;
    }
}
