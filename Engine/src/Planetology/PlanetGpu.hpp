#pragma once

#include "Flux/Math/Quaternion.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Planetology/VegetationLibrary.hpp"

#include <array>
#include <cstdint>

namespace Flux {
    struct CloudsComponent;
    struct CraterComponent;
    struct ErosionComponent;
    struct PlanetComponent;
    struct RimLightComponent;
}

namespace Flux::Planetology {
    // Sol d'une planète tel que le lit fragmentPlanet (PlanetData dans shaders/Mesh.slang).
    struct PlanetGpu
    {
        std::array<float, 4> shape{}; // rayon, relief, altitude de la neige (m) ; w : portée de l'herbe (m, 0 : aucune)
        std::array<float, 4> rock{};  // couleur linéaire (avec les textures du sol : teinte) ; w : rugosité
        std::array<float, 4> grass{};
        std::array<float, 4> sand{};
        std::array<float, 4> snow{};
        std::array<float, 4> water{}; // couleur linéaire ; w : rayon de la surface de l'océan (0 : aucun)
        std::array<float, 4> soil{};
        std::array<float, 4> climate{}; // température à l'équateur, aux pôles (°C), humidité, 1 si textures du sol (GroundTextures)
        std::array<float, 4> beach{};   // altitude du niveau de la mer, hauteur de la plage au-dessus (m) ; z : 1 sans zones (roche partout)
        std::array<float, 4> rim{};     // couleur x intensité de la lumière de contour ; w : finesse (0 : aucune)
        std::array<float, 4> strata{};  // strates de la roche : force (0 : aucune), épaisseur d'un banc, hauteur des plis (m)
        // Roche : altitude de l'étage rocheux (m), cosinus de la pente où elle commence (RockStart dans PlanetClimate.slang) ;
        // z, w : part de la litière des forêts et de la terre sèche (PlanetComponent::litter, dryGround ; 0 : aucune).
        std::array<float, 4> rocks{1.0e30f, 0.0f, 0.0f, 0.0f};
        // Textures du sol (SampleGroundScales) : plus petite échelle (m), distance où elle passe à la suivante (m), début
        // de la couleur moyenne (m), force des variations de teinte.
        std::array<float, 4> ground{};
        // Nuages (CloudsComponent) : centre de la planète relatif à la caméra et rayon de leur couche (w, 0 : aucun) ;
        // rotation de la planète (quaternion) ; couverture, opacité, 1 / taille des formations, angle de dérive ; couleur et
        // épaisseur de la couche (w, m).
        std::array<float, 4> clouds{};
        std::array<float, 4> cloudRotation{0.0f, 0.0f, 0.0f, 1.0f};
        std::array<float, 4> cloudShape{};
        std::array<float, 4> cloudColor{};
        // Carte météo des nuages (WeatherMap) : son étage ; écart de couverture entre ses régions et la moyenne (0 : pas lue).
        // z : épaisseur de la couche vue du sol (m) ; w : part de la forme vue de haut (0 au sol, 1 depuis l'espace).
        std::array<float, 4> cloudRegions{};
        // Forêts (VegetationComponent) : nombre de biomes, 1 s'il y a des forêts, cosinus de la pente maximale, distance
        // où leur couleur commence sur le sol ; les biomes (VegetationLibrary).
        std::array<float, 4> forest{};
        std::array<BiomeGpu, VegetationSet::MaxBiomes> biomes{};
        // Lumière renvoyée (Flux/Planetology/PlanetLight.hpp) : centre de la planète relatif à la caméra et rayon de
        // son sol le plus bas (w, qui cache le soleil) ; albédo vu de l'espace et hauteur de l'air (w, m, 0 : sans air)
        // sur laquelle le rebond du sol d'avant passe à cet albédo.
        std::array<float, 4> body{};
        std::array<float, 4> light{};
        // Eau près du bord (PlanetComponent::shallowWaterColor) ; w : profondeur du dégradé vers water (m).
        std::array<float, 4> shallowWater{};
        // Climat (PlanetComponent::dryClimate, frostTemperature) : 1 si sec ; température sous laquelle il neige (°C).
        std::array<float, 4> dry{0.0f, -2.0f, 0.0f, 0.0f};
    };
    static_assert(sizeof(PlanetGpu) == 368 + 96 * VegetationSet::MaxBiomes);

    // Son sol, son eau et son climat, sans rien de ce qui dépend de la caméra. textured : les textures du sol sont là, les
    // teintes remplacent les couleurs. lawnDistance : distance jusqu'où une pelouse instanciée garde tous ses brins (m), 0
    // sans elle.
    PlanetGpu MakePlanetGpu(const PlanetComponent& planet, bool textured, float lawnDistance);
    // Le reste, position et rotation relatives à la caméra. Lumière qu'elle renvoie et ombre qu'elle fait.
    void SetPlanetLight(PlanetGpu& data, const PlanetComponent& planet, const CraterComponent* craters, const ErosionComponent* erosion,
                        const CloudsComponent* clouds, const Math::Vector3d& position);
    // Lumière de contour (corps sans air) ; scale : 1 / pré-exposition de l'image.
    void SetPlanetRim(PlanetGpu& data, const PlanetComponent& planet, const RimLightComponent& rim, float scale, const Math::Vector3d& position);
    // Couleur des forêts sur le sol au loin, à partir de `start` mètres.
    void SetPlanetForests(PlanetGpu& data, const VegetationSet& biomes, float start);
    // Couche de nuages ; seconds : depuis le lancement, pour la dérive ; weatherLayer : WeatherMap::Use.
    void SetPlanetClouds(PlanetGpu& data, const PlanetComponent& planet, const CloudsComponent& clouds, const Math::Vector3d& position,
                         const Math::Quaternionf& rotation, double seconds, std::uint32_t weatherLayer);
}
