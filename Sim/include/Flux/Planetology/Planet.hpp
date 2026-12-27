#pragma once

#include "Flux/Assets/Model.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/SimExport.hpp"
#include "Flux/Math/Vector3.hpp"
#include "Flux/Planetology/ErosionMap.hpp"
#include "Flux/Planetology/CubeSphere.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// Relief d'une planète posé sur le cube-sphère (CubeSphere.hpp) : Terrain, tuiles déformées par lui (BuildTile,
// PrepareTileGpu), rivières et lacs. Tout est calculé en double dans le repère de la planète (centre à l'origine) ;
// une tuile garde ses sommets en float relatifs à son centre, qui ne dépasse pas quelques kilomètres : précision au
// millimètre même loin du centre.
namespace Flux {
    struct PlanetComponent;
    struct CraterComponent;
    struct ErosionComponent;
}

namespace Flux::Planetology {
    // Cratères (CraterComponent), densité 0 : aucun.
    struct CraterShape
    {
        double density = 0.0;
        double maxRadius = 8000.0;   // m
        double minRadius = 15.0;     // m
        double smallShare = 1.0;
        double depth = 0.2;          // / diamètre
        double rimHeight = 0.04;     // / diamètre
        double wear = 0.5;
        double complexRadius = 3000.0; // m

        bool operator==(const CraterShape&) const = default;
    };

    // Réglages de la forme du relief (PlanetComponent) ; les valeurs par défaut donnent le relief d'origine.
    struct ReliefShape
    {
        // Largeurs en mètres, 0 : à l'échelle du rayon. Une planète trop petite pour elles les garde à sa mesure.
        double mountainWidth = 0.0;  // largeur des montagnes (deux sommets voisins sont à environ largeur / 6)
        double zoneWidth = 0.0;      // écart entre deux chaînes (zones de montagnes et de collines, déformations, détail)
        double continentWidth = 0.0; // taille des continents et des océans
        // Facteurs, 1 : comme à l'origine.
        double mountainShare = 1.0;   // largeur des bandes des chaînes (part des terres en montagne)
        double hillShare = 1.0;       // part des terres en collines
        double hillHeight = 1.0;      // hauteur des collines
        double peakDensity = 218.0 / 256.0; // chance qu'une maille du réseau des sommets porte un sommet (0 à 1)
        double plainRoughness = 1.0;  // détail fin des plaines
        double reliefRoughness = 1.0; // détail fin des collines et des montagnes
        double gullies = 1.0;         // profondeur des ravines
        double gullyDetail = 1.5;     // place des ravines fines sur les flancs des grandes
        double erosion = 1.0;         // force de l'érosion (versants lisses, détail sur les crêtes)
        double warp = 1.0;            // déformation (côtes découpées, chaînes tordues)
        // Ondulations des plaines : hauteur (m, 0 : aucune) et longueur d'onde de la plus grande (m, 0 : à l'échelle du rayon).
        double undulationHeight = 0.0;
        double undulationWidth = 0.0;
        // Paysages par région (PlanetComponent::landscapes et suivants) : force (0 à 1), largeurs et hauteurs en mètres.
        double landscapes = 0.0;
        double landscapeWidth = 0.0;
        double mesaHeight = 0.0;
        double mesaWidth = 0.0;
        double valeHeight = 0.0;
        double valeWidth = 0.0;
        CraterShape craters;
        // Carte d'érosion (ErosionComponent) : vallées creusées par l'eau, ajoutées par MakeTerrain.
        bool eroded = false;
        ErosionSettings valleys;
        // Lits des rivières sur la carte (ErosionComponent::riverArea, riverWidth).
        double riverArea = 50.0; // km²
        double riverWidth = 0.0; // m, 0 : aucun
        double riverMinWidth = 0.0; // m, les plus petites (au plus riverWidth)
        bool lakes = false;      // lacs de la carte (ErosionComponent::lakes)

