#pragma once

#include <Flux/Assets/Image.hpp>
#include <Flux/Math/Quaternion.hpp>
#include <Flux/Math/Vector2.hpp>
#include <Flux/Math/Vector3.hpp>

namespace Flux {
    struct CraterComponent;
    struct PlanetComponent;
}

// Une planète vue de loin en hologramme, calculée une fois sur le CPU : la carte des missions.
namespace Game {
    // D'où l'on regarde : trois axes unitaires, z vers l'œil. De très loin, donc sans perspective.
    struct HologramView
    {
        Flux::Math::Vector3d right{1.0, 0.0, 0.0};
        Flux::Math::Vector3d up{0.0, 1.0, 0.0};
        Flux::Math::Vector3d back{0.0, 0.0, 1.0};

        // Dans le plan de l'image, y vers le haut ; même unité que point.
        Flux::Math::Vector2f Project(const Flux::Math::Vector3d& point) const {
            return {static_cast<float>(Flux::Math::Dot(right, point)), static_cast<float>(Flux::Math::Dot(up, point))};
        }
    };

    // Vue où la station (en bas à droite) et le but (au-dessus) sont dans le plan de l'image : leurs distances y sont vraies.
    // station et target sont comptés du centre de la planète ; alignés, ou sans but (target = station), la vue reste choisie.
    HologramView MakeHologramView(const Flux::Math::Vector3d& station, const Flux::Math::Vector3d& target);

    // Rayon de la planète dans son image, en part du côté : autour, le halo de l'air.
    inline constexpr float HologramDiscShare = 0.41f;

    // Image carrée de size pixels, transparente autour. Son vrai relief : continents, mers, glaces, cratères ; la carte
    // d'érosion, invisible à cette distance, n'est pas demandée. Environ une demi-seconde pour 512 : hors du fil du jeu.
    Flux::ImageData DrawPlanetHologram(const Flux::PlanetComponent& planet, const Flux::CraterComponent* craters,
                                       const Flux::Math::Quaternionf& rotation, const HologramView& view, int size);
}
