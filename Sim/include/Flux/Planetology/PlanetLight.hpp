#pragma once

#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/SimExport.hpp"
#include "Flux/Math/Color.hpp"

namespace Flux {
    struct PlanetComponent;
    struct CloudsComponent;
}

// Lumière renvoyée par une planète (ou une lune) sur ce qui l'entoure : la face d'un vaisseau à l'ombre du soleil reçoit
// la lueur de la planète, selon sa taille apparente, sa part éclairée vue d'ici et sa couleur moyenne. Même calcul dans
// PlanetLight de shaders/Mesh.slang : toute modification des deux côtés. Ici : la couleur moyenne (envoyée au GPU) et
// les tests.
//
// Unités de l'éclairage du moteur (Atmosphere.hpp) : un éclairement à l'échelle du soleil, sans le 1 / π de Lambert.
namespace Flux::Planetology {
    // Couleur moyenne de la planète vue de l'espace (albédo) : sol (roche, terre, herbe, sable selon l'humidité),
    // océan, neige des pôles, nuages, plus la lueur bleutée de l'air (qui voile un peu le sol). Une estimation : le
    // champ spaceAlbedo de la planète la remplace quand autoSpaceAlbedo est décoché.
    FLUX_SIM_API Math::LinearColor EstimateSpaceAlbedo(const PlanetComponent& planet, const CloudsComponent* clouds);

    // Albédo vu de l'espace retenu : l'estimation, ou celui du composant.
    FLUX_SIM_API Math::LinearColor GetSpaceAlbedo(const PlanetComponent& planet, const CloudsComponent* clouds);

    // Moyenne de l'éclairement du soleil (son cosinus, 0 la nuit) sur la partie de la planète vue d'un point, pondérée
    // comme elle éclaire ce point. cosSun : cosinus entre la direction du point vu du centre et celle du soleil ;
    // sinAngle : sinus du rayon apparent de la planète (rayon / distance, 1 au sol). Au sol, le cosinus sous le point ;
    // de très loin, la phase d'une sphère de Lambert (2/3 en pleine phase, 0 en nouvelle). Entre les deux, un mélange
    // linéaire en sinAngle (écart sous 5 % du maximum à une intégration exacte, PlanetLightTests).
    FLUX_SIM_API float PlanetLitShare(float cosSun, float sinAngle);

    // Éclairement d'une face reçu d'une sphère de luminance 1 (sans le π : 1 pour une sphère qui remplit tout ce que
    // la face voit), coupée par l'horizon de la face (Lagarde et de Rousiers, Frostbite 2014). cosTheta : cosinus entre
    // la normale et la direction du centre ; sinSquared : sinus² du rayon apparent. Au sol (sinSquared = 1) :
    // 0,5 + 0,5 cosTheta, le rebond du sol plat d'avant.
    FLUX_SIM_API float SphereIrradiance(float cosTheta, float sinSquared);

    // Part du disque du soleil qui dépasse d'une planète : 1 hors de son ombre, 0 dedans, fondu dans la pénombre.
    // separation : angle entre le soleil et le centre de la planète vus du point ; planetAngle, sunAngle : leurs
    // rayons apparents (radians).
    FLUX_SIM_API float SunOutsidePlanet(float separation, float planetAngle, float sunAngle);
}