        bool operator==(const ReliefShape&) const = default;
    };
    // Les réglages du relief d'une planète, avec ses cratères et son érosion s'il en a (composants de la même entité).
    FLUX_SIM_API ReliefShape GetReliefShape(const PlanetComponent& planet, const CraterComponent* craters = nullptr,
                                            const ErosionComponent* erosion = nullptr);
    // Profondeur (m) que ses cratères et son érosion peuvent ajouter sous le relief d'une planète, au plus
    // (Terrain::GetCraterDepth + Terrain::GetErosionDepth).
    FLUX_SIM_API double GetCraterDepth(const PlanetComponent& planet, const CraterComponent* craters,
                                       const ErosionComponent* erosion = nullptr);

    // Forme du terrain : rayon, relief (bruit fractal évalué sur la direction 3D, donc sans couture entre les faces),
    // le même pour une même graine.
    class FLUX_SIM_API Terrain {
        public:
        Terrain() : Terrain(1000.0, 0.0, 1) {}
        Terrain(double radius, double relief, std::int32_t seed, const ReliefShape& shape);
        Terrain(double radius, double relief, std::int32_t seed, double mountainWidth = 0.0, double zoneWidth = 0.0)
            : Terrain(radius, relief, seed, ReliefShape{.mountainWidth = mountainWidth, .zoneWidth = zoneWidth}) {}
        // Celui d'une planète (rayon, relief, graine et ReliefShape), avec ses cratères s'il en a.
        explicit Terrain(const PlanetComponent& planet, const CraterComponent* craters = nullptr);

