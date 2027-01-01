#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Components/Sky.hpp"

#include "Scene/Registration/Registration.hpp"

#include "Scene/Photometry.hpp"

#include <algorithm>

// Ciel, soleil, orbites et planètes (relief, nuages, végétation).
namespace Flux {
    void RegisterPlanetComponents(ComponentRegistry& registry) {
        registry.Register<SkyComponent>("sky", "Ciel")
            .Asset("image", "Panorama (vide : généré)", &SkyComponent::image, AssetType::Image)
            .Field("luminance", "Luminosité du fond (cd/m²)", &SkyComponent::luminance,
                   {.speed = 0.01, .min = 0.0, .max = 1.0e5, .decimals = 3})
            // Avant les unités physiques : 1 pour le fond par défaut.
            .ConvertedField("brightness", [](SkyComponent& sky, double brightness) {
                sky.luminance = static_cast<float>(brightness) * SkyComponent{}.luminance;
            })
            .Field("ambient", "Lumière ambiante", &SkyComponent::ambient,
                   {.speed = 0.01, .min = 0.0, .max = 100.0, .decimals = 2})
            .Field("seed", "Graine", &SkyComponent::seed, {.speed = 0.1, .min = 0.0, .max = 1.0e6, .decimals = 0})
            .Field("nebulaColor", "Nébuleuse", &SkyComponent::nebulaColor, {.alpha = false})
            .Field("nebulaColor2", "Nébuleuse (2e couleur)", &SkyComponent::nebulaColor2, {.alpha = false})
            .Field("nebula", "Densité de la nébuleuse", &SkyComponent::nebula,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("galaxy", "Bande galactique", &SkyComponent::galaxy,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("stars", "Étoiles", &SkyComponent::stars, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("starBrightness", "Éclat des étoiles", &SkyComponent::starBrightness,
                   {.speed = 0.01, .min = 0.0, .max = 10.0, .decimals = 2})
            .Field("sunElevation", "Soleil : hauteur (°)", &SkyComponent::sunElevation,
                   {.speed = 0.5, .min = -90.0, .max = 90.0, .decimals = 1})
            .Field("sunAzimuth", "Soleil : direction (°)", &SkyComponent::sunAzimuth,
                   {.speed = 0.5, .min = -360.0, .max = 360.0, .decimals = 1})
            .Field("sunColor", "Soleil : couleur", &SkyComponent::sunColor, {.alpha = false})
            .Field("sunIlluminance", "Soleil : éclairement (lux)", &SkyComponent::sunIlluminance,
                   {.speed = 100.0, .min = 0.0, .max = 1.0e7, .decimals = 0})
            .ConvertedField("sunIntensity", [](SkyComponent& sky, double intensity) {
                sky.sunIlluminance = static_cast<float>(intensity) * Photometry::LuxPerUnit;
            })
            .Field("sunSize", "Soleil : taille (°)", &SkyComponent::sunSize,
                   {.speed = 0.05, .min = 0.0, .max = 45.0, .decimals = 2})
            .Field("autoExposure", "Exposition automatique", &SkyComponent::autoExposure)
            .Field("exposure", "Exposition : décalage (stops)", &SkyComponent::exposure,
                   {.speed = 0.02, .min = -10.0, .max = 10.0, .decimals = 2})
            .Field("minEv100", "Exposition : scène la plus sombre (EV100)", &SkyComponent::minEv100,
                   {.speed = 0.05, .min = -10.0, .max = 25.0, .decimals = 1})
            .Field("maxEv100", "Exposition : scène la plus claire (EV100)", &SkyComponent::maxEv100,
                   {.speed = 0.05, .min = -10.0, .max = 25.0, .decimals = 1})
            // Bornes en stops autour de l'exposition 1, réglées pour l'ancienne échelle : elles interdisaient les
            // intérieurs éclairés par de vraies lampes. Les nouvelles bornes par défaut les remplacent.
            .RemovedField("exposureMin")
            .RemovedField("exposureMax")
            .Field("adaptationSpeed", "Exposition : vitesse d'adaptation", &SkyComponent::adaptationSpeed,
                   {.speed = 0.05, .min = 0.0, .max = 100.0, .decimals = 2})
            .Field("spaceAdaptation", "Exposition : nuit dans l'espace (stops sous le soleil)", &SkyComponent::spaceAdaptation,
                   {.speed = 0.05, .min = 0.0, .max = 20.0, .decimals = 1})
            .Field("occlusionRadius", "Occlusion ambiante : portée (m)", &SkyComponent::occlusionRadius,
                   {.speed = 0.01, .min = 0.05, .max = 20.0, .decimals = 2})
            .Field("occlusionIntensity", "Occlusion ambiante : force", &SkyComponent::occlusionIntensity,
                   {.speed = 0.01, .min = 0.0, .max = 4.0, .decimals = 2})
            .Field("occlusionFalloff", "Occlusion ambiante : fondu en fin de portée", &SkyComponent::occlusionFalloff,
                   {.speed = 0.01, .min = 0.01, .max = 1.0, .decimals = 2})
            .Field("contactShadowLength", "Ombres de contact : longueur (m)", &SkyComponent::contactShadowLength,
                   {.speed = 0.01, .min = 0.0, .max = 5.0, .decimals = 2})
            .Field("contactShadowThickness", "Ombres de contact : épaisseur des objets (m)", &SkyComponent::contactShadowThickness,
                   {.speed = 0.01, .min = 0.01, .max = 5.0, .decimals = 2});
        registry.Register<WorldComponent>("world", "Monde")
            .Field("gravity", "Gravité (m/s²)", &WorldComponent::gravity,
                   {.speed = 0.01, .min = 0.0, .max = 100.0, .decimals = 2})
            .Field("air", "Air (1 : comme sur Terre)", &WorldComponent::air,
                   {.speed = 0.01, .min = 0.0, .max = 10.0, .decimals = 2})
            .Field("terminalSpeed", "Chute max dans l'air (m/s)", &WorldComponent::terminalSpeed,
                   {.speed = 0.5, .min = 1.0, .max = 1.0e4, .decimals = 1});
        registry.Register<SunComponent>("sun", "Soleil")
            .Field("color", "Couleur du disque", &SunComponent::color, {.alpha = false})
            .Field("lightColor", "Couleur de la lumière", &SunComponent::lightColor, {.alpha = false})
            .Field("illuminance", "Éclairement (lux)", &SunComponent::illuminance,
                   {.speed = 100.0, .min = 0.0, .max = 1.0e7, .decimals = 0})
            .ConvertedField("intensity", [](SunComponent& sun, double intensity) {
                sun.illuminance = static_cast<float>(intensity) * Photometry::LuxPerUnit;
            })
            .Field("size", "Taille (°)", &SunComponent::size, {.speed = 0.01, .min = 0.0, .max = 45.0, .decimals = 2})
            .Enum("rays", "Rayons", &SunComponent::rays,
                  {{"star", "Étoile", SunRays::Star},
                   {"streak", "Trait horizontal", SunRays::Streak},
                   {"none", "Aucun", SunRays::None}});
        registry.Register<OrbitComponent>("orbit", "Orbite")
            .Field("distance", "Distance (millions de km)", &OrbitComponent::distance,
                   {.speed = 0.1, .min = 0.0, .max = 1.0e5, .decimals = 4})
            .Field("angle", "Angle (°)", &OrbitComponent::angle,
                   {.speed = 0.1, .min = -360.0, .max = 360.0, .decimals = 2})
            .Field("inclination", "Inclinaison (°)", &OrbitComponent::inclination,
                   {.speed = 0.1, .min = -90.0, .max = 90.0, .decimals = 2});
        registry.Register<PlanetComponent>("planet", "Planète")
            .Group("relief", "Relief")
            .Field("radius", "Rayon (m)", &PlanetComponent::radius,
                   {.speed = 100.0, .min = 100.0, .max = 1.0e7, .decimals = 0})
            .Field("relief", "Relief (m)", &PlanetComponent::relief,
                   {.speed = 10.0, .min = 0.0, .max = 1.0e5, .decimals = 0})
            .Field("mountainWidth", "Largeur des montagnes (m)", &PlanetComponent::mountainWidth,
                   {.speed = 100.0, .min = 1000.0, .max = 1.0e6, .decimals = 0})
            .Field("zoneWidth", "Largeur des zones (m)", &PlanetComponent::zoneWidth,
                   {.speed = 1000.0, .min = 50000.0, .max = 1.0e7, .decimals = 0})
            .Field("continentWidth", "Largeur des continents (m)", &PlanetComponent::continentWidth,
                   {.speed = 1000.0, .min = 100000.0, .max = 2.0e7, .decimals = 0})
            .Field("mountainShare", "Part des montagnes", &PlanetComponent::mountainShare,
                   {.speed = 0.01, .min = 0.05, .max = 4.0, .decimals = 2})
            .Field("hillShare", "Part des collines", &PlanetComponent::hillShare,
                   {.speed = 0.01, .min = 0.0, .max = 3.0, .decimals = 2})
            .Field("hillHeight", "Hauteur des collines", &PlanetComponent::hillHeight,
                   {.speed = 0.01, .min = 0.0, .max = 4.0, .decimals = 2})
            .Field("peakDensity", "Densité des sommets", &PlanetComponent::peakDensity,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("plainRoughness", "Rugosité des plaines", &PlanetComponent::plainRoughness,
                   {.speed = 0.01, .min = 0.0, .max = 5.0, .decimals = 2})
            .Field("reliefRoughness", "Rugosité des reliefs", &PlanetComponent::reliefRoughness,
                   {.speed = 0.01, .min = 0.0, .max = 5.0, .decimals = 2})
            .Field("gullyDepth", "Ravines", &PlanetComponent::gullyDepth,
                   {.speed = 0.01, .min = 0.0, .max = 4.0, .decimals = 2})
            .Field("gullyDetail", "Ravines : détail", &PlanetComponent::gullyDetail,
                   {.speed = 0.01, .min = 0.5, .max = 4.0, .decimals = 2})
            .Field("erosion", "Érosion", &PlanetComponent::erosion, {.speed = 0.01, .min = 0.0, .max = 5.0, .decimals = 2})
            .Field("warp", "Déformation", &PlanetComponent::warp, {.speed = 0.01, .min = 0.0, .max = 4.0, .decimals = 2})
            .Field("undulationHeight", "Ondulations : hauteur (m)", &PlanetComponent::undulationHeight,
                   {.speed = 1.0, .min = 0.0, .max = 1000.0, .decimals = 0})
            .Field("undulationWidth", "Ondulations : largeur (m)", &PlanetComponent::undulationWidth,
                   {.speed = 100.0, .min = 500.0, .max = 100000.0, .decimals = 0})
            .Field("landscapes", "Paysages par région", &PlanetComponent::landscapes,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("landscapeWidth", "Paysages : largeur (m)", &PlanetComponent::landscapeWidth,
                   {.speed = 500.0, .min = 5000.0, .max = 1.0e6, .decimals = 0})
            .Field("mesaHeight", "Plateaux : hauteur (m)", &PlanetComponent::mesaHeight,
                   {.speed = 1.0, .min = 0.0, .max = 1000.0, .decimals = 0})
            .Field("mesaWidth", "Plateaux : largeur (m)", &PlanetComponent::mesaWidth,
                   {.speed = 50.0, .min = 1000.0, .max = 200000.0, .decimals = 0})
            .Field("valeHeight", "Vallons : hauteur (m)", &PlanetComponent::valeHeight,
                   {.speed = 1.0, .min = 0.0, .max = 500.0, .decimals = 0})
            .Field("valeWidth", "Vallons : largeur (m)", &PlanetComponent::valeWidth,
                   {.speed = 50.0, .min = 500.0, .max = 50000.0, .decimals = 0})
            .Field("seed", "Graine", &PlanetComponent::seed, {.speed = 0.1, .min = 0.0, .max = 1.0e6, .decimals = 0})
            .Group("ground", "Sol")
            .Field("color", "Couleur de la roche", &PlanetComponent::color, {.alpha = false})
            .Field("roughness", "Rugosité de la roche", &PlanetComponent::roughness,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("zones", "Herbe, sable et neige", &PlanetComponent::zones)
            .Field("grassColor", "Couleur de l'herbe", &PlanetComponent::grassColor, {.alpha = false})
            .Field("sandColor", "Couleur du sable", &PlanetComponent::sandColor, {.alpha = false})
            .Field("snowColor", "Couleur de la neige", &PlanetComponent::snowColor, {.alpha = false})
            .Field("soilColor", "Couleur de la terre", &PlanetComponent::soilColor, {.alpha = false})
            .Field("rockTint", "Teinte de la texture de roche", &PlanetComponent::rockTint, {.alpha = false})
            .Field("grassTint", "Teinte de la texture d'herbe", &PlanetComponent::grassTint, {.alpha = false})
            .Field("soilTint", "Teinte de la texture de terre", &PlanetComponent::soilTint, {.alpha = false})
            .Field("sandTint", "Teinte de la texture de sable", &PlanetComponent::sandTint, {.alpha = false})
            .Field("snowTint", "Teinte de la texture de neige", &PlanetComponent::snowTint, {.alpha = false})
            .Field("lithologyTint", "Couleurs de la roche-mère", &PlanetComponent::lithologyTint,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("strata", "Strates de la roche", &PlanetComponent::strata,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("strataThickness", "Épaisseur des bancs (m)", &PlanetComponent::strataThickness,
                   {.speed = 0.05, .min = 0.2, .max = 50.0, .decimals = 2})
            .Field("strataFolds", "Plis des strates (m)", &PlanetComponent::strataFolds,
                   {.speed = 1.0, .min = 0.0, .max = 2000.0, .decimals = 0})
            .Field("rockSlope", "Roche à partir de (° de pente)", &PlanetComponent::rockSlope,
                   {.speed = 0.5, .min = 0.0, .max = 90.0, .decimals = 1})
            .Field("rockLine", "Étage rocheux à partir de (% du relief)", &PlanetComponent::rockLine,
                   {.speed = 0.5, .min = -100.0, .max = 1000.0, .decimals = 1})
            .Field("groundScale", "Taille de la plus petite image (m)", &PlanetComponent::groundScale,
                   {.speed = 0.1, .min = 1.0, .max = 8.0, .decimals = 1})
            .Field("groundScaleDistance", "Plus petite image jusqu'à (m)", &PlanetComponent::groundScaleDistance,
                   {.speed = 1.0, .min = 5.0, .max = 500.0, .decimals = 0})
            .Field("groundAverageDistance", "Couleur moyenne au-delà de (m)", &PlanetComponent::groundAverageDistance,
                   {.speed = 50.0, .min = 1000.0, .max = 50000.0, .decimals = 0})
            .Field("groundMacroTint", "Variations de teinte du sol", &PlanetComponent::groundMacroTint,
                   {.speed = 0.01, .min = 0.0, .max = 2.0, .decimals = 2})
            .Field("litter", "Litière sous les forêts", &PlanetComponent::litter,
                   {.speed = 0.01, .min = 0.0, .max = 2.0, .decimals = 2})
            .Field("dryGround", "Terre sèche craquelée", &PlanetComponent::dryGround,
                   {.speed = 0.01, .min = 0.0, .max = 2.0, .decimals = 2})
            .Group("climate", "Climat")
            .Field("temperature", "Température à l'équateur (°C)", &PlanetComponent::temperature,
                   {.speed = 0.5, .min = -200.0, .max = 200.0, .decimals = 1})
            .Field("poleTemperature", "Température aux pôles (°C)", &PlanetComponent::poleTemperature,
                   {.speed = 0.5, .min = -200.0, .max = 200.0, .decimals = 1})
            .Field("humidity", "Humidité", &PlanetComponent::humidity,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("dryClimate", "Climat sec (sans vie)", &PlanetComponent::dryClimate)
            .Field("frostTemperature", "Neige sous (°C)", &PlanetComponent::frostTemperature,
                   {.speed = 0.5, .min = -200.0, .max = 50.0, .decimals = 1})
            .Field("beachHeight", "Plage au-dessus de la mer (m)", &PlanetComponent::beachHeight,
                   {.speed = 0.5, .min = 0.0, .max = 10000.0, .decimals = 1})
            .Field("snowLevel", "Neige à partir de (% du relief)", &PlanetComponent::snowLevel,
                   {.speed = 0.5, .min = -100.0, .max = 200.0, .decimals = 1})
            // Hauteurs en mètres des premières versions de la PR #83, remplacées par les pourcentages.
            .RemovedField("sandHeight")
            .RemovedField("snowHeight")
            // Sable jusqu'à un % du relief au-dessus du niveau zéro : il ne suivait pas la mer quand on la baissait
            // (tout ce qui était entre les deux devenait du sable). Converti en hauteur au-dessus de la mer, qui
            // garde la même plage.
            .ConvertedField("sandLevel", [](PlanetComponent& planet, double sandLevel) {
                const double height = (sandLevel - planet.seaLevel) * 0.01 * planet.relief;
                planet.beachHeight = std::max(static_cast<float>(height), 0.0f);
            })
            .Group("ocean", "Océan")
            .Field("ocean", "Océan", &PlanetComponent::ocean)
            .Field("seaLevel", "Niveau de la mer (% du relief)", &PlanetComponent::seaLevel,
                   {.speed = 0.1, .min = -100.0, .max = 100.0, .decimals = 2})
            .Field("waterColor", "Couleur de l'eau", &PlanetComponent::waterColor, {.alpha = false})
            .Field("shallowWaterColor", "Couleur près du bord", &PlanetComponent::shallowWaterColor, {.alpha = false})
            .Field("shallowWaterDepth", "Profondeur du dégradé (m)", &PlanetComponent::shallowWaterDepth,
                   {.speed = 0.1, .min = 0.5, .max = 500.0, .decimals = 1})
            .Field("waterClarity", "Visibilité sous l'eau (m)", &PlanetComponent::waterClarity,
                   {.speed = 0.5, .min = 1.0, .max = 500.0, .decimals = 1})
            .Field("waterTint", "Teinte sous l'eau", &PlanetComponent::waterTint, {.alpha = false})
            .Field("waveWind", "Vent des vagues (m/s)", &PlanetComponent::waveWind,
                   {.speed = 0.1, .min = 0.5, .max = 40.0, .decimals = 1})
            .Field("waveDirection", "Direction du vent (°)", &PlanetComponent::waveDirection,
                   {.speed = 1.0, .min = -360.0, .max = 360.0, .decimals = 0})
            .Field("waveFetch", "Étendue du vent (km)", &PlanetComponent::waveFetch,
                   {.speed = 1.0, .min = 1.0, .max = 2000.0, .decimals = 0})
            .Field("waveChoppiness", "Crêtes pointues", &PlanetComponent::waveChoppiness,
                   {.speed = 0.01, .min = 0.0, .max = 2.0, .decimals = 2})
            .Field("waveSpread", "Mer croisée", &PlanetComponent::waveSpread,
                   {.speed = 0.01, .min = 0.2, .max = 4.0, .decimals = 2})
            .Group("relief", "Relief")
            .Field("gravity", "Gravité (m/s²)", &PlanetComponent::gravity,
                   {.speed = 0.01, .min = 0.0, .max = 100.0, .decimals = 2})
            .Group("atmosphere", "Atmosphère")
            .Field("atmosphere", "Atmosphère", &PlanetComponent::atmosphere,
                   {.speed = 0.01, .min = 0.0, .max = 10.0, .decimals = 2})
            .Field("atmosphereHeight", "Hauteur de l'atmosphère (m)", &PlanetComponent::atmosphereHeight,
                   {.speed = 10.0, .min = 100.0, .max = 1.0e6, .decimals = 0})
            .Field("skyColor", "Couleur du ciel", &PlanetComponent::skyColor, {.alpha = false})
            .Field("dust", "Poussières", &PlanetComponent::dust, {.speed = 0.1, .min = 0.0, .max = 1000.0, .decimals = 2})
            .Field("dustColor", "Poussières : couleur", &PlanetComponent::dustColor, {.alpha = false})
            .Field("dustHeight", "Poussières : hauteur", &PlanetComponent::dustHeight,
                   {.speed = 0.05, .min = 0.05, .max = 6.6, .decimals = 2})
            .Field("dustHalo", "Poussières : halo du soleil", &PlanetComponent::dustHalo,
                   {.speed = 0.01, .min = 0.0, .max = 0.95, .decimals = 2})
            .Field("dustBlueHalo", "Poussières : halo bleu", &PlanetComponent::dustBlueHalo,
                   {.speed = 0.01, .min = -0.5, .max = 0.5, .decimals = 2})
            .Field("autoSpaceAlbedo", "Albédo vu de l'espace estimé", &PlanetComponent::autoSpaceAlbedo)
            .Field("spaceAlbedo", "Albédo vu de l'espace", &PlanetComponent::spaceAlbedo, {.alpha = false})
            .Field("spaceVegetation", "Végétation vive vue de l'espace", &PlanetComponent::spaceVegetation,
                   {.speed = 0.01, .min = 0.0, .max = 2.0, .decimals = 2})
            .Field("spaceClarity", "Air clair vu de l'espace", &PlanetComponent::spaceClarity,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("spaceColors", "Terres et mers vives vues de l'espace", &PlanetComponent::spaceColors,
                   {.speed = 0.01, .min = 0.0, .max = 2.0, .decimals = 2});
        registry.Register<CraterComponent>("craters", "Cratères")
            .Field("density", "Densité", &CraterComponent::density, {.speed = 0.01, .min = 0.0, .max = 4.0, .decimals = 2})
            .Field("maxRadius", "Rayon des plus grands (m)", &CraterComponent::maxRadius,
                   {.speed = 10.0, .min = 1.0, .max = 1.0e6, .decimals = 0})
            .Field("minRadius", "Rayon des plus petits (m)", &CraterComponent::minRadius,
                   {.speed = 0.5, .min = 1.0, .max = 1.0e6, .decimals = 1})
            .Field("smallShare", "Part des petits", &CraterComponent::smallShare,
                   {.speed = 0.01, .min = 0.0, .max = 4.0, .decimals = 2})
            .Field("depth", "Profondeur / diamètre", &CraterComponent::depth,
                   {.speed = 0.005, .min = 0.0, .max = 1.0, .decimals = 3})
            .Field("rimHeight", "Rebord / diamètre", &CraterComponent::rimHeight,
                   {.speed = 0.001, .min = 0.0, .max = 0.5, .decimals = 3})
            .Field("wear", "Usure", &CraterComponent::wear, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("complexRadius", "Fond plat et pic à partir de (m)", &CraterComponent::complexRadius,
                   {.speed = 10.0, .min = 1.0, .max = 1.0e6, .decimals = 0});
        registry.Register<ErosionComponent>("erosion", "Érosion")
            .Field("cellSize", "Finesse de la carte (m)", &ErosionComponent::cellSize,
                   {.speed = 10.0, .min = 100.0, .max = 1.0e5, .decimals = 0})
            .Field("strength", "Force", &ErosionComponent::strength, {.speed = 0.01, .min = 0.0, .max = 10.0, .decimals = 2})
            .Field("rain", "Pluie", &ErosionComponent::rain, {.speed = 0.01, .min = 0.0, .max = 10.0, .decimals = 2})
            .Field("valleyDepth", "Profondeur des vallées (/ relief)", &ErosionComponent::valleyDepth,
                   {.speed = 0.005, .min = 0.0, .max = 1.0, .decimals = 3})
            .Field("valleySlope", "Pente des versants (°)", &ErosionComponent::valleySlope,
                   {.speed = 0.1, .min = 5.0, .max = 50.0, .decimals = 1})
            .Field("channelArea", "Mailles pour creuser", &ErosionComponent::channelArea,
                   {.speed = 0.1, .min = 1.0, .max = 1000.0, .decimals = 1})
            .Field("riverArea", "Rivières à partir de (km²)", &ErosionComponent::riverArea,
                   {.speed = 1.0, .min = 1.0, .max = 1.0e5, .decimals = 0})
            .Field("riverWidth", "Largeur des fleuves (m)", &ErosionComponent::riverWidth,
                   {.speed = 0.5, .min = 0.0, .max = 400.0, .decimals = 0})
            .Field("riverMinWidth", "Largeur des ruisseaux (m)", &ErosionComponent::riverMinWidth,
                   {.speed = 0.5, .min = 0.0, .max = 200.0, .decimals = 0})
            .Field("lakes", "Lacs", &ErosionComponent::lakes)
            .Field("lakeArea", "Lacs à partir de (km²)", &ErosionComponent::lakeArea,
                   {.speed = 0.1, .min = 0.0, .max = 1000.0, .decimals = 1})
            .Field("lakeDepth", "Lacs à partir de (m de fond)", &ErosionComponent::lakeDepth,
                   {.speed = 0.5, .min = 1.0, .max = 1000.0, .decimals = 0})
            .Field("lakeShare", "Part des lacs (% des terres)", &ErosionComponent::lakeShare,
                   {.speed = 0.1, .min = 0.0, .max = 100.0, .decimals = 1})
            .Field("deposition", "Dépôts (fonds de vallée, cônes)", &ErosionComponent::deposition,
                   {.speed = 0.01, .min = 0.0, .max = 4.0, .decimals = 2});
        registry.Register<ErosionTestComponent>("erosionTest", "Érosion par tuile (essai)")
            .Enum("view", "Vue", &ErosionTestComponent::view,
                  {{"raw", "Relief de départ", Planetology::TileErosionView::Raw},
                   {"coarse", "Carte grossière", Planetology::TileErosionView::Coarse},
                   {"tiles", "Tuiles", Planetology::TileErosionView::Tiles},
                   {"reference", "Référence (d'un bloc)", Planetology::TileErosionView::Reference},
                   {"filter", "Filtre (sans simulation)", Planetology::TileErosionView::Filter},
                   {"motifs", "Motifs (calculés une fois)", Planetology::TileErosionView::Motifs}})
            .Enum("seam", "Raccords", &ErosionTestComponent::seam,
                  {{"overlap", "Fenêtres recouvrantes", Planetology::TileSeam::Overlap},
                   {"coarse", "Bords ramenés au grossier", Planetology::TileSeam::Coarse}})
            .Field("showTiles", "Montrer les tuiles", &ErosionTestComponent::showTiles)
            .Field("seed", "Graine", &ErosionTestComponent::seed, {.speed = 0.1, .min = 0.0, .max = 1.0e6, .decimals = 0})
            .Field("tiles", "Tuiles par côté", &ErosionTestComponent::tiles, {.speed = 0.05, .min = 1.0, .max = 16.0, .decimals = 0})
            .Field("tileCells", "Mailles par tuile", &ErosionTestComponent::tileCells,
                   {.speed = 0.5, .min = 16.0, .max = 512.0, .decimals = 0})
            .Field("cellSize", "Maille (m)", &ErosionTestComponent::cellSize, {.speed = 0.01, .min = 0.25, .max = 64.0, .decimals = 2})
            .Field("height", "Relief : hauteur (m)", &ErosionTestComponent::height,
                   {.speed = 1.0, .min = 0.0, .max = 10000.0, .decimals = 0})
            .Field("scale", "Relief : longueur d'onde (m)", &ErosionTestComponent::scale,
                   {.speed = 5.0, .min = 10.0, .max = 100000.0, .decimals = 0})
            .Field("ridges", "Relief : crêtes vives", &ErosionTestComponent::ridges, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("octaves", "Relief : octaves", &ErosionTestComponent::octaves, {.speed = 0.05, .min = 1.0, .max = 16.0, .decimals = 0})
            .Field("coarseCell", "Grossier : maille (m)", &ErosionTestComponent::coarseCell,
                   {.speed = 0.5, .min = 1.0, .max = 1000.0, .decimals = 0})
            .Field("coarseDrops", "Grossier : gouttes par maille", &ErosionTestComponent::coarseDrops,
                   {.speed = 0.01, .min = 0.0, .max = 50.0, .decimals = 2})
            .Field("drops", "Gouttes par maille", &ErosionTestComponent::drops, {.speed = 0.01, .min = 0.0, .max = 20.0, .decimals = 2})
            .Field("life", "Vie d'une goutte (pas)", &ErosionTestComponent::life, {.speed = 0.5, .min = 1.0, .max = 1024.0, .decimals = 0})
            .Field("inertia", "Inertie", &ErosionTestComponent::inertia, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("capacity", "Capacité", &ErosionTestComponent::capacity, {.speed = 0.01, .min = 0.0, .max = 50.0, .decimals = 2})
            .Field("erosion", "Creusement", &ErosionTestComponent::erosion, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("deposition", "Dépôt", &ErosionTestComponent::deposition, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("evaporation", "Évaporation", &ErosionTestComponent::evaporation,
                   {.speed = 0.001, .min = 0.0, .max = 1.0, .decimals = 3})
            .Field("radius", "Rayon du creusement (mailles)", &ErosionTestComponent::radius,
                   {.speed = 0.01, .min = 0.5, .max = 8.0, .decimals = 2})
            .Field("overlap", "Recouvrement des fenêtres", &ErosionTestComponent::overlap,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("filterDepth", "Filtre : profondeur (m)", &ErosionTestComponent::filterDepth,
                   {.speed = 0.1, .min = 0.0, .max = 200.0, .decimals = 1})
            .Field("filterSpacing", "Filtre : écart des ravines (m)", &ErosionTestComponent::filterSpacing,
                   {.speed = 0.5, .min = 1.0, .max = 2000.0, .decimals = 0})
            .Field("filterOctaves", "Filtre : octaves", &ErosionTestComponent::filterOctaves,
                   {.speed = 0.05, .min = 0.0, .max = 8.0, .decimals = 0})
            .Field("motifs", "Motifs : nombre", &ErosionTestComponent::motifs, {.speed = 0.05, .min = 1.0, .max = 16.0, .decimals = 0})
            .Field("motifCells", "Motifs : mailles par côté", &ErosionTestComponent::motifCells,
                   {.speed = 0.5, .min = 16.0, .max = 1024.0, .decimals = 0})
            .Field("motifSlope", "Motifs : pente érodée", &ErosionTestComponent::motifSlope,
                   {.speed = 0.01, .min = 0.05, .max = 2.0, .decimals = 2})
            .Field("motifDrops", "Motifs : gouttes par maille", &ErosionTestComponent::motifDrops,
                   {.speed = 0.01, .min = 0.0, .max = 20.0, .decimals = 2})
            .Field("motifStrength", "Motifs : creusement", &ErosionTestComponent::motifStrength,
                   {.speed = 0.01, .min = 0.0, .max = 5.0, .decimals = 2})
            .Field("textured", "Herbe et roche", &ErosionTestComponent::textured)
            .Field("rockAngle", "Roche à partir de (°)", &ErosionTestComponent::rockAngle,
                   {.speed = 0.2, .min = 0.0, .max = 90.0, .decimals = 1})
            .Field("rockBlend", "Fondu herbe / roche (°)", &ErosionTestComponent::rockBlend,
                   {.speed = 0.1, .min = 0.0, .max = 45.0, .decimals = 1})
            .Field("textureSize", "Taille des textures (m)", &ErosionTestComponent::textureSize,
                   {.speed = 0.05, .min = 0.25, .max = 100.0, .decimals = 2})
            .Field("color", "Couleur (sans textures)", &ErosionTestComponent::color, {.alpha = false})
            .Field("roughness", "Rugosité", &ErosionTestComponent::roughness, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2});
        registry.Register<LawnTestComponent>("lawnTest", "Pelouse instanciée (essai)")
            .Enum("method", "Brins", &LawnTestComponent::method,
                  {{"stored", "Gardés en mémoire", LawnTestMethod::Stored},
                   {"direct", "Refaits à chaque image", LawnTestMethod::Direct}})
            .Field("size", "Côté (m)", &LawnTestComponent::size, {.speed = 1.0, .min = 4.0, .max = 2000.0, .decimals = 0})
            .Field("variants", "Carrés différents", &LawnTestComponent::variants, {.speed = 0.05, .min = 1.0, .max = 16.0, .decimals = 0})
            .Field("density", "Brins par m²", &LawnTestComponent::density, {.speed = 5.0, .min = 10.0, .max = 2048.0, .decimals = 0})
            .Field("tuftBlades", "Brins par touffe", &LawnTestComponent::tuftBlades, {.speed = 0.5, .min = 1.0, .max = 500.0, .decimals = 0})
            .Field("tuftRadius", "Rayon du pied d'une touffe (m)", &LawnTestComponent::tuftRadius,
                   {.speed = 0.001, .min = 0.0, .max = 0.5, .decimals = 3})
            .Field("height", "Hauteur (m)", &LawnTestComponent::height, {.speed = 0.002, .min = 0.01, .max = 1.0, .decimals = 3})
            .Field("width", "Largeur (m)", &LawnTestComponent::width, {.speed = 0.0002, .min = 0.001, .max = 0.1, .decimals = 4})
            .Field("disorder", "Désordre", &LawnTestComponent::disorder, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("dry", "Part de brins secs", &LawnTestComponent::dry, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("bare", "Terre nue", &LawnTestComponent::bare, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("fullDistance", "Tous les brins jusqu'à (m)", &LawnTestComponent::fullDistance,
                   {.speed = 0.1, .min = 1.0, .max = 100.0, .decimals = 1})
            .Field("range", "Visible jusqu'à (m)", &LawnTestComponent::range, {.speed = 1.0, .min = 5.0, .max = 400.0, .decimals = 0})
            .Field("wind", "Vent", &LawnTestComponent::wind, {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("windDistance", "Vent jusqu'à (m)", &LawnTestComponent::windDistance,
                   {.speed = 0.5, .min = 0.0, .max = 400.0, .decimals = 0})
            .Field("reliefHeight", "Relief : hauteur (m)", &LawnTestComponent::reliefHeight,
                   {.speed = 0.05, .min = 0.0, .max = 50.0, .decimals = 2})
            .Field("reliefLength", "Relief : longueur d'onde (m)", &LawnTestComponent::reliefLength,
                   {.speed = 0.5, .min = 5.0, .max = 1000.0, .decimals = 0})
            .Field("green", "Couleur des brins verts", &LawnTestComponent::green, {.alpha = false})
            .Field("dryColor", "Couleur des brins secs", &LawnTestComponent::dryColor, {.alpha = false})
            .Field("earth", "Couleur de la terre", &LawnTestComponent::earth, {.alpha = false});
        registry.Register<CloudsComponent>("clouds", "Nuages")
            .Field("altitude", "Altitude (m)", &CloudsComponent::altitude,
                   {.speed = 10.0, .min = 0.0, .max = 1.0e6, .decimals = 0})
            .Field("thickness", "Épaisseur (m)", &CloudsComponent::thickness,
                   {.speed = 10.0, .min = 10.0, .max = 1.0e5, .decimals = 0})
            .Field("coverage", "Couverture", &CloudsComponent::coverage,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("opacity", "Opacité", &CloudsComponent::opacity,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("size", "Taille des formations (m)", &CloudsComponent::size,
                   {.speed = 100.0, .min = 100.0, .max = 1.0e7, .decimals = 0})
            .Field("speed", "Vitesse (m/s)", &CloudsComponent::speed,
                   {.speed = 0.1, .min = -1000.0, .max = 1000.0, .decimals = 1})
            .Field("color", "Couleur", &CloudsComponent::color, {.alpha = false})
            .Field("spaceRelief", "Relief vu de haut", &CloudsComponent::spaceRelief,
                   {.speed = 0.02, .min = 0.0, .max = 8.0, .decimals = 1})
            .Field("weatherContrast", "Météo : contraste des régions", &CloudsComponent::weatherContrast,
                   {.speed = 0.01, .min = 0.0, .max = 2.0, .decimals = 2})
            .Field("weatherScale", "Météo : taille des régions", &CloudsComponent::weatherScale,
                   {.speed = 0.01, .min = 0.25, .max = 4.0, .decimals = 2})
            .Field("weatherWind", "Météo : étirement par les vents", &CloudsComponent::weatherWind,
                   {.speed = 0.01, .min = 0.0, .max = 3.0, .decimals = 2})
            .Field("cyclones", "Météo : dépressions", &CloudsComponent::cyclones,
                   {.speed = 0.05, .min = 0.0, .max = 16.0, .decimals = 0})
            .Field("weatherSeed", "Météo : graine", &CloudsComponent::weatherSeed,
                   {.speed = 0.1, .min = 0.0, .max = 1.0e6, .decimals = 0});
        registry.Register<VegetationComponent>("vegetation", "Végétation")
            .Asset("biome1", "Biome 1", &VegetationComponent::biome1, AssetType::Biome)
            .Asset("biome2", "Biome 2", &VegetationComponent::biome2, AssetType::Biome)
            .Asset("biome3", "Biome 3", &VegetationComponent::biome3, AssetType::Biome)
            .Asset("biome4", "Biome 4", &VegetationComponent::biome4, AssetType::Biome)
            .Asset("biome5", "Biome 5", &VegetationComponent::biome5, AssetType::Biome)
            .Asset("biome6", "Biome 6", &VegetationComponent::biome6, AssetType::Biome)
            .Asset("biome7", "Biome 7", &VegetationComponent::biome7, AssetType::Biome)
            .Asset("biome8", "Biome 8", &VegetationComponent::biome8, AssetType::Biome)
            // Avant les biomes : un seul arbre et une seule forêt pour toute la planète.
            .RemovedField("model")
            .RemovedField("lodModel")
            .RemovedField("farModel")
            .RemovedField("density")
            .RemovedField("cover")
            .RemovedField("maxSlope")
            .RemovedField("minScale")
            .RemovedField("maxScale")
            .Field("lodDistance", "Simplifié au-delà de (m)", &VegetationComponent::lodDistance,
                   {.speed = 1.0, .min = 0.0, .max = 1.0e5, .decimals = 0})
            .Field("farDistance", "Lointain au-delà de (m)", &VegetationComponent::farDistance,
                   {.speed = 1.0, .min = 0.0, .max = 1.0e5, .decimals = 0})
            .Field("range", "Visibles jusqu'à (m)", &VegetationComponent::range,
                   {.speed = 10.0, .min = 0.0, .max = 1.0e5, .decimals = 0})
            .Field("understoryRange", "Sous-bois visible jusqu'à (m)", &VegetationComponent::understoryRange,
                   {.speed = 10.0, .min = 0.0, .max = 1.0e5, .decimals = 0})
            .Field("leafWrap", "Lumière enveloppante", &VegetationComponent::leafWrap,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("leafTransmission", "Lumière traversante", &VegetationComponent::leafTransmission,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("grassDensity", "Herbe : brins par m²", &VegetationComponent::grassDensity,
                   {.speed = 1.0, .min = 0.0, .max = 400.0, .decimals = 0})
            .Field("grassHeight", "Herbe : hauteur (m)", &VegetationComponent::grassHeight,
                   {.speed = 0.01, .min = 0.02, .max = 3.0, .decimals = 2})
            .Field("grassWidth", "Herbe : largeur (m)", &VegetationComponent::grassWidth,
                   {.speed = 0.001, .min = 0.005, .max = 0.3, .decimals = 3})
            .Field("grassRange", "Herbe : visible jusqu'à (m)", &VegetationComponent::grassRange,
                   {.speed = 1.0, .min = 0.0, .max = 300.0, .decimals = 0})
            .Field("grassWind", "Herbe : vent", &VegetationComponent::grassWind,
                   {.speed = 0.01, .min = 0.0, .max = 1.0, .decimals = 2})
            .Field("grassFlowers", "Herbe : fleurs", &VegetationComponent::grassFlowers,
                   {.speed = 0.005, .min = 0.0, .max = 0.3, .decimals = 3});
    }
}
