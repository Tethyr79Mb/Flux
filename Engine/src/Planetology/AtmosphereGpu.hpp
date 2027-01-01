#pragma once

#include "Flux/Planetology/Atmosphere.hpp"

#include <array>

namespace Flux::Planetology {
    // Atmosphère de la planète la plus proche, telle que la lisent les shaders (AtmosphereData dans
    // shaders/Atmosphere.slang, mêmes calculs que Flux/Planetology/Atmosphere.hpp). mie[3] (le haut) à 0 : aucune.
    struct AtmosphereGpu
    {
        std::array<float, 4> center{};   // xyz : centre de la planète relatif à la caméra ; w : rayon du sol
        std::array<float, 4> rayleigh{}; // rgb : diffusion au sol ; w : 1 / hauteur d'échelle
        // x : extinction au sol ; y : 1 / hauteur d'échelle ; z : part du voile retirée devant le sol, caméra dans l'espace
        // (PlanetComponent::spaceClarity, 0 au sol) ; w : rayon du haut
        std::array<float, 4> mie{};
        // x : intensité de la lumière diffusée ; y : 1 si la caméra est dans l'air (tables de l'air calculées) ;
        // z : rayon du sol le plus bas possible (creux du relief, ou la mer) : seul un regard qui le touche finit au sol ;
        // w : log(1 + distance la plus longue dans l'air / AtmosphereAirNear), pour les tranches de la table de l'air
        std::array<float, 4> scale{};
        std::array<float, 4> mieScattering{}; // rgb : diffusion des poussières au sol (1/m), par couleur
        std::array<float, 4> mieAnisotropy{}; // rgb : g de Henyey-Greenstein, par couleur
        std::array<std::array<float, 4>, AtmosphereAmbientSize> ambient{}; // rgb (ComputeAtmosphereAmbient)
    };
    static_assert(sizeof(AtmosphereGpu) == 6 * 16 + AtmosphereAmbientSize * 16);
}