        double GetRadius() const { return m_radius; }
        double GetRelief() const { return m_relief; }
        // Profondeur (m) que les cratères peuvent ajouter sous le relief, et au-dessus (rebords), au plus : 0 sans
        // cratères. Le relief va de -GetRelief() - GetCraterDepth() à GetRelief() + GetCraterRise().
        double GetCraterDepth() const { return m_craterDepth; }
        double GetCraterRise() const { return m_craterRise; }
        // Carte d'érosion ajoutée au relief (nullptr : aucune) et ce qu'elle creuse au plus (m, positif) : le relief va
        // aussi jusqu'à GetErosionDepth() plus bas.
        // Le fond des lits des rivières (GetRiver) descend encore ErosionMap::MaxRiverDepth au plus sous la carte.
        void SetErosion(std::shared_ptr<const ErosionMap> erosion);
        const ErosionMap* GetErosion() const { return m_erosion.get(); }
        double GetErosionDepth() const {
            return m_erosion ? m_erosion->GetDepth() + (m_rivers.width > 0.0 ? ErosionMap::MaxRiverDepth : 0.0) : 0.0;
        }
        // Ce que les dépôts de la carte montent au plus au-dessus du relief (m, positif ou nul).
        double GetErosionRise() const { return m_erosion ? m_erosion->GetRise() : 0.0; }
        // Lit des rivières dans une direction (unitaire) : rien sans carte ; GetHeight y applique déjà ApplyRiver (HasRiverDetail).
        RiverPoint GetRiver(const Math::Vector3d& direction) const {
            return m_erosion && m_rivers.width > 0.0 ? m_erosion->GetRiver(direction, m_rivers) : RiverPoint{};
        }
        // Ce que GetHeight applique avec ces octaves : rien sans vallée (HasValleyDetail), la vallée sans le lit ni son
        // eau (flat nul) sans lit (HasRiverDetail).
        RiverPoint GetRiver(const Math::Vector3d& direction, std::uint32_t octaves) const {
            if (!HasValleyDetail(octaves)) {
                return {};
            }
            RiverPoint river = GetRiver(direction);
            if (!HasRiverDetail(octaves)) {
                river.depth = river.bed = river.bank = river.flat = 0.0;
                river.water = ErosionMap::NoLake;
            }
            return river;
        }
        const RiverSettings& GetRiverSettings() const { return m_rivers; }
        // Les lits ne comptent qu'avec ces octaves au moins (GetHeight, GetTileRivers) : celles des tuiles dont les
        // sommets sont à MaxRiverSpacing m au plus. Plus loin, un lit de quelques dizaines de mètres étalé sur des
        // sommets espacés de kilomètres ferait de larges bandes, et coûterait jusqu'à 0,7 ms par tuile.
        static constexpr double MaxRiverSpacing = 64.0;
        bool HasRiverDetail(std::uint32_t octaves) const { return m_rivers.width > 0.0 && octaves >= m_riverOctaves; }
        // La vallée des cours d'eau (plaine lissée, remontée, flancs et entaille jusqu'au niveau de l'eau, sans le lit)
        // compte dès les tuiles dont les sommets sont à MaxValleySpacing m au plus : seules les tuiles fines la voyaient,
        // et ce qu'elle change au sol devait être borné à 60 m pour que les jupes couvrent l'écart avec une voisine
        // plus grossière ; l'eau restait bloquée devant les bosses plus hautes (Bruno, 2026-12-01).
        static constexpr double MaxValleySpacing = 256.0;
        bool HasValleyDetail(std::uint32_t octaves) const { return m_rivers.width > 0.0 && octaves >= m_valleyOctaves; }
        // Octaves du relief de la carte d'érosion (celles de son niveau) : la plaine des cours d'eau n'a qu'elles.
        std::uint32_t GetMapOctaves() const { return m_erosion ? GetOctaves(m_erosion->GetLevel()) : 0; }
        // Surface d'un lac dans une direction (unitaire), en m au-dessus du rayon comme GetHeight, là où il pose son eau
        // (HasLakeWater : dans le lac et sur sa rive) ; ErosionMap::NoLake ailleurs, sans carte ou lacs coupés.
        double GetLakeLevel(const Math::Vector3d& direction) const {
            const LakePoint lake = GetLakePoint(direction);
            return HasLakeWater(lake) ? lake.level : ErosionMap::NoLake;
        }
        bool HasLakes() const { return m_erosion && m_lakes; }
        // Forme du sol autour d'un lac (ErosionMap::GetLakePoint, ApplyLake) ; rien sans lac. GetHeight l'applique déjà.
        LakePoint GetLakePoint(const Math::Vector3d& direction) const {
            return m_erosion && m_lakes ? m_erosion->GetLakePoint(direction) : LakePoint{};
        }
        // Niveau le plus fin utile : environ un mètre et demi entre deux sommets.
        std::uint32_t GetMaxLevel() const { return m_maxLevel; }
        // Octaves du bruit pour une tuile de ce niveau : celles dont le détail est plus grand que l'écart de ses
        // sommets (les plus fines ne se verraient pas et coûteraient cher).
        std::uint32_t GetOctaves(std::uint32_t level) const;
        // Zones du relief en un point (0 à 1), d'où les biomes de la végétation tirent leurs conditions : collines, et
        // montagnes avec leurs piémonts (plus larges que les chaînes elles-mêmes). Le reste est de la plaine.
        struct Zones
        {
            double hills = 0.0;
            double mountains = 0.0;
            // Paysages par région (PlanetComponent::landscapes) : plateaux et buttes, vallons ; ni l'un ni l'autre : plaine lisse.
            double mesas = 0.0;
            double vales = 0.0;
        };
        // Hauteur au-dessus du rayon (m, de -relief à +relief environ) dans cette direction (unitaire) ; zones : celles
        // du point, si demandées. Avec la carte d'érosion s'il y en a une.
        double GetHeight(const Math::Vector3d& direction, std::uint32_t octaves, Zones* zones = nullptr) const;
        // GetHeight, avec les rivières de riverOctaves (la parente d'une tuile qui en a plus qu'elle : BuildTile).
        double GetShapedHeight(const Math::Vector3d& direction, std::uint32_t octaves, std::uint32_t riverOctaves, Zones* zones = nullptr) const;
        // La même sans la carte d'érosion : le relief en formule seul (départ de la carte, humidité du relief).
        double GetReliefHeight(const Math::Vector3d& direction, std::uint32_t octaves, Zones* zones = nullptr) const;
        // Points déformés où GetHeight lit ses couches : `large` (grandes formes, ravines), `small` (sommets, collines).
        struct WarpedPoints
        {
            Math::Vector3d large;
            Math::Vector3d small;
        };
        WarpedPoints GetWarpedPoints(const Math::Vector3d& direction) const;
        // Relief que les octaves omises peuvent encore ajouter (m) : profondeur minimale des jupes.
        double GetOmittedRelief(std::uint32_t octaves) const;
        // Table de permutation du bruit (tirée de la graine).
        const std::array<std::uint8_t, 512>& GetPermutation() const { return m_permutation; }
        // Fréquence en plus des couches qui suivent la largeur des montagnes (1 : aucune), et le nombre d'octaves
        // qu'elle décale (log2 arrondi au-dessus).
        double GetScale() const { return m_scale; }
        std::uint32_t GetScaleShift() const { return m_shift; }
        // De même pour les couches qui gardent leur taille en mètres sur les grandes planètes (zones des montagnes et
        // des collines, déformations, détail ; voir zoneWidth).
        double GetZoneScale() const { return m_zoneScale; }
        std::uint32_t GetZoneShift() const { return m_zoneShift; }
        // De même pour les continents (largeur des continents).
        double GetContinentScale() const { return m_continentScale; }
        std::uint32_t GetContinentShift() const { return m_continentShift; }
        // De même pour les cratères (rayon des plus grands), décalés en plus de CraterDetailShift octaves : un cratère
        // n'apparaît que sur les tuiles dont les sommets sont plus serrés que lui. Et le nombre de leurs tailles.
        double GetCraterScale() const { return m_craterScale; }
        std::uint32_t GetCraterShift() const { return m_craterShift; }
        std::uint32_t GetCraterOctaves() const { return m_craterOctaves; }
        // De même pour les ondulations des plaines (largeur des ondulations).
        double GetUndulationScale() const { return m_undulationScale; }
        std::uint32_t GetUndulationShift() const { return m_undulationShift; }
        // De même pour les paysages : largeur des régions, des plateaux et des vallons.
        double GetLandscapeScale() const { return m_landscapeScale; }
        std::uint32_t GetLandscapeShift() const { return m_landscapeShift; }
        double GetMesaScale() const { return m_mesaScale; }
        std::uint32_t GetMesaShift() const { return m_mesaShift; }
        double GetValeScale() const { return m_valeScale; }
        std::uint32_t GetValeShift() const { return m_valeShift; }
        // Réglages de la forme, rangés pour le GPU (TileGpuInputs::shape).
        struct ShapeConstants
        {
            double chainStart, chainEnd;  // zone de montagnes : de 1 - |bruit| = chainStart à chainEnd
            double hillStart, hillEnd;    // zone de collines : du bruit = hillStart à hillEnd
            double detailPlains, detailHills, detailMountains; // amplitude du détail (fraction du relief)
            double hillWeight;            // part du relief des collines
            double gullyAmplitude;
            double gullyDetail;           // exposant des masques empilés des ravines (Terrain::Gullies)
            double erosion;               // facteur des forces d'érosion des couches
            double warpLarge, warpSmall;  // radians (à l'échelle des zones)
            std::uint32_t peakChance;     // sur 256
            // Cratères : chance de la plus grande taille (0 à 1), multipliée par craterGain d'une taille à la suivante
            // (au plus 1) ; profondeur et rebord / diamètre ; usure (0 à 1) ; rayon (m) des cratères complexes.
            double craterChance, craterGain, craterDepth, craterRim, craterWear, craterComplex;
            double undulation;            // hauteur des ondulations (fraction du relief)
            double landscapes;            // force des paysages par région (0 à 1)
            double mesa, vale;            // hauteur des plateaux et des vallons (fraction du relief), force comprise
        };
        const ShapeConstants& GetShapeConstants() const { return m_shape; }

