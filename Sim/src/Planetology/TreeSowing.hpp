#pragma once

#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/SimExport.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Planetology/VegetationLibrary.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace Flux::Planetology {
    // Places possibles d'arbres par côté d'une plaine (TreeGrid dans shaders/PlanetTrees.slang).
    constexpr std::uint32_t TreeGrid = 64;
    // Niveau des tuiles qui servent de plaines (semées d'un coup) : le premier dont le bord fait au plus 400 m.
    FLUX_SIM_API std::uint32_t GetPlainLevel(const Terrain& terrain);

    // Réglages du semis tirés de la planète, les mêmes pour le GPU (VegetationRenderer::TreeJob) et le CPU (SowPlain).
    struct SowSettings
    {
        std::uint32_t seed = 0;         // hasard des places
        // Rayon, relief, haut des arbres (sous la neige et sous l'étage rocheux), haut de la plage (m).
        std::array<float, 4> shape{};
        std::array<float, 4> climate{}; // températures à l'équateur, aux pôles, humidité ; rayon de l'océan (0 : aucun)
        float rockCosine = 0.0f;        // GetRockCosine : pas d'arbre sur la roche des pentes

        constexpr bool operator==(const SowSettings&) const = default;
    };
    FLUX_SIM_API SowSettings GetSowSettings(const Terrain& terrain, const PlanetComponent& planet);
    // Cosinus de PlanetComponent::rockSlope, en float : le sol (PlanetData::rocks.y) et le semis lisent le même.
    FLUX_SIM_API float GetRockCosine(const PlanetComponent& planet);

    // Espacement des arbres : côté (en places de la grille, 1 à MaxTreeBlock) des blocs dont une seule place garde un
    // arbre, pour chaque espèce (4 bits chacune, dans l'ordre de VegetationSet::biomeSpecies) de chaque biome ; et les côtés
    // employés (bit k), qui écartent les autres places avant le relief. Calculé une fois par le CPU, pour le GPU
    // (SowVegetation) et SowPlain : le même arrondi des deux côtés.
    constexpr std::uint32_t MaxTreeBlock = 8;
    // Bosquets (GroveValue dans shaders/PlanetTrees.slang) : ce qui sépare le tirage des espèces de celui des biomes.
    constexpr std::int32_t SpeciesSalt = 7919;
    // Sous-bois (SowPlain, SowUnderstory dans shaders/PlanetTrees.slang) : une place par case, tirée d'un autre hasard
    // (UnderstorySeed) et décalée d'au plus 40 % de la case ; hors des forêts, UnderstoryOpen de la densité ; écartée à
    // moins de UnderstoryClearance case (2 à 2,5 m) du pied d'un arbre ; espèces par bosquets de UnderstoryGrove fois
    // ceux des arbres (UnderstorySalt sépare leur tirage).
    constexpr std::uint32_t UnderstorySeed = 0x2c1b3c6du;
    constexpr double UnderstoryJitter = 0.8;
    constexpr double UnderstoryOpen = 0.3;
    constexpr double UnderstoryClearance = 0.4;
    constexpr double UnderstoryGrove = 0.25;
    constexpr std::int32_t UnderstorySalt = 104729;
    struct TreeBlocks
    {
        std::array<std::uint32_t, VegetationSet::MaxBiomes> sides{};
        std::uint32_t used = 0;
        // Taille des bosquets qui se partagent les biomes à leurs frontières (m) : moyenne de celles des biomes qui ont
        // des arbres. Une par planète : une taille qui changerait d'un point à l'autre déplacerait les cellules, et les
        // biomes se mêleraient de nouveau arbre par arbre.
        float biomeGrove = 200.0f;
    };
    FLUX_SIM_API TreeBlocks GetTreeBlocks(const Terrain& terrain, const VegetationSet& set);

    struct SownTree
    {
        Math::Vector3d position;   // pied, repère de la planète (centre à l'origine) ; il pousse vers le haut (radial)
        float scale = 1.0f;        // x le modèle
        std::uint32_t species = 0; // dans VegetationSet::species
        bool understory = false;   // du sous-bois (VegetationBiome::understory)
        // Normale du sol sous lui (repère de la planète), celle de son test de pente : le moteur y plaque le bas du
        // modèle (racines). Pas utilisée par la collision.
        Math::Vector3f ground{0.0f, 1.0f, 0.0f};
        float angle = 0.0f; // autour du haut (radians), comme Plant (shaders/PlanetTrees.slang) : sens d'un tronc couché
    };

    // Forme propre à un arbre : largeur (x celle du modèle) et direction de son tronc dans son repère (y : le haut).
    // Tirée de son angle, le seul hasard que le semis du CPU et celui du GPU partagent déjà, sans rien garder de plus.
    // Comme TreeShape (shaders/Vegetation.slang) : le tronc dessiné et sa collision restent ensemble.
    struct TreeShape
    {
        float width = 1.0f;
        Math::Vector3f trunk{0.0f, 1.0f, 0.0f};
    };
    FLUX_SIM_API TreeShape GetTreeShape(const VegetationSet::Species& species, float angle);

    // Semis d'une plaine (tuile de niveau VegetationRenderer::GetPlainLevel) refait par le CPU, en double, pour la
    // collision des arbres : copie de SowPlace (shaders/PlanetTrees.slang) avec ClimateAt, ForestNoise et BiomeFit
    // (shaders/PlanetClimate.slang), mêmes places, espèces et tailles que les arbres dessinés. Le relief du GPU étant
    // en float, seul un arbre au ras d'un seuil (plage, neige, pente, bord d'une forêt ou d'un biome) peut différer ;
    // VegetationGpuTests vérifie que les deux restent égaux. Toute modification va dans les deux.
    // Exporté pour les tests.
    FLUX_SIM_API void SowPlain(const Terrain& terrain, const SowSettings& settings, const VegetationSet& set, TileKey plain,
                           std::vector<SownTree>& trees);
}