        private:
        // Bruit de Perlin et, si demandée, sa pente (par rapport à p ; nulle sinon).
        struct Sample
        {
            double value;
            Math::Vector3d gradient;
        };
        Sample Noise(const Math::Vector3d& p, bool withGradient) const;
        double Fbm(const Math::Vector3d& point, const Math::Vector3d& direction, std::uint32_t layer, std::uint32_t octaves,
                   double slopeScale) const;
        // Sommets des montagnes autour de `point` : leur hauteur (0 à 1) et sa pente `slope` (par radian, tangente).
        // largeSlope : la pente des seuls grands sommets (premier réseau), plus lisse : elle oriente les ravines.
        double Peaks(const Math::Vector3d& point, const Math::Vector3d& direction, std::uint32_t octaves, Math::Vector3d& slope,
                     Math::Vector3d* largeSlope = nullptr) const;
        // Ravines sur une pente `slope` (m/m, tangente), d'amplitude `amount` (0 à 1, la zone des montagnes) :
        // fraction du relief à ajouter.
        double Gullies(const Math::Vector3d& point, const Math::Vector3d& direction, std::uint32_t octaves,
                       Math::Vector3d slope, double amount) const;
        // Déplacement (radians, tangent à la sphère) du point où se lisent les couches déformées.
        Math::Vector3d Warp(const Math::Vector3d& direction, std::uint32_t layer, double amount) const;
        // Hauteur (m) des cratères au point (direction).
        double Craters(const Math::Vector3d& direction, std::uint32_t octaves) const;

        double m_radius;
        double m_relief;
        std::uint32_t m_maxLevel;
        double m_scale = 1.0;
        std::uint32_t m_shift = 0;
        double m_zoneScale = 1.0;
        std::uint32_t m_zoneShift = 0;
        double m_undulationScale = 1.0;
        std::uint32_t m_undulationShift = 0;
        double m_landscapeScale = 1.0;
        std::uint32_t m_landscapeShift = 0;
        double m_mesaScale = 1.0;
        std::uint32_t m_mesaShift = 0;
        double m_valeScale = 1.0;
        std::uint32_t m_valeShift = 0;
        double m_continentScale = 1.0;
        std::uint32_t m_continentShift = 0;
        double m_craterScale = 1.0;
        std::uint32_t m_craterShift = 0;
        std::uint32_t m_craterOctaves = 0; // 0 : aucun cratère
        double m_craterDepth = 0.0;
        double m_craterRise = 0.0;
        ShapeConstants m_shape{};
        std::array<std::uint8_t, 512> m_permutation{};
        std::shared_ptr<const ErosionMap> m_erosion;
        double m_riverArea = 0.0;  // km² (ReliefShape)
        double m_riverWidth = 0.0; // m
        double m_riverMinWidth = 0.0; // m
        RiverSettings m_rivers;    // pour la carte en cours (vide sans elle)
        bool m_lakes = false;
        std::uint32_t m_riverOctaves = 0;
        std::uint32_t m_valleyOctaves = 0;
    };

    // Terrain d'une planète, avec ses cratères et son érosion. La carte d'érosion se relit ou se calcule sur un fil à
    // part (ErosionMap::Request) : tant qu'elle n'est pas prête (sauf avec wait), le terrain est rendu sans elle et
    // *pending vaut vrai, à redemander plus tard.
    FLUX_SIM_API std::shared_ptr<const Terrain> MakeTerrain(const PlanetComponent& planet, const CraterComponent* craters,
                                                            const ErosionComponent* erosion, bool wait, bool* pending = nullptr);

    // Distance (de la caméra à la sphère englobante d'une tuile) en deçà de laquelle une tuile de ce niveau est coupée
    // en 4. La même pour toutes les tuiles d'un niveau (la projection tangente donne le même angle à toutes les
    // tuiles le long des axes d'une face) : deux voisines changent de niveau à la même distance, ce qui permet le
    // glissement d'une forme à l'autre sans fente. `splitFactor` : GetSplitFactor (Flux/Planetology/GroundDetail.hpp).
    FLUX_SIM_API double GetSplitDistance(const Terrain& terrain, std::uint32_t level, double splitFactor);

    // Sphère englobante (dans le repère de la planète) et longueur d'un bord d'une tuile, sans la générer.
    struct TileBounds
    {
        // Point de référence des sommets : au rayon de la planète, au-dessus du milieu de la tuile.
        Math::Vector3d origin;
        // Sphère englobante, centrée entre le plus bas et le plus haut : une tuile de 30 m posée à 900 m d'altitude
        // a un rayon de quelques dizaines de mètres, pas de 900 (centre au rayon de la planète).
        Math::Vector3d center;
        double radius = 0.0;
        double edge = 0.0;
        double skirt = 0.0; // profondeur des jupes (m), comme les sommets de la tuile
    };
    // Sans hauteurs connues : du plus bas au plus haut de tout le relief de la planète (très prudent pour une petite
    // tuile). lowest, highest : distances au centre de la planète entre lesquelles est sa surface (les jupes, plus
    // bas, sont ajoutées).
    FLUX_SIM_API TileBounds GetTileBounds(const Terrain& terrain, TileKey key);
    FLUX_SIM_API TileBounds GetTileBounds(const Terrain& terrain, TileKey key, double lowest, double highest);

    // Sommets d'une tuile, relatifs à `center` (son centre sur la sphère, repère de la planète), et le rayon de la
    // sphère qui les englobe, jupes comprises.
    // Où va un sommet quand sa tuile prend la forme de sa parente (moins détaillée) : au même endroit que le sommet de
    // la parente s'il en a un, sinon sur le bord du triangle de la parente. Envoyé au GPU à côté de ModelVertex.
    // lake : hauteur de la surface de l'eau d'un lac (GetTileLakes) au-dessus du sommet (m, moins le sol, sans
    // le glissement ; négative sur la rive), ou NoLakeDepth loin de l'eau.
    constexpr float NoLakeDepth = -1.0e4f;
    // Sommet sec voisin d'un sommet mouillé : l'eau juste sous son sol, le bord de l'eau rejoint la rive.
    constexpr float ShoreDepth = -1.0f;
    struct MorphVertex
    {
        Math::Vector3f offset; // de la position du sommet à celle de la parente
        Math::Vector3f normal; // normale de la parente à cet endroit
        float lake = NoLakeDepth;
    };

    struct TileMesh
    {
        Math::Vector3d center;
        double radius = 0.0;                // englobe aussi la forme de la parente
        double lowest = 0.0;                // plus petite distance au centre de la planète (sa forme et celle de la parente) : l'océan la couvre-t-il ?
        std::vector<ModelVertex> vertices;  // TileVertexCount
        std::vector<MorphVertex> morph;     // TileVertexCount ; niveau 0 : aucun glissement
    };
    // Référence sur le CPU (en double) de la tuile que le GPU calcule pour l'affichage (shaders/PlanetTile.slang) ;
    // les tests vérifient que les deux donnent le même terrain.
    FLUX_SIM_API void BuildTile(const Terrain& terrain, TileKey key, TileMesh& mesh);

    // Ce que le GPU reçoit pour calculer une tuile en simple précision (TileInputs dans shaders/PlanetTile.slang) : ce
    // qui demande du double est fait ici. Un sommet est repéré par rapport au centre de la tuile (direction d_c) :
    // d = d_c + δ, où δ se calcule sans soustraire deux grands nombres voisins grâce aux colonnes et lignes ci-dessous ;
    // et chaque octave du bruit part de son point au centre de la tuile (coordonnée entière modulo 256 du réseau,
    // plus fraction), déformé pour les couches qui le sont, auquel le GPU ajoute (δ + changement de la déformation) x
    // fréquence. Ainsi le float garde le millimètre près du sol même pour l'octave la plus fine d'une planète de la
    // taille de la Terre (quelques 1e-5 de la taille de la tuile aux pointes des sommets).
    struct TileGpuInputs
    {
        static constexpr std::uint32_t Columns = TileSide + 4; // décalages -2 à TileQuads + 2 de la grille de la face
        static constexpr std::uint32_t Octaves = 68;            // somme des octaves de chaque couche du relief

        std::array<float, 4> center{}; // xyz : d_c ; w : |v_c| (v_c = normale + a_c.s + b_c.t, avant normalisation)
        std::array<float, 4> axisN{};  // xyz : normale de la face ; w : rayon
        std::array<float, 4> axisS{};  // xyz : axe s ; w : relief
        std::array<float, 4> axisT{};  // xyz : axe t ; w : profondeur des jupes
        std::array<std::uint32_t, 4> options{}; // x : octaves ; y : octaves de la parente ; z : niveau ; w : décalages des octaves (GetScaleShift | GetZoneShift << 8 | GetContinentShift << 16 | GetCraterShift << 24)
        // Humidité du relief (GetWetnessLayout) : x : octaves ; y : mailles de la grille par côté (0 : aucune) ; z : fondu
        // (bits d'un float) ; w : 1 si carve porte le creusement de l'érosion.
        std::array<std::uint32_t, 4> wetness{};
        // Terrain::ShapeConstants : (chainStart, chainEnd, hillStart, hillEnd), (detailPlains, detailHills,
        // detailMountains, hillWeight), (gullyAmplitude, erosion, warpLarge, warpSmall), (peakChance, craterChance,
        // craterGain, tailles de cratères), (craterDepth, craterRim, craterWear, craterComplex), (gullyDetail, undulation, GetUndulationShift, -),
        // (landscapes, mesa, vale, -), (GetLandscapeShift, GetMesaShift, GetValeShift, -).
        std::array<std::array<float, 4>, 8> shape{};
        // Colonne i (x : a - a_c, y : a + a_c, a = tan(s.π/4)) et ligne i (z : b - b_c, w : b + b_c), décalage i - 2.
        std::array<std::array<float, 4>, Columns> columns{};
        std::array<std::array<std::int32_t, 4>, Octaves> cells{}; // xyz : point du réseau (0 à 255)
        std::array<std::array<float, 4>, Octaves> fractions{};    // xyz : position dans la maille ; w : fréquence
        std::array<std::uint32_t, 128> permutation{};             // 512 octets, 4 par entier
        // Creusement de la carte d'érosion (m) aux points (i - 2, j - 2) de la grille, i et j de 0 à Columns - 1, si
        // wetness.w vaut 1 : calculé ici comme Terrain::GetHeight le fait, le GPU n'a qu'à l'ajouter (ou l'interpoler
        // en bilinéaire entre les sommets pour les arbres). Trois de plus : la taille reste un multiple de 16 octets.
        std::array<float, Columns * Columns + 3> carve{};
        // Lits des rivières (Terrain::GetRiver) aux mêmes points, si wetness.w a son bit 1 : un entier par point, berges
        // sur les bits 0 à 7, lit sur 8 à 15, part du fond (RiverPoint::flat) sur 16 à 23, plaine (RiverPoint::smooth,
        // relief aux octaves de la carte, bits 8 à 15 de wetness.w) sur 24 à 31 ; et ce fond (m au-dessus du rayon)
        // dans riverFloor, son niveau (RiverPoint::level, LiftPlain) dans riverLevel, le plafond des flancs de sa vallée
        // (RiverPoint::ceiling) dans riverCeiling : le GPU fait comme Terrain::GetShapedHeight. Trois de plus : multiple
        // de 16 octets.
        static constexpr std::uint32_t RiverWords = Columns * Columns + 3;
        std::array<std::uint32_t, RiverWords> river{};
        std::array<float, RiverWords> riverFloor{};
        std::array<float, RiverWords> riverLevel{};
        std::array<float, RiverWords> riverCeiling{};
        // Plancher des berges (RiverPoint::bound, déjà NoRiverBound dans l'eau d'un lac : RiverBound).
        std::array<float, RiverWords> riverBound{};
        // Surface de l'eau (GetTileLakes) aux TileSide x TileSide sommets de la tuile, si wetness.w a son bit 2. Trois de
        // plus : multiple de 16 octets.
        std::array<float, TileSide * TileSide + 3> lake{};
        // Forme du sol autour des lacs (Terrain::GetLakePoint) aux points de carve, si wetness.w a son bit 3 : le GPU
        // applique ApplyLake à sa hauteur, avant ApplyRiver.
        std::array<float, Columns * Columns + 3> lakeLevel{};
        std::array<float, Columns * Columns + 3> lakeGround{};
        std::array<float, Columns * Columns + 3> lakeWeight{};
        // Part du sol lissé par les dépôts (ErosionMap::SampleDeposit) aux points de carve, si wetness.w a son bit 4 : le
        // GPU y efface le détail fin du relief comme Terrain::GetShapedHeight.
        std::array<float, Columns * Columns + 3> deposit{};
    };
    static_assert(sizeof(TileGpuInputs) == 96 + 128 + 16 * (TileGpuInputs::Columns + 2 * TileGpuInputs::Octaves) + 512
                                               + 4 * (TileGpuInputs::Columns * TileGpuInputs::Columns + 3) + 20 * TileGpuInputs::RiverWords
                                               + 4 * (TileSide * TileSide + 3)
                                               + 16 * (TileGpuInputs::Columns * TileGpuInputs::Columns + 3));
    FLUX_SIM_API void PrepareTileGpu(const Terrain& terrain, TileKey key, TileGpuInputs& inputs);
    // Le sol des arbres en (u, v) de la tuile (direction : DirectionInTile), comme TreeGround (shaders/PlanetRelief.slang)
    // le calcule à partir de ces entrées : creusement, plaine, plafond et lac en bilinéaire entre les points de la grille,
    // comme la surface dessinée. GetHeight les calcule exactement, d'où des écarts de quelques décimètres le long des
    // rivières : le semis du CPU (collision) doit retrouver les arbres du GPU au centimètre.
    FLUX_SIM_API double GetTreeGround(const Terrain& terrain, const TileGpuInputs& inputs, const Math::Vector3d& direction, double u,
                                      double v, Terrain::Zones* zones = nullptr);
    // Les lits des rivières d'une tuile, comme PrepareTileGpu les envoie (TileGpuInputs::river) ; floor, level, ceiling et
    // bound (Columns x Columns floats, facultatifs) reçoivent leur fond, leur niveau, le plafond et le plancher du sol
    // (m au-dessus du rayon, 1e7 pour le plafond, NoRiverBound pour le plancher). Faux si aucun point n'est près d'une
    // rivière.
    FLUX_SIM_API bool GetTileRivers(const Terrain& terrain, TileKey key, std::array<std::uint32_t, TileGpuInputs::RiverWords>& river,
                                    float* floor = nullptr, float* level = nullptr, float* ceiling = nullptr, float* bound = nullptr);
    // Surface de l'eau des lacs (Terrain::GetLakeLevel, m au-dessus du rayon) aux TileSide x TileSide sommets d'une tuile
    // (lake[j.TileSide + i]), ErosionMap::NoLake là où il n'y en a pas. Faux si la tuile n'a pas d'eau. Celle des
    // rivières est un ruban à part (ErosionMap::BuildRiverRibbon).
    FLUX_SIM_API bool GetTileLakes(const Terrain& terrain, TileKey key, std::array<float, TileSide * TileSide + 3>& lake);
    // Un point (ci, cj) de cette grille, tel que le GPU le lit (RiverAt dans shaders/PlanetRelief.slang).
    struct TileRiver
    {
        float bed = 0.0f;
        float bank = 0.0f;
        float flat = 0.0f;   // part du fond du lit (RiverPoint::flat)
        float smooth = 0.0f; // plaine du cours d'eau (RiverPoint::smooth)
    };
    inline TileRiver GetTileRiver(const std::array<std::uint32_t, TileGpuInputs::RiverWords>& river, std::uint32_t ci, std::uint32_t cj) {
        const std::uint32_t bits = river[cj * TileGpuInputs::Columns + ci];
        return {static_cast<float>((bits >> 8) & 255u) / 255.0f, static_cast<float>(bits & 255u) / 255.0f,
                static_cast<float>((bits >> 16) & 255u) / 255.0f, static_cast<float>(bits >> 24) / 255.0f};
    }

    // Surface seule d'une tuile, pour la collision : ses TileSide x TileSide sommets (sans jupe, normales ni
    // glissement), relatifs à `center`, identiques à ceux de BuildTile (le sol touché est celui qu'on voit de près).
    FLUX_SIM_API void BuildTileSurface(const Terrain& terrain, TileKey key, Math::Vector3d& center, std::vector<Math::Vector3f>& positions);
}
