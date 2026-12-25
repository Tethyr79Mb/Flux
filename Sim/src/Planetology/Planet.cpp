#include "Flux/Planetology/Planet.hpp"
#include "Planetology/ReliefWetness.hpp"
#include "Flux/Scene/Components.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <cmath>
#include <numbers>
#include <random>

namespace Flux::Planetology {
    namespace {
        constexpr double QuarterPi = 0.25 * std::numbers::pi;

        // Fréquence du bruit sur la sphère unité : 1,5 donne quelques continents.
        constexpr double BaseFrequency = 1.5;
        // Octaves au plus (la plus fine fait quelques mètres sur une planète comme la Terre).
        constexpr std::uint32_t MaxOctaves = 22;
        // Relief de détail (bosses, rochers) à partir de l'octave 6 (environ 4 km de longueur d'onde sur une planète
        // de 60 km), x 0,65 par octave (contre 0,5 pour les grandes formes) : le sol reste accidenté de près. Son
        // amplitude (fraction du relief) dépend de l'endroit : presque rien en plaine, plus en collines et en montagne.
        constexpr std::uint32_t DetailFirstOctave = 6;
        constexpr double DetailGain = 0.58;
        constexpr double DetailPlains = 0.012;
        constexpr double DetailHills = 0.03;
        constexpr double DetailMountains = 0.065;
        // Largeur des chaînes de montagnes : là où 1 - |bruit de zone| dépasse ChainStart, pleines au-delà de ChainEnd.
        constexpr double ChainStart = 0.75;
        constexpr double ChainEnd = 0.95;
        // Piémonts (Terrain::Zones::mountains) : la zone des montagnes commence aussi loin avant la chaîne.
        constexpr double Foothills = 0.05;
        // Part de la hauteur d'une chaîne donnée par sa bande elle-même (un dos continu le long de la chaîne), le reste
        // par les sommets : sans elle, les montagnes seraient des pics isolés dans la plaine.
        constexpr double ChainBase = 0.2;
        constexpr double PeakHeight = 0.85; // les sommets, de 0 à 1, au-dessus de la bande
        // Sommets (Terrain::Peaks) : au plus un par maille d'un réseau 3D (maille d'environ largeur des montagnes / 2π),
        // présent avec la chance ShapeConstants::peakChance (sur 256, 218 par défaut), décalé au hasard dans sa maille. Seules comptent les mailles dont
        // le sommet tombe près de la sphère (à moins de PeakSlabInner maille, effacé à PeakSlabOuter) : une couche
        // d'une maille d'épaisseur, donc des sommets aussi serrés partout.
        // Sommets secondaires (réseau deux fois plus fin) : leur hauteur, en part de celle des grands.
        constexpr double PeakSecondary = 0.45;
        constexpr double PeakSlabInner = 0.35;
        constexpr double PeakSlabOuter = 0.5;
        // Hauteur d'un sommet : de PeakLowest à 1 (plus souvent bas que haut). Rayon de son pied (en mailles) :
        // PeakRadius pour le plus haut, 60 % pour le plus bas, ± 20 % au hasard. Il reste sous une maille avec ses
        // versants allongés (voir PeakSpurs) : les 3 x 3 x 3 mailles autour du point suffisent.
        constexpr double PeakLowest = 0.35;
        constexpr double PeakRadius = 0.75;
        // Profil d'un versant, t de 0 (sommet) à 1 (pied) : (1 - t)^PeakShape x (1 + PeakTop x PeakShape x t), concave en
        // bas comme une vraie montagne, au sommet arrondi (PeakTop 1 : plat ; 0 : pointu).
        constexpr double PeakShape = 1.6;
        constexpr double PeakTop = 0.5;
        constexpr double PeakTip = 0.05;
        // Le pied s'éloigne ou se rapproche selon la direction autour du sommet : un côté plus doux que l'autre
        // (PeakAsymmetry), une montagne allongée (PeakElongation), et PeakSpurCount contreforts (arêtes qui descendent
        // du sommet, d'autant plus fines que PeakSpurSharpness est haut).
        constexpr double PeakAsymmetry = 0.2;
        constexpr double PeakElongation = 0.1;
        constexpr double PeakSpurs = 0.25;
        constexpr double PeakSpurSharpness = 6.0;
        constexpr std::uint32_t PeakSpurCount = 4;
        constexpr double PeakStretchSoftness = 0.2; // largeur du minimum doux qui borne l'allongement
        // Union douce des sommets voisins (k x log(somme des exp(h / k))) : un col arrondi entre eux, pas une arête vive.
        constexpr double PeakBlend = 0.04;
        // Ravines (Terrain::Gullies) : amplitude de la première octave (fraction du relief) ; pentes (m/m) où elles
        // commencent et où elles sont pleines. Rien sur le plat : les plaines restent lisses pour se poser, et les
        // sommets et cols, où la pente n'a pas de direction nette, ne tournent pas en tourbillons.
        constexpr double GullyAmplitude = 0.09;
        constexpr double GullyStartSlope = 0.08;
        constexpr double GullyFullSlope = 0.35;
        constexpr double GullyGain = 0.5; // amplitude d'une octave à la suivante
        // Les ravines déjà posées comptent ce nombre de fois dans la pente que suivent les suivantes : plus haut, elles
        // bifurquent davantage (des branches plutôt que des sillons parallèles).
        constexpr double GullyBranch = 1.5;
        // Décalage des points des cellules (fraction de cellule) et netteté de leur poids (exp(-netteté x d²)) : avec
        // 0,25 et 4, les cellules hors du voisinage 3 x 3 x 3 pèsent moins de 0,2 % (pas de marche visible).
        constexpr double GullyJitter = 0.5;
        constexpr double GullySharpness = 4.0;
        // D'après Rune Skovbo Johansen (« Fast and Gorgeous Erosion Filter », 2026, depuis son article) : part du sillon
        // autour de la cible (< 1 : crêtes nettes, les fonds gardent la place des octaves fines).
        constexpr double GullyWeight = 0.5;
        // Largeur (en |pente du sillon| normalisée) sur laquelle le masque des crêtes s'arrondit au lieu de plier.
        constexpr double GullyCreaseSoftness = 0.2;
        // Part du relief des montagnes et des collines dans leur zone.
        constexpr double MountainWeight = 0.85;
        constexpr double HillWeight = 0.15;
        // Cratères (Terrain::Craters) : au plus un par maille d'un réseau 3D par taille, placé au hasard dans sa maille,
        // chaque taille deux fois plus fine que la précédente (quatre fois plus de places par surface : autant de
        // cratères par taille que sur la Lune, où leur nombre est en 1 / diamètre²). Seules comptent les mailles dont
        // le point tombe près de la sphère (CraterSlabInner, effacé à CraterSlabOuter). Rayon : de la moitié à
        // CraterRadius maille ; éjectas jusqu'à CraterReach rayons. Tout tient à moins d'une demi-maille du point
        // (√(0,2² + 0,18² x 2,5²) < 0,5) : les 2 x 2 x 2 mailles autour de lui suffisent.
        constexpr std::uint32_t CraterOctaves = 10;
        constexpr double CraterRadius = 0.18;
        constexpr double CraterReach = 2.5;
        constexpr double CraterSlabInner = 0.15;
        constexpr double CraterSlabOuter = 0.2;
        // Densité au-delà de 1 : jusqu'à CraterCopies réseaux par taille, décalés les uns des autres (copie c : c x
        // CraterCopyCell mailles plus la fraction de c x CraterCopyShift, pour d'autres tirages et d'autres places).
        constexpr std::uint32_t CraterCopies = 4;
        constexpr Math::Vector3d CraterCopyCell{17.0, 31.0, 47.0};
        constexpr Math::Vector3d CraterCopyShift{0.37, 0.71, 0.53};
        // Un cratère n'apparaît que sur les tuiles où sa maille fait au moins 2^CraterDetailShift fois l'écart que
        // GetOctaves demande aux autres couches : environ un diamètre pour deux sommets de la tuile. Plus tôt, les petits
        // cratères tomberaient entre les sommets (du bruit, et cher).
        constexpr std::uint32_t CraterDetailShift = 4;
        // Cratère complexe (plus grand que craterComplex) : fond plat jusqu'à CraterFloor de son rayon et pic central
        // (CraterPeak de la profondeur, sur CraterPeakRadius du rayon), pleins à deux fois craterComplex ; sa profondeur
        // croît alors comme la racine du rayon (les grands cratères sont proportionnellement moins profonds).
        constexpr double CraterFloor = 0.5;
        constexpr double CraterPeak = 0.35;
        constexpr double CraterPeakRadius = 0.25;
        // Usure : un cratère au plus usé garde (1 - CraterWorn) de sa profondeur ; son rebord s'efface.
        constexpr double CraterWorn = 0.8;

        // Érosion : chaque octave est atténuée là où la couche est déjà en pente (1 / (1 + force x pente²), la pente
        // en mètres par mètre). Les versants restent lisses et creusés de ravines, le détail se garde pour les sommets
        // et les replats, comme un relief usé par l'eau (méthode d'Inigo Quilez). Seule une octave plus grande ou la
        // même compte : une tuile sans les octaves fines garde le même terrain que ses enfants, au détail près.
        constexpr double ErosionHills = 4.0;
        constexpr double ErosionDetail = 3.0;
        // Déformation du domaine : le point où se lit une couche est poussé (en radians, sur la sphère) le long de la
        // pente d'un bruit lent. Côtes découpées, chaînes de montagnes allongées et tordues au lieu de taches rondes.
        // La grande déformation touche les continents et les zones, la petite s'y ajoute pour les montagnes et les
        // collines ; le détail fin n'est pas déformé.
        constexpr double WarpLarge = 0.06;
        constexpr double WarpSmall = 0.012;
        // Ondulations (ReliefShape::undulationHeight et undulationWidth) : bruit doux de 3 octaves qui casse le plat des
        // grandes plaines sans y faire de collines. Pleines sur les terres, effacées dans les montagnes (arêtes nettes)
        // et au fond des bassins ; elles ne s'érodent pas (trop douces pour avoir des versants).
        constexpr double UndulationLand = 0.5; // part gardée dans les bassins (sous les mers : peu visible)

        // Paysages par région (ReliefShape::landscapes) : un bruit lent r partage les terres en trois, r haut : plateaux et
        // buttes, r bas : vallons, entre les deux : plaines lisses. Hors des montagnes et des bassins.
        constexpr double MesaRegionStart = 0.03; // r où les plateaux commencent, et où ils sont pleins
        constexpr double MesaRegionEnd = 0.16;
        constexpr double ValeRegionStart = 0.02; // -r, de même pour les vallons
        constexpr double ValeRegionEnd = 0.16;
        // Un plateau : là où son bruit dépasse un seuil, haut au bord de la région (buttes isolées), bas en son cœur
        // (grands plateaux coupés de vallées). Au pied, un talus en pente douce (MesaTalus de la hauteur), puis la falaise ;
        // au-dessus, un second étage en retrait.
        constexpr double MesaRare = 0.3;
        constexpr double MesaCommon = 0.02;
        constexpr double MesaTalus = 0.3;
        constexpr double MesaTalusWidth = 0.07; // en unités du bruit
        constexpr double MesaCliff = 0.035;
        constexpr double MesaStep = 0.16;       // écart au seuil du second étage
        constexpr double MesaUpper = 0.35;      // sa part de la hauteur
        // Vallons : des croupes rondes séparées de fonds en V adoucis (|bruit|, arrondi sur ValeSoftness).
        constexpr double ValeSoftness = 0.06;
        constexpr double ValeMiddle = 0.35;     // hauteur moyenne, retirée : les vallons creusent autant qu'ils montent
        constexpr double SmoothPlains = 0.35;   // part des ondulations gardée dans les plaines lisses

        // Échelle d'une couche du relief :
        // - Continent : les continents, à la largeur des continents (à l'échelle du rayon sans elle : quelques-uns par
        //   planète, quelle que soit sa taille) ;
        // - Zone : garde sa taille en mètres (largeur des zones, Terrain::m_zoneScale) : zones des montagnes et des
        //   collines, déformations et détail. À l'échelle du rayon, une planète de 300 km avait des plaines 1,5 fois plus
        //   larges et plus lisses qu'une de 200 km, et une Terre des plaines de plusieurs milliers de kilomètres. Pas à
        //   la largeur des montagnes : des zones aussi fines faisaient de minces bandes sinueuses, des « racines » vues
        //   d'orbite, et le détail plus fin à la même hauteur rendait les plaines trop raides pour se poser. Une zone
        //   large et aux bords doux (ChainStart, ChainEnd, et ChainBase bas pour ne pas faire de plateau) porte plusieurs
        //   sommets, comme un vrai massif ;
        // - Mountain : suit la largeur des montagnes (Terrain::m_scale) : sommets, collines et ravines.
        // - Crater : suit le rayon des plus grands cratères (Terrain::m_craterScale) ;
        // - Undulation : suit la largeur des ondulations (Terrain::m_undulationScale) ;
        // - Landscape, Mesa, Vale : suivent la largeur des paysages, des plateaux et des vallons.
        enum class LayerScale : std::uint8_t { Continent, Zone, Mountain, Crater, Undulation, Landscape, Mesa, Vale };

        // Couches du relief (voir GetHeight), dans l'ordre de TileGpuInputs::cells et de shaders/PlanetRelief.slang.
        struct Layer
        {
            std::uint32_t first; // octaves [first, last)
            std::uint32_t last;
            double gain;
            Math::Vector3d offset; // sépare les couches (sinon elles suivraient les mêmes formes)
            // Échelle de la couche (voir LayerScale) ; une couche plus fine que le rayon perd aussi ses octaves autant
            // de niveaux plus tôt (Terrain::m_shift ou m_zoneShift).
            LayerScale scale;
            double erosion;        // force de l'érosion, 0 : aucune
            // Octaves dont la pente compte pour l'érosion (les suivantes sont atténuées selon la pente déjà connue) : la
            // pente coûte autant que le bruit, et les octaves fines du détail sont les plus nombreuses.
            std::uint32_t erodedOctaves;
        };
        enum LayerIndex { Continents, MountainZone, HillZone, PeakField, Hills, Detail, WarpLargeField, WarpSmallField, GullyField, CraterField, Undulations, Landscapes, Mesas, Vales };
        constexpr std::array<Layer, 14> Layers{{
            {0, 5, 0.5, {0.0, 0.0, 0.0}, LayerScale::Continent, 0.0, 0},
            {1, 3, 0.5, {31.7, -12.3, 7.1}, LayerScale::Zone, 0.0, 0},
            {2, 5, 0.5, {-8.9, 44.2, -19.6}, LayerScale::Zone, 0.0, 0},
            // Sommets : deux réseaux, les grands sommets puis les sommets secondaires (voir Terrain::Peaks).
            {2, 4, 0.5, {17.3, -41.7, 8.9}, LayerScale::Mountain, 0.0, 0},
            {4, 9, 0.5, {5.3, 23.9, -33.1}, LayerScale::Mountain, ErosionHills, 5},
            {DetailFirstOctave, MaxOctaves, DetailGain, {-23.1, 5.7, 31.3}, LayerScale::Zone, ErosionDetail, 6},
            // Déformations : toutes leurs octaves, quel que soit le niveau de la tuile (sinon le terrain glisserait
            // d'un niveau à l'autre).
            {0, 3, 0.5, {-37.9, 13.3, 21.7}, LayerScale::Zone, 0.0, 0},
            {3, 6, 0.5, {11.1, -29.3, -45.7}, LayerScale::Zone, 0.0, 0},
            // Ravines : cellules de 1/12 de la largeur des montagnes (une maille du réseau = longueur d'onde / 2π) et plus
            // fines (voir Terrain::Gullies).
            {3, 7, 0.5, {-2.9, 37.1, 15.3}, LayerScale::Mountain, 0.0, 0},
            // Cratères : une octave par taille (voir Terrain::Craters).
            {0, CraterOctaves, 0.5, {13.7, -7.3, -27.1}, LayerScale::Crater, 0.0, 0},
            // Ondulations : la première octave à la largeur des ondulations, puis sa moitié et son quart.
            {0, 3, 0.5, {41.3, 19.7, -11.9}, LayerScale::Undulation, 0.0, 0},
            // Paysages : les régions, les plateaux (octaves fines : bords de falaise découpés), les vallons.
            {0, 3, 0.5, {-15.7, 51.1, 27.3}, LayerScale::Landscape, 0.0, 0},
            {0, 5, 0.5, {22.9, -5.3, 47.7}, LayerScale::Mesa, 0.0, 0},
            {0, 4, 0.45, {-49.1, -21.7, 3.7}, LayerScale::Vale, 0.0, 0},
        }};
        static_assert([] {
            std::uint32_t count = 0;
            for (const Layer& layer : Layers) {
                count += layer.last - layer.first;
            }
            return count;
        }() == TileGpuInputs::Octaves);

        double FrequencyScale(const Terrain& terrain, LayerScale scale) {
            switch (scale) {
                case LayerScale::Mountain: return terrain.GetScale();
                case LayerScale::Zone: return terrain.GetZoneScale();
                case LayerScale::Crater: return terrain.GetCraterScale();
                case LayerScale::Undulation: return terrain.GetUndulationScale();
                case LayerScale::Landscape: return terrain.GetLandscapeScale();
                case LayerScale::Mesa: return terrain.GetMesaScale();
                case LayerScale::Vale: return terrain.GetValeScale();
                default: return terrain.GetContinentScale();
            }
        }
        std::uint32_t OctaveShift(const Terrain& terrain, LayerScale scale) {
            switch (scale) {
                case LayerScale::Mountain: return terrain.GetScaleShift();
                case LayerScale::Zone: return terrain.GetZoneShift();
                case LayerScale::Crater: return terrain.GetCraterShift();
                case LayerScale::Undulation: return terrain.GetUndulationShift();
                case LayerScale::Landscape: return terrain.GetLandscapeShift();
                case LayerScale::Mesa: return terrain.GetMesaShift();
                case LayerScale::Vale: return terrain.GetValeShift();
                default: return terrain.GetContinentShift();
            }
        }
        // Fréquence en plus d'une couche dont la première octave a cette longueur d'onde (`natural`, m) pour qu'elle ait
        // `width` : seulement plus fine (une petite planète garde la taille que permet son rayon), 1 sans largeur.
        double WidthScale(double natural, double width) {
            return width > 0.0 ? std::clamp(natural / width, 1.0, 65536.0) : 1.0;
        }
        std::uint32_t ShiftOf(double scale) {
            return static_cast<std::uint32_t>(std::ceil(std::log2(scale) - 1e-9));
        }

        // Partie d'un vecteur tangente à la sphère en direction (unitaire).
        Math::Vector3d Tangent(const Math::Vector3d& v, const Math::Vector3d& direction) {
            return v - direction * Math::Dot(v, direction);
        }

        double SmoothStep(double edge0, double edge1, double x) {
            const double t = std::clamp((x - edge0) / (edge1 - edge0), 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        }

        double Fade(double t) {
            return t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
        }

        // Dérivée de Fade.
        double FadeSlope(double t) {
            return 30.0 * t * t * (t * (t - 2.0) + 1.0);
        }

        // Vecteur du gradient de Perlin choisi par hash : Gradient(hash, x, y, z) = Dot(GradientVector(hash), (x, y, z)).
        Math::Vector3d GradientVector(std::uint8_t hash) {
            const std::uint8_t h = hash & 15u;
            const double su = (h & 1u) ? -1.0 : 1.0;
            const double sv = (h & 2u) ? -1.0 : 1.0;
            Math::Vector3d g{};
            (h < 8 ? g.x : g.y) += su;
            (h < 4 ? g.y : (h == 12 || h == 14 ? g.x : g.z)) += sv;
            return g;
        }

        // Profondeur des jupes d'une tuile (bord de longueur `edge`) : assez pour couvrir l'écart avec une voisine
        // plus grossière (le relief qu'elle n'a pas).
        double SkirtDepth(const Terrain& terrain, std::uint32_t octaves, double edge) {
            // Les rivières ne changent le sol que sur les tuiles assez fines (HasValleyDetail) : une voisine plus
            // grossière peut être plus haute ou plus basse de RiverMaxCut au plus (BoundRiver).
            const double rivers = terrain.GetRiverSettings().width > 0.0 && terrain.GetErosion() ? RiverMaxCut + 1.0 : 0.0;
            return 0.05 * edge + 2.0 * terrain.GetOmittedRelief(octaves) + 1.0 + rivers;
        }
    }

    namespace {
        // Réseau des cratères d'une planète de rayon `radius` (Terrain::GetCraterScale…), et la profondeur et la hauteur
        // qu'ils peuvent ajouter au relief.
        struct CraterLayout
        {
            double scale = 1.0;
            std::uint32_t shift = 0;
            std::uint32_t octaves = 0;
            double depth = 0.0;
            double rise = 0.0;
        };
        CraterLayout MakeCraterLayout(double radius, const CraterShape& shape) {
            CraterLayout layout;
            if (shape.density <= 0.0 || shape.maxRadius <= 0.0) {
                return layout;
            }
            // La maille de la première taille fait le rayon des plus grands / CraterRadius ; pas plus grande que celle de
            // l'octave 0 des autres couches (des cratères d'au plus 12 % du rayon de la planète).
            layout.scale = std::clamp(radius * CraterRadius / (BaseFrequency * shape.maxRadius), 1.0, 16777216.0);
            layout.shift = ShiftOf(layout.scale) + CraterDetailShift;
            const double largest = radius * CraterRadius / (BaseFrequency * layout.scale);
            const double sizes = std::floor(std::log2(largest / std::max(shape.minRadius, 1.0e-3))) + 1.0;
            layout.octaves = static_cast<std::uint32_t>(std::clamp(sizes, 1.0, static_cast<double>(CraterOctaves)));
            // Au plus profond (et au plus haut) : chaque taille à son plus grand, deux fois par réseau (cratères qui se
            // chevauchent).
            double density = std::min(shape.density, static_cast<double>(CraterCopies));
            for (std::uint32_t k = 0; k < layout.octaves; ++k) {
                const double diameter = 2.0 * largest * std::ldexp(1.0, -static_cast<int>(k));
                const double copies = std::ceil(density);
                layout.depth += 2.0 * copies * std::max(shape.depth, 0.0) * diameter;
                layout.rise += 2.0 * copies * std::max(shape.rimHeight, 0.0) * diameter;
                density = std::min(density * std::max(shape.smallShare, 0.0), static_cast<double>(CraterCopies));
            }
            return layout;
        }
    }

    double GetCraterDepth(const PlanetComponent& planet, const CraterComponent* craters, const ErosionComponent* erosion) {
        const double crater = craters ? MakeCraterLayout(std::max(static_cast<double>(planet.radius), 1.0), GetReliefShape(planet, craters).craters).depth : 0.0;
        // La carte creuse au plus valleyDepth x relief (ErosionMap::GetDepth), connue avant qu'elle soit calculée.
        const double valleys = erosion ? std::max(static_cast<double>(erosion->valleyDepth), 0.0) * std::max(static_cast<double>(planet.relief), 0.0) : 0.0;
        const double rivers = erosion && erosion->riverWidth > 0.0f ? ErosionMap::MaxRiverDepth : 0.0;
        return crater + valleys + rivers;
    }

    ReliefShape GetReliefShape(const PlanetComponent& planet, const CraterComponent* craters, const ErosionComponent* erosion) {
        ReliefShape shape{.mountainWidth = planet.mountainWidth, .zoneWidth = planet.zoneWidth, .continentWidth = planet.continentWidth,
                          .mountainShare = planet.mountainShare, .hillShare = planet.hillShare, .hillHeight = planet.hillHeight,
                          .peakDensity = planet.peakDensity, .plainRoughness = planet.plainRoughness,
                          .reliefRoughness = planet.reliefRoughness, .gullies = planet.gullyDepth, .gullyDetail = planet.gullyDetail, .erosion = planet.erosion,
                          .warp = planet.warp, .undulationHeight = planet.undulationHeight,
                          .undulationWidth = planet.undulationWidth, .landscapes = planet.landscapes,
                          .landscapeWidth = planet.landscapeWidth, .mesaHeight = planet.mesaHeight, .mesaWidth = planet.mesaWidth,
                          .valeHeight = planet.valeHeight, .valeWidth = planet.valeWidth};
        if (craters && craters->density > 0.0f) { // sans cratère, les autres réglages ne changent rien
            shape.craters = {.density = craters->density, .maxRadius = craters->maxRadius, .minRadius = craters->minRadius,
                             .smallShare = craters->smallShare, .depth = craters->depth, .rimHeight = craters->rimHeight,
                             .wear = craters->wear, .complexRadius = craters->complexRadius};
        }
        if (erosion && planet.relief > 0.0f) { // sans relief, pas de pente où l'eau coule
            shape.eroded = true;
            shape.valleys = {.cellSize = erosion->cellSize, .strength = erosion->strength, .rain = erosion->rain,
                             .valleyDepth = erosion->valleyDepth, .valleySlope = erosion->valleySlope,
                             .channelArea = erosion->channelArea, .lakeArea = erosion->lakeArea,
                             .lakeDepth = erosion->lakeDepth, .lakeShare = erosion->lakeShare,
                             .deposition = erosion->deposition, .sea = planet.ocean,
                             .seaHeight = planet.seaLevel * 0.01 * planet.relief};
            shape.riverArea = std::max(static_cast<double>(erosion->riverArea), 0.0);
            shape.riverWidth = std::max(static_cast<double>(erosion->riverWidth), 0.0);
            shape.riverMinWidth = std::clamp(static_cast<double>(erosion->riverMinWidth), 0.0, shape.riverWidth);
            // Le niveau des cours d'eau qui ont un lit est relevé le long de leur tracé, dans la carte.
            shape.valleys.riverArea = shape.riverWidth > 0.0 ? shape.riverArea : 0.0;
            shape.lakes = erosion->lakes;
        }
        return shape;
    }

    void Terrain::SetErosion(std::shared_ptr<const ErosionMap> erosion) {
        m_erosion = erosion && !erosion->IsEmpty() ? std::move(erosion) : nullptr;
        m_rivers = {};
        if (m_erosion && m_riverWidth > 0.0) {
            // Surfaces en débit : une maille draine (πR / 2n)² m² (projection équi-angle), la pluie comprise dans le
            // débit. Le lit atteint sa largeur pleine vers 5 000 km² (sa largeur suit la racine de la surface).
            const double cell = m_radius * (std::numbers::pi / 2.0) / static_cast<double>(m_erosion->GetResolution());
            const double cellArea = cell * cell * 1.0e-6; // km²
            m_rivers = {.radius = m_radius, .minFlow = std::max(m_riverArea, 1.0e-3) / cellArea,
                        .fullFlow = std::max(5000.0, m_riverArea) / cellArea, .width = m_riverWidth,
                        .minWidth = m_riverMinWidth};
        }
    }

    std::shared_ptr<const Terrain> MakeTerrain(const PlanetComponent& planet, const CraterComponent* craters,
                                               const ErosionComponent* erosion, bool wait, bool* pending) {
        const ReliefShape shape = GetReliefShape(planet, craters, erosion);
        auto terrain = std::make_shared<Terrain>(planet.radius, planet.relief, planet.seed, shape);
        std::shared_ptr<const ErosionMap> map = shape.eroded ? ErosionMap::Request(*terrain, shape.valleys, wait) : nullptr;
        if (pending) {
            *pending = shape.eroded && !map;
        }
        terrain->SetErosion(std::move(map));
        return terrain;
    }

    Terrain::Terrain(const PlanetComponent& planet, const CraterComponent* craters)
        : Terrain(planet.radius, planet.relief, planet.seed, GetReliefShape(planet, craters)) {}

    Terrain::Terrain(double radius, double relief, std::int32_t seed, const ReliefShape& shape)
        : m_radius(std::max(radius, 1.0)), m_relief(std::max(relief, 0.0)), m_riverArea(shape.riverArea),
          m_riverWidth(shape.eroded ? shape.riverWidth : 0.0), m_riverMinWidth(shape.eroded ? shape.riverMinWidth : 0.0),
          m_lakes(shape.eroded && shape.lakes) {
        // Longueur d'onde de la première octave d'une couche à l'échelle du rayon.
        const auto natural = [&](LayerIndex index) {
            return m_radius * 2.0 * std::numbers::pi / (BaseFrequency * std::ldexp(1.0, static_cast<int>(Layers[index].first)));
        };
        // Largeur des montagnes : la longueur d'onde du réseau des sommets (2π mailles), qui fait sinon environ un rayon.
        m_scale = WidthScale(natural(PeakField), shape.mountainWidth);
        m_shift = ShiftOf(m_scale);
        // Largeur des zones : la longueur d'onde du bruit des chaînes (2πR / 3, 419 km à 200 km de rayon).
        m_zoneScale = WidthScale(natural(MountainZone), shape.zoneWidth);
        m_zoneShift = ShiftOf(m_zoneScale);
        // Largeur des continents : la longueur d'onde de leur première octave (2πR / 1,5, 838 km à 200 km de rayon).
        m_continentScale = WidthScale(natural(Continents), shape.continentWidth);
        m_continentShift = ShiftOf(m_continentScale);
        // Largeur des ondulations : la longueur d'onde de leur première octave (à l'échelle du rayon sans elle).
        m_undulationScale = WidthScale(natural(Undulations), shape.undulationWidth);
        m_undulationShift = ShiftOf(m_undulationScale);
        // Largeurs des paysages, de même.
        m_landscapeScale = WidthScale(natural(Landscapes), shape.landscapeWidth);
        m_landscapeShift = ShiftOf(m_landscapeScale);
        m_mesaScale = WidthScale(natural(Mesas), shape.mesaWidth);
        m_mesaShift = ShiftOf(m_mesaScale);
        m_valeScale = WidthScale(natural(Vales), shape.valeWidth);
        m_valeShift = ShiftOf(m_valeScale);
        const double landscapes = std::clamp(shape.landscapes, 0.0, 1.0);
        // Réglages de la forme. Les facteurs déplacent les seuils autour de ceux d'origine (exacts à 1) ; les parts
        // restent au-dessus de 0 (seuils confondus : SmoothStep diviserait par zéro).
        const double mountains = std::max(shape.mountainShare, 0.01);
        const double hills = std::max(shape.hillShare, 0.0);
        const double rough = std::max(shape.reliefRoughness, 0.0);
        m_shape = {.chainStart = ChainStart - (1.0 - ChainStart) * (mountains - 1.0),
                   .chainEnd = ChainEnd - (1.0 - ChainEnd) * (mountains - 1.0),
                   .hillStart = 0.05 - 0.35 * (hills - 1.0),
                   .hillEnd = 0.4 - 0.35 * (hills - 1.0),
                   .detailPlains = DetailPlains * std::max(shape.plainRoughness, 0.0),
                   .detailHills = DetailHills * rough,
                   .detailMountains = DetailMountains * rough,
                   .hillWeight = HillWeight * std::max(shape.hillHeight, 0.0),
                   .gullyAmplitude = GullyAmplitude * std::max(shape.gullies, 0.0),
                   .gullyDetail = std::clamp(shape.gullyDetail, 0.5, 4.0),
                   .erosion = std::max(shape.erosion, 0.0),
                   .warpLarge = WarpLarge * std::max(shape.warp, 0.0),
                   .warpSmall = WarpSmall * std::max(shape.warp, 0.0),
                   .peakChance = static_cast<std::uint32_t>(std::clamp(std::round(shape.peakDensity * 256.0), 0.0, 256.0)),
                   .craterChance = std::clamp(shape.craters.density, 0.0, static_cast<double>(CraterCopies)),
                   .craterGain = std::max(shape.craters.smallShare, 0.0),
                   .craterDepth = std::max(shape.craters.depth, 0.0),
                   .craterRim = std::max(shape.craters.rimHeight, 0.0),
                   .craterWear = std::clamp(shape.craters.wear, 0.0, 1.0),
                   .craterComplex = std::max(shape.craters.complexRadius, 1.0),
                   .undulation = m_relief > 0.0 ? std::max(shape.undulationHeight, 0.0) / m_relief : 0.0,
                   .landscapes = landscapes,
                   .mesa = m_relief > 0.0 ? landscapes * std::max(shape.mesaHeight, 0.0) / m_relief : 0.0,
                   .vale = m_relief > 0.0 ? landscapes * std::max(shape.valeHeight, 0.0) / m_relief : 0.0};
        const CraterLayout craters = MakeCraterLayout(m_radius, shape.craters);
        m_craterScale = craters.scale;
        m_craterShift = craters.shift;
        m_craterOctaves = craters.octaves;
        m_craterDepth = craters.depth;
        m_craterRise = craters.rise;
        // Environ 1,5 m entre deux sommets au niveau le plus fin.
        const double faceEdge = 0.5 * std::numbers::pi * m_radius;
        const double levels = std::ceil(std::log2(faceEdge / (1.5 * static_cast<double>(TileQuads))));
        m_maxLevel = static_cast<std::uint32_t>(std::clamp(levels, 0.0, static_cast<double>(MaxLevel)));

        // Permutation tirée de la graine, mélangée à la main : std::shuffle ne donne pas le même ordre selon le
        // compilateur, std::mt19937 si.
        std::array<std::uint8_t, 256> values{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            values[i] = static_cast<std::uint8_t>(i);
        }
        std::mt19937 random(static_cast<std::uint32_t>(seed));
        for (std::uint32_t i = 255; i > 0; --i) {
            std::swap(values[i], values[random() % (i + 1)]);
        }
        for (std::uint32_t i = 0; i < 512; ++i) {
            m_permutation[i] = values[i & 255u];
        }
        const double riverLevel = std::ceil(std::log2(faceEdge / (MaxRiverSpacing * static_cast<double>(TileQuads))));
        m_riverOctaves = GetOctaves(static_cast<std::uint32_t>(std::clamp(riverLevel, 0.0, static_cast<double>(m_maxLevel))));
        const double valleyLevel = std::ceil(std::log2(faceEdge / (MaxValleySpacing * static_cast<double>(TileQuads))));
        m_valleyOctaves = GetOctaves(static_cast<std::uint32_t>(std::clamp(valleyLevel, 0.0, static_cast<double>(m_maxLevel))));
    }

    std::uint32_t Terrain::GetOctaves(std::uint32_t level) const {
        // L'octave k a une longueur d'onde de 2π/(BaseFrequency.2^k) rayons ; les sommets d'un niveau sont espacés
        // de (π/2)/(TileQuads.2^niveau) rayons. On garde les octaves au moins deux fois plus grandes que cet écart.
        const double spacing = 0.5 * std::numbers::pi / (static_cast<double>(TileQuads) * std::ldexp(1.0, static_cast<int>(level)));
        const double wavelength = 2.0 * std::numbers::pi / BaseFrequency;
        const double octaves = std::floor(std::log2(wavelength / (2.0 * spacing))) + 1.0;
        // Une octave d'une couche à la largeur des montagnes compte comme m_shift octaves plus loin, d'une couche Zone
        // comme m_zoneShift (voir Fbm).
        const std::uint32_t most = std::max(MaxOctaves + std::max({m_shift, m_zoneShift, m_continentShift}),
                                            m_craterOctaves > 0 ? m_craterShift + m_craterOctaves : 0u);
        return static_cast<std::uint32_t>(std::clamp(octaves, 1.0, static_cast<double>(most)));
    }

    Terrain::Sample Terrain::Noise(const Math::Vector3d& p, bool withGradient) const {
        // Bruit de Perlin et sa pente exacte (dérivée de la courbe d'atténuation Fade comprise) : le mélange trilinéaire
        // des valeurs aux 8 coins, écrit en polynôme de u, v, w pour se dériver.
        const double fx = std::floor(p.x);
        const double fy = std::floor(p.y);
        const double fz = std::floor(p.z);
        const auto X = static_cast<std::uint32_t>(static_cast<std::int64_t>(fx) & 255);
        const auto Y = static_cast<std::uint32_t>(static_cast<std::int64_t>(fy) & 255);
        const auto Z = static_cast<std::uint32_t>(static_cast<std::int64_t>(fz) & 255);
        const Math::Vector3d f{p.x - fx, p.y - fy, p.z - fz};
        const Math::Vector3d u{Fade(f.x), Fade(f.y), Fade(f.z)};
        const Math::Vector3d du{FadeSlope(f.x), FadeSlope(f.y), FadeSlope(f.z)};
        const auto& P = m_permutation;
        const std::uint32_t A = P[X] + Y;
        const std::uint32_t AA = P[A] + Z;
        const std::uint32_t AB = P[A + 1] + Z;
        const std::uint32_t B = P[X + 1] + Y;
        const std::uint32_t BA = P[B] + Z;
        const std::uint32_t BB = P[B + 1] + Z;
        // Coins a (0,0,0), b (1,0,0), c (0,1,0), d (1,1,0), e (0,0,1), f (1,0,1), g (0,1,1), h (1,1,1).
        const Math::Vector3d ga = GradientVector(P[AA]), gb = GradientVector(P[BA]), gc = GradientVector(P[AB]),
                             gd = GradientVector(P[BB]), ge = GradientVector(P[AA + 1]), gf = GradientVector(P[BA + 1]),
                             gg = GradientVector(P[AB + 1]), gh = GradientVector(P[BB + 1]);
        const double va = Math::Dot(ga, f), vb = Math::Dot(gb, f - Math::Vector3d{1, 0, 0}),
                     vc = Math::Dot(gc, f - Math::Vector3d{0, 1, 0}), vd = Math::Dot(gd, f - Math::Vector3d{1, 1, 0}),
                     ve = Math::Dot(ge, f - Math::Vector3d{0, 0, 1}), vf = Math::Dot(gf, f - Math::Vector3d{1, 0, 1}),
                     vg = Math::Dot(gg, f - Math::Vector3d{0, 1, 1}), vh = Math::Dot(gh, f - Math::Vector3d{1, 1, 1});
        const double k1 = vb - va, k2 = vc - va, k3 = ve - va;
        const double k4 = va - vb - vc + vd, k5 = va - vc - ve + vg, k6 = va - vb - ve + vf;
        const double k7 = -va + vb + vc - vd + ve - vf - vg + vh;
        Sample sample;
        sample.value = va + u.x * k1 + u.y * k2 + u.z * k3 + u.x * u.y * k4 + u.y * u.z * k5 + u.z * u.x * k6
                     + u.x * u.y * u.z * k7;
        if (!withGradient) {
            sample.gradient = {};
            return sample;
        }
        sample.gradient = ga + (gb - ga) * u.x + (gc - ga) * u.y + (ge - ga) * u.z + (ga - gb - gc + gd) * (u.x * u.y)
                        + (ga - gc - ge + gg) * (u.y * u.z) + (ga - gb - ge + gf) * (u.z * u.x)
                        + (-ga + gb + gc - gd + ge - gf - gg + gh) * (u.x * u.y * u.z);
        sample.gradient += Math::Vector3d{du.x * (k1 + u.y * k4 + u.z * k6 + u.y * u.z * k7),
                                          du.y * (k2 + u.z * k5 + u.x * k4 + u.z * u.x * k7),
                                          du.z * (k3 + u.x * k6 + u.y * k5 + u.x * u.y * k7)};
        return sample;
    }

    // Somme des octaves [first, min(last, octaves)) d'une couche lue au point `point` (la direction, déformée ou non),
    // octave k à la fréquence BaseFrequency x 2^k, chacune `gain` fois plus basse que la précédente, divisée par la
    // somme des amplitudes de toutes ses octaves [first, last) : de -1 à 1 environ (le plus souvent entre -0,5 et
    // 0,5), à la même échelle quel que soit le nombre d'octaves d'une tuile. slopeScale : mètres par unité de la
    // couche, divisés par le rayon (pente réelle de l'érosion).
    double Terrain::Fbm(const Math::Vector3d& point, const Math::Vector3d& direction, std::uint32_t layerIndex,
                        std::uint32_t octaves, double slopeScale) const {
        const Layer& layer = Layers[layerIndex];
        const double gain = layer.gain;
        const double total = (1.0 - std::pow(gain, static_cast<double>(layer.last - layer.first))) / (1.0 - gain);
        // Une couche plus fine de m_scale perd ses octaves m_shift niveaux plus tôt (m_shift arrondi au-dessus : le
        // GPU fait le même choix sans calcul en virgule) ; de même pour m_zoneScale.
        const std::uint32_t shift = OctaveShift(*this, layer.scale);
        const std::uint32_t last = std::min(layer.last, octaves > shift ? octaves - shift : 0u);
        double sum = 0.0;
        double amplitude = 1.0 / total;
        double frequency = BaseFrequency * std::ldexp(1.0, static_cast<int>(layer.first)) * FrequencyScale(*this, layer.scale);
        Math::Vector3d p = point * frequency + layer.offset;
        Math::Vector3d slope{}; // pente de la couche (par radian), octaves déjà sommées et celle-ci
        for (std::uint32_t k = layer.first; k < last; ++k) {
            const bool eroded = k - layer.first < layer.erodedOctaves;
            const Sample n = Noise(p, eroded);
            const double value = n.value;
            if (eroded) {
                slope += Tangent(n.gradient, direction) * (frequency * amplitude);
            }
            const double steep = slopeScale * Math::Length(slope);
            sum += amplitude * value / (1.0 + layer.erosion * m_shape.erosion * steep * steep);
            amplitude *= gain;
            frequency *= 2.0;
            p *= 2.0;
        }
        return sum;
    }

    double Terrain::Peaks(const Math::Vector3d& point, const Math::Vector3d& direction, std::uint32_t octaves,
                          Math::Vector3d& slope, Math::Vector3d* largeSlope) const {
        slope = {};
        if (largeSlope) {
            *largeSlope = {};
        }
        const Layer& layer = Layers[PeakField];
        // Une tuile trop grossière perd un réseau dont l'écart entre sommets ne tient plus entre ses sommets à elle.
        const std::uint32_t last = std::min(layer.last, octaves > m_shift ? octaves - m_shift : 0u);
        const auto& P = m_permutation;
        double sum = 0.0;     // somme des exp(h / PeakBlend) - 1 : 0 loin de tout sommet
        Math::Vector3d gradient{}; // somme des exp(h / PeakBlend) x pente de h, par radian
        double frequency = BaseFrequency * std::ldexp(1.0, static_cast<int>(layer.first)) * m_scale;
        double scale = 1.0; // hauteur des sommets du réseau
        Math::Vector3d p = point * frequency + layer.offset;
        for (std::uint32_t k = layer.first; k < last; ++k, frequency *= 2.0, p *= 2.0, scale *= PeakSecondary) {
            const Math::Vector3d base{std::floor(p.x), std::floor(p.y), std::floor(p.z)};
            const Math::Vector3d f = p - base;
            const auto cx = static_cast<std::int64_t>(base.x), cy = static_cast<std::int64_t>(base.y), cz = static_cast<std::int64_t>(base.z);
            for (int i = -1; i <= 1; ++i) {
                for (int j = -1; j <= 1; ++j) {
                    for (int l = -1; l <= 1; ++l) {
                        const std::uint32_t h = P[P[P[(cx + i) & 255] + ((cy + j) & 255)] + ((cz + l) & 255)];
                        if (P[h + 3] >= m_shape.peakChance) {
                            continue;
                        }
                        const auto random = [&](std::uint32_t index) { return P[h + index] / 255.0; };
                        const auto vector = [&](std::uint32_t index) {
                            return Math::Vector3d{random(index), random(index + 1), random(index + 2)} - Math::Vector3d{0.5, 0.5, 0.5};
                        };
                        // Du sommet au point : sa part le long de la verticale décide si le sommet est dans la couche,
                        // le reste (tangent) donne la distance et la direction autour du sommet.
                        const Math::Vector3d e = f - Math::Vector3d{double(i), double(j), double(l)} - vector(0) * 0.7 - Math::Vector3d{0.5, 0.5, 0.5};
                        const double radial = Math::Dot(e, direction);
                        const double slab = SmoothStep(PeakSlabOuter, PeakSlabInner, std::abs(radial));
                        const Math::Vector3d flat = e - direction * radial;
                        const double r2 = Math::Dot(flat, flat);
                        if (slab <= 0.0 || r2 >= 1.0) {
                            continue;
                        }
                        const double raw = random(4);
                        const double height = (PeakLowest + (1.0 - PeakLowest) * raw) * slab * scale;
                        const double radius = PeakRadius * (0.6 + 0.4 * raw) * (0.8 + 0.4 * random(5));
                        const double r = std::sqrt(r2);
                        Math::Vector3d slopeOf{}; // pente de t (par maille)
                        double t = 0.0;
                        if (r > 1e-9) {
                            const Math::Vector3d u = flat / r;
                            // Allongement du pied selon la direction u, et sa dérivée par rapport à u (stretchSlope).
                            const Math::Vector3d a1 = vector(6);
                            const Math::Vector3d a2 = vector(9);
                            const double along2 = Math::Dot(u, a2);
                            double stretch = 1.0 + 2.0 * PeakAsymmetry * Math::Dot(u, a1) + PeakElongation * (4.0 * along2 * along2 - 0.5)
                                           - 0.4 * PeakSpurs;
                            Math::Vector3d stretchSlope = a1 * (2.0 * PeakAsymmetry) + a2 * (8.0 * PeakElongation * along2);
                            for (std::uint32_t n = 0; n < PeakSpurCount; ++n) {
                                const Math::Vector3d spur = vector(12 + 3 * n);
                                const double length = Math::Length(spur);
                                const double c = length > 0.0 ? Math::Dot(u, spur) / length : 0.0;
                                if (c > 0.0) {
                                    const double lobe = std::pow(c, PeakSpurSharpness - 1.0);
                                    stretch += PeakSpurs * lobe * c;
                                    stretchSlope += spur * (PeakSpurs * PeakSpurSharpness * lobe / length);
                                }
                            }
                            // Le pied reste à moins d'une maille (voir PeakRadius) : minimum doux avec 1 / radius, sans
                            // cassure de la pente (les ravines la suivent, elles sauteraient).
                            const double gap = stretch - 1.0 / radius;
                            const double root = std::sqrt(gap * gap + PeakStretchSoftness * PeakStretchSoftness);
                            const double clamped = 0.5 * (stretch + 1.0 / radius - root);
                            t = r / (radius * clamped);
                            if (t >= 1.0) {
                                continue;
                            }
                            // Pente de l'allongement : sa dérivée par rapport à u, ramenée au plan tangent, divisée par r.
                            const Math::Vector3d g = stretchSlope - u * Math::Dot(u, stretchSlope) - direction * Math::Dot(direction, stretchSlope);
                            slopeOf = u / (radius * clamped) - g * (0.5 * (1.0 - gap / root) * t / (clamped * r));
                        }
                        // Pointe arrondie sur PeakTip (en part du rayon) : sans elle, la pente changerait d'un coup de sens au
                        // sommet, et les ravines qui la suivent y feraient une marche.
                        const double tip = std::sqrt(t * t + PeakTip * PeakTip);
                        const double norm = std::sqrt(1.0 + PeakTip * PeakTip) - PeakTip;
                        const double rounded = (tip - PeakTip) / norm;
                        slopeOf *= t / (tip * norm);
                        const double rest = 1.0 - rounded;
                        const double lower = std::pow(rest, PeakShape - 1.0);
                        const double shape = lower * rest * (1.0 + PeakTop * PeakShape * rounded);
                        const double shapeSlope = PeakShape * lower * (rest * PeakTop - (1.0 + PeakTop * PeakShape * rounded));
                        const double weight = std::exp(height * shape / PeakBlend);
                        sum += weight - 1.0;
                        gradient += slopeOf * (height * shapeSlope * weight * frequency);
                    }
                }
            }
            if (largeSlope && k == layer.first) {
                *largeSlope = gradient / (1.0 + sum);
            }
        }
        slope = gradient / (1.0 + sum);
        return PeakBlend * std::log1p(sum);
    }

    double Terrain::Gullies(const Math::Vector3d& point, const Math::Vector3d& direction, std::uint32_t octaves,
                            Math::Vector3d slope, double amount) const {
        // Bruit d'érosion (méthode de Clay John et Fewes, affinée d'après l'article de Rune Skovbo Johansen) : dans
        // chaque cellule d'un réseau 3D, des ondes cos le long de la perpendiculaire à la pente, donc des sillons dans
        // le sens de la pente ; les cellules voisines se mélangent par un poids gaussien autour d'un point décalé au
        // hasard, normalisé en partie seulement (x 2, longueur bornée à 1) : là où les cellules se contredisent, les
        // sillons s'effacent au lieu de se briser. Chaque octave suit la pente totale (le massif et les ravines déjà
        // posées) : les petites ravines partent des grandes, en arbre. Fondu : une octave va vers la précédente
        // (d'abord 0) selon un masque, la pente du massif, puis éteint sur les crêtes et les fonds de l'octave
        // précédente (pente du sillon nulle) : les ravines fines naissent sur les flancs des grandes, pas en travers.
        const Layer& layer = Layers[GullyField];
        const std::uint32_t last = std::min(layer.last, octaves > m_shift ? octaves - m_shift : 0u);
        const auto& P = m_permutation;
        double sum = 0.0;
        double amplitude = m_shape.gullyAmplitude * amount;
        double frequency = BaseFrequency * std::ldexp(1.0, static_cast<int>(layer.first)) * m_scale;
        Math::Vector3d p = point * frequency + layer.offset;
        const double steep = Math::Length(slope);
        const double start = std::clamp((steep - GullyStartSlope) / (GullyFullSlope - GullyStartSlope), 0.0, 1.0);
        double mask = 1.0 - (1.0 - start) * (1.0 - start);
        double target = 0.0;
        for (std::uint32_t k = layer.first; k < last; ++k, amplitude *= GullyGain, frequency *= 2.0, p *= 2.0) {
            const double length = Math::Length(slope);
            if (mask <= 0.0 || length <= 0.0) {
                sum += amplitude * target; // masque éteint : l'octave reprend la précédente, sans rien lire
                continue;
            }
            const Math::Vector3d along = Math::Cross(direction, slope) / length; // unitaire, tangent, perpendiculaire à la pente
            const Math::Vector3d nearest{std::floor(p.x + 0.5), std::floor(p.y + 0.5), std::floor(p.z + 0.5)};
            const Math::Vector3d f = p - nearest;
            const auto cx = static_cast<std::int64_t>(nearest.x), cy = static_cast<std::int64_t>(nearest.y),
                       cz = static_cast<std::int64_t>(nearest.z);
            double value = 0.0, change = 0.0, weights = 0.0;
            for (int i = -1; i <= 1; ++i) {
                for (int j = -1; j <= 1; ++j) {
                    for (int l = -1; l <= 1; ++l) {
                        const std::uint32_t h = P[P[P[(cx + i) & 255] + ((cy + j) & 255)] + ((cz + l) & 255)];
                        const Math::Vector3d jitter{P[h] / 255.0 - 0.5, P[h + 1] / 255.0 - 0.5, P[h + 2] / 255.0 - 0.5};
                        const Math::Vector3d d = f - Math::Vector3d{double(i), double(j), double(l)} - jitter * GullyJitter;
                        const double w = std::exp(-GullySharpness * Math::Dot(d, d));
                        const double phase = 2.0 * std::numbers::pi * Math::Dot(d, along);
                        value += std::cos(phase) * w;
                        change -= std::sin(phase) * w;
                        weights += w;
                    }
                }
            }
            value *= 2.0 / weights;
            change *= 2.0 / weights;
            const double wave = std::sqrt(value * value + change * change);
            if (wave > 1.0) {
                value /= wave;
                change /= wave;
            }
            // Pente totale trop faible (un fond ou une crête que les ravines déjà posées aplanissent) : direction mal
            // définie, qui tournerait d'un point à l'autre (et entre le CPU et le GPU) : l'octave n'y pèse pas.
            const double steady = std::clamp((length - GullyStartSlope) / (GullyFullSlope - GullyStartSlope), 0.0, 1.0);
            const double weight = mask * (1.0 - (1.0 - steady) * (1.0 - steady));
            const double faded = target + (GullyWeight * value - target) * weight;
            sum += amplitude * faded;
            // Pente des ravines (m/m) : dérivée de la phase le long de `along`, cellules par radian / rayon.
            slope += along * (GullyBranch * m_relief * amplitude * weight * GullyWeight * change * 2.0 * std::numbers::pi * frequency / m_radius);
            target = faded;
            // |change| adouci : |change| seul plie le masque en V là où le sillon précédent passe par sa crête, et la
            // somme des octaves suivantes en fait une arête en lame (pentes de 30 à 40 vues sur Sol, que les
            // triangles des tuiles découpent en dents de scie).
            const double soft = std::sqrt(change * change + GullyCreaseSoftness * GullyCreaseSoftness) - GullyCreaseSoftness;
            const double crease = 1.0 - (1.0 - soft) * (1.0 - soft);
            mask = (1.0 - std::pow(1.0 - mask, m_shape.gullyDetail)) * crease;
        }
        return sum;
    }

    Math::Vector3d Terrain::Warp(const Math::Vector3d& direction, std::uint32_t layerIndex, double amount) const {
        // Pente d'un bruit lent, tangente à la sphère, en radians : un champ de déplacement sans à-coup. Plus fin de
        // m_zoneScale sur une grande planète, il pousse d'autant moins loin (en radians) : le même en mètres.
        const Layer& layer = Layers[layerIndex];
        const double total = (1.0 - std::pow(layer.gain, static_cast<double>(layer.last - layer.first))) / (1.0 - layer.gain);
        const double scale = FrequencyScale(*this, layer.scale);
        Math::Vector3d p = direction * (BaseFrequency * std::ldexp(1.0, static_cast<int>(layer.first)) * scale) + layer.offset;
        Math::Vector3d warp{};
        double amplitude = amount / (total * scale);
        for (std::uint32_t k = layer.first; k < layer.last; ++k) {
            warp += Tangent(Noise(p, true).gradient, direction) * amplitude;
            amplitude *= layer.gain;
            p *= 2.0;
        }
        return warp;
    }

    namespace {
        // Profil d'un cratère de rayon `radius` (m) à x rayons de son centre (m) : cuvette jusqu'au rebord (x = 1), puis
        // éjectas en 1 / x³, nuls à CraterReach. age : 0 (frais) à 1 (le plus usé que permet `wear`).
        double CraterProfile(const Terrain::ShapeConstants& shape, double x, double radius, double age) {
            const double complex = shape.craterComplex;
            const double size = radius > complex ? 2.0 * complex * std::sqrt(radius / complex) : 2.0 * radius;
            const double worn = shape.craterWear * age;
            const double depth = shape.craterDepth * size * (1.0 - CraterWorn * worn);
            const double rim = shape.craterRim * size * (1.0 - worn);
            if (x >= 1.0) {
                const double tail = 1.0 / (CraterReach * CraterReach * CraterReach);
                return rim * (1.0 / (x * x * x) - tail) / (1.0 - tail);
            }
            const double grown = std::clamp(radius / complex - 1.0, 0.0, 1.0); // 0 : cratère simple, 1 : complexe
            const double floor = CraterFloor * grown;
            const double s = std::max(x - floor, 0.0) / (1.0 - floor);
            const double peak = std::max(1.0 - x / CraterPeakRadius, 0.0);
            return rim - depth + depth * s * s + CraterPeak * grown * depth * peak * peak;
        }
    }

    double Terrain::Craters(const Math::Vector3d& direction, std::uint32_t octaves) const {
        const std::uint32_t last = std::min(m_craterOctaves, octaves > m_craterShift ? octaves - m_craterShift : 0u);
        const Layer& layer = Layers[CraterField];
        const auto& P = m_permutation;
        double sum = 0.0;
        double frequency = BaseFrequency * m_craterScale;
        double density = m_shape.craterChance;
        Math::Vector3d p = direction * frequency + layer.offset;
        for (std::uint32_t k = 0; k < last; ++k) {
            const double cell = m_radius / frequency; // m
            for (std::uint32_t copy = 0; copy < CraterCopies && density > copy; ++copy) {
                const double c = copy;
                const Math::Vector3d shift = CraterCopyShift * c;
                const Math::Vector3d q = p + Math::Vector3d{shift.x - std::floor(shift.x), shift.y - std::floor(shift.y), shift.z - std::floor(shift.z)};
                // Les 2 x 2 x 2 mailles dont un point peut tomber à moins d'une demi-maille de celui-ci.
                const Math::Vector3d base{std::floor(q.x - 0.5), std::floor(q.y - 0.5), std::floor(q.z - 0.5)};
                const Math::Vector3d f = q - base;
                const Math::Vector3d at = base + CraterCopyCell * c;
                const auto cx = static_cast<std::int64_t>(at.x), cy = static_cast<std::int64_t>(at.y), cz = static_cast<std::int64_t>(at.z);
                const double threshold = std::min(density - c, 1.0) * 256.0;
                for (int i = 0; i <= 1; ++i) {
                    for (int j = 0; j <= 1; ++j) {
                        for (int l = 0; l <= 1; ++l) {
                            const std::uint32_t h = P[P[P[(cx + i) & 255] + ((cy + j) & 255)] + ((cz + l) & 255)];
                            if (P[h + 3] >= threshold) {
                                continue;
                            }
                            const auto random = [&](std::uint32_t index) { return P[h + index] / 255.0; };
                            // Du point au centre du cratère (en mailles) : sa part le long de la verticale décide s'il est
                            // dans la couche, le reste donne la distance.
                            const Math::Vector3d e = Math::Vector3d{double(i) + random(0), double(j) + random(1), double(l) + random(2)} - f;
                            const double radial = Math::Dot(e, direction);
                            const double slab = SmoothStep(CraterSlabOuter, CraterSlabInner, std::abs(radial));
                            const Math::Vector3d flat = e - direction * radial;
                            const double radius = CraterRadius * (0.5 + 0.5 * random(4));
                            const double r2 = Math::Dot(flat, flat);
                            if (slab <= 0.0 || r2 >= radius * radius * (CraterReach * CraterReach)) {
                                continue;
                            }
                            sum += slab * CraterProfile(m_shape, std::sqrt(r2) / radius, radius * cell, random(5));
                        }
                    }
                }
            }
            frequency *= 2.0;
            p *= 2.0;
            density = std::min(density * m_shape.craterGain, static_cast<double>(CraterCopies));
        }
        return sum;
    }

    Terrain::WarpedPoints Terrain::GetWarpedPoints(const Math::Vector3d& direction) const {
        // Grandes formes, puis montagnes et collines.
        const Math::Vector3d large = direction + Warp(direction, WarpLargeField, m_shape.warpLarge);
        return {large, large + Warp(direction, WarpSmallField, m_shape.warpSmall)};
    }

    double Terrain::GetHeight(const Math::Vector3d& direction, std::uint32_t octaves, Zones* zones) const {
        return GetShapedHeight(direction, octaves, octaves, zones);
    }

    double Terrain::GetShapedHeight(const Math::Vector3d& direction, std::uint32_t octaves, std::uint32_t riverOctaves, Zones* zones) const {
        const double height = GetReliefHeight(direction, octaves, zones);
        if (!m_erosion) {
            return height;
        }
        // Le relief sans les octaves plus fines que la carte (celui d'où viennent les niveaux des cours d'eau), lu une
        // fois au plus : sur les dépôts et dans la plaine des cours d'eau, le détail fin s'efface vers lui.
        double coarse = 0.0;
        bool hasCoarse = false;
        const auto getCoarse = [&] {
            if (!hasCoarse) {
                coarse = GetReliefHeight(direction, std::min(octaves, GetMapOctaves()));
                hasCoarse = true;
            }
            return coarse;
        };
        const double deposit = m_erosion->GetDeposit(direction);
        const double settled = deposit > 0.0 ? height + (getCoarse() - height) * deposit : height;
        double carved = settled + m_erosion->GetCarve(direction);
        const LakePoint lake = m_lakes ? m_erosion->GetLakePoint(direction) : LakePoint{};
        RiverPoint river = GetRiver(direction, riverOctaves);
        river.ceiling = KeepLakeShore(river.ceiling, lake);
        if (river.smooth <= 0.0 && river.flat <= 0.0 && river.ceiling >= 1.0e7 && river.bound <= NoRiverBound) {
            return m_lakes ? ApplyLake(carved, lake) : carved;
        }
        const double base = m_lakes ? ApplyLake(carved, lake) : carved;
        if (river.smooth > 0.0) {
            // Plaine du cours d'eau : le relief sans les octaves plus fines que la carte, celui d'où vient son niveau
            // (sur un dépôt, déjà en partie lissé).
            carved += (getCoarse() - height) * std::max(river.smooth - deposit, 0.0);
            carved = LiftPlain(carved, river);
        }
        if (m_lakes) {
            carved = ApplyLake(carved, lake);
        }
        return BoundRiver(ApplyRiver(std::max(carved, RiverBound(river, lake)), river), base);
    }

    double Terrain::GetReliefHeight(const Math::Vector3d& direction, std::uint32_t octaves, Zones* zones) const {
        // Cratères : en mètres, ajoutés au relief (une lune peut n'avoir qu'eux).
        const double craters = m_craterOctaves > 0 ? Craters(direction, octaves) : 0.0;
        if (m_relief <= 0.0) {
            if (zones) {
                *zones = {};
            }
            return craters;
        }
        const double toSlope = m_relief / m_radius; // une unité de hauteur (fraction du relief) par radian, en m/m
        const auto [large, small] = GetWarpedPoints(direction);
        // Couches, des plus grandes aux plus fines (octave 0 : environ un quart du tour de la planète) :
        // - continents : terres et bassins ;
        const double continents = Fbm(large, direction, Continents, octaves, 0.0);
        const double land = SmoothStep(-0.26, 0.06, continents);
        // - les collines, et les montagnes en chaînes : des bandes le long des lignes où un bruit lent passe par zéro
        //   (tordues par la déformation), au cœur des continents ; le reste est de la plaine ;
        const double hillZone = SmoothStep(m_shape.hillStart, m_shape.hillEnd, Fbm(large, direction, HillZone, octaves, 0.0));
        const double chains = 1.0 - std::abs(Fbm(large, direction, MountainZone, octaves, 0.0));
        const double mountainZone = SmoothStep(m_shape.chainStart, m_shape.chainEnd, chains) * SmoothStep(0.0, 0.2, continents);
        if (zones) {
            *zones = {hillZone, SmoothStep(m_shape.chainStart - Foothills, m_shape.chainEnd, chains) * SmoothStep(0.0, 0.2, continents)};
        }
        // - les reliefs eux-mêmes, calculés seulement où ils comptent (une plaine ne paie pas les sommets), érodés
        //   selon leur vraie pente ;
        //   les sommets ;
        //   les collines ;
        //   les ravines sur les versants des deux (plus faibles sur les collines), selon leur pente totale.
        double peaks = 0.0;
        Math::Vector3d slope{}; // m/m
        if (mountainZone > 0.0) {
            // Les ravines suivent la pente des grands sommets seuls : celle des petits tourne vite d'un point à
            // l'autre, et les sillons (loin du point de leur cellule) en feraient des murs (pentes de plus de 100 sur
            // un relief haut pour la largeur des montagnes, sous lesquels les floats du GPU s'écartaient du CPU).
            Math::Vector3d peakSlope, largeSlope; // par radian
            peaks = Peaks(small, direction, octaves, peakSlope, &largeSlope);
            slope += largeSlope * (toSlope * MountainWeight * mountainZone * PeakHeight);
        }
        const double hills = hillZone > 0.0 ? Fbm(small, direction, Hills, octaves, toSlope * m_shape.hillWeight * hillZone) : 0.0;
        // Pas de ravines sur les collines : leur pente tourne sans cesse, les sillons y faisaient des creux en vers
        // (vus sur Sol).
        const double gullies = mountainZone > 0.0 ? Gullies(large, direction, octaves, slope, mountainZone) : 0.0;
        // - le détail fin (bosses, rochers), qui baisse moins vite (DetailGain) : faible dans les plaines.
        const double roughness = m_shape.detailPlains + m_shape.detailHills * hillZone + m_shape.detailMountains * mountainZone;
        const double detail = Fbm(direction, direction, Detail, octaves, toSlope * roughness);
        // - les paysages par région : plateaux et buttes, vallons, plaines lisses.
        const double landscape = m_shape.landscapes * land * (1.0 - mountainZone);
        double mesas = 0.0;
        double vales = 0.0;
        double calm = 1.0; // part gardée des ondulations
        if (landscape > 0.0) {
            const double region = Fbm(direction, direction, Landscapes, octaves, 0.0);
            const double mesaRegion = SmoothStep(MesaRegionStart, MesaRegionEnd, region) * land * (1.0 - mountainZone);
            const double valeRegion = SmoothStep(ValeRegionStart, ValeRegionEnd, -region) * land * (1.0 - mountainZone);
            calm = 1.0 - (1.0 - SmoothPlains) * landscape * (1.0 - valeRegion);
            if (zones) {
                zones->mesas = mesaRegion * m_shape.landscapes;
                zones->vales = valeRegion * m_shape.landscapes;
            }
            if (mesaRegion > 0.0) {
                const double threshold = MesaRare + (MesaCommon - MesaRare) * mesaRegion;
                const double above = Fbm(direction, direction, Mesas, octaves, 0.0) - threshold;
                const double lower = MesaTalus * SmoothStep(-MesaTalusWidth, 0.0, above) + (1.0 - MesaTalus) * SmoothStep(0.0, MesaCliff, above);
                const double upper = SmoothStep(MesaStep, MesaStep + MesaCliff, above);
                mesas = SmoothStep(0.0, 0.3, mesaRegion) * ((1.0 - MesaUpper) * lower + MesaUpper * upper);
            }
            if (valeRegion > 0.0) {
                const double n = Fbm(direction, direction, Vales, octaves, 0.0);
                vales = valeRegion * (2.0 * (std::sqrt(n * n + ValeSoftness * ValeSoftness) - ValeSoftness) - ValeMiddle);
            }
        }
        // - les ondulations des plaines.
        const double undulation = m_shape.undulation * (UndulationLand + (1.0 - UndulationLand) * land) * (1.0 - mountainZone) * calm;
        const double undulations = undulation > 0.0 ? Fbm(direction, direction, Undulations, octaves, 0.0) : 0.0;
        // Bassins vers -0,4, plaines vers 0,05 à 0,1, montagnes jusqu'au relief.
        const double height = -0.4 + 0.45 * land + 0.15 * continents
                            + MountainWeight * mountainZone * (ChainBase + PeakHeight * peaks) + gullies
                            + m_shape.hillWeight * hillZone * hills + roughness * detail + undulation * undulations
                            + m_shape.mesa * mesas + m_shape.vale * vales;
        return m_relief * std::clamp(height, -1.0, 1.0) + craters;
    }

    double Terrain::GetOmittedRelief(std::uint32_t octaves) const {
        // Ce que les octaves de rang >= octaves peuvent encore ajouter, au plus fort (montagnes) : la fin de chaque
        // couche, en fraction de la somme de ses amplitudes.
        const auto tail = [](std::uint32_t first, std::uint32_t last, double gain, std::uint32_t octaves) {
            if (octaves >= last) {
                return 0.0;
            }
            const auto from = std::max(octaves, first);
            const double all = (1.0 - std::pow(gain, last - first)) / (1.0 - gain);
            return std::pow(gain, from - first) * (1.0 - std::pow(gain, last - from)) / (1.0 - gain) / all;
        };
        const auto layerTail = [&](LayerIndex index) {
            const Layer& layer = Layers[index];
            const std::uint32_t shift = OctaveShift(*this, layer.scale);
            return tail(layer.first, layer.last, layer.gain, octaves > shift ? octaves - shift : 0u);
        };
        const double omitted = 0.6 * layerTail(Continents) + MountainWeight * PeakHeight * layerTail(PeakField) + m_shape.hillWeight * layerTail(Hills)
                             + 2.0 * m_shape.gullyAmplitude * layerTail(GullyField)
                             + (m_shape.detailPlains + m_shape.detailHills + m_shape.detailMountains) * layerTail(Detail)
                             + m_shape.undulation * layerTail(Undulations)
                             // Une falaise se déplace avec les octaves fines : toute sa hauteur peut manquer.
                             + m_shape.mesa * std::min(layerTail(Mesas) / MesaCliff, 1.0) + 2.0 * m_shape.vale * layerTail(Vales)
                             + (m_shape.mesa + m_shape.vale + m_shape.undulation) * std::min(4.0 * layerTail(Landscapes), 1.0);
        // Cratères omis, chacun à son plus grand (en mètres).
        double craters = 0.0;
        for (std::uint32_t k = octaves > m_craterShift ? octaves - m_craterShift : 0u; k < m_craterOctaves; ++k) {
            const double diameter = 2.0 * CraterRadius * m_radius / (BaseFrequency * m_craterScale * std::ldexp(1.0, static_cast<int>(k)));
            craters += (m_shape.craterDepth + m_shape.craterRim) * diameter;
        }
        return m_relief * omitted + craters;
    }

    double GetSplitDistance(const Terrain& terrain, std::uint32_t level, double splitFactor) {
        // Angle d'une tuile le long des axes de sa face : (π/2) / 2^niveau.
        return splitFactor * 0.5 * std::numbers::pi * terrain.GetRadius() * std::ldexp(1.0, -static_cast<int>(level));
    }

    TileBounds GetTileBounds(const Terrain& terrain, TileKey key) {
        return GetTileBounds(terrain, key, terrain.GetRadius() - 1.5 * terrain.GetRelief() - terrain.GetCraterDepth() - terrain.GetErosionDepth() - 1.0,
                             terrain.GetRadius() + terrain.GetRelief() + terrain.GetCraterRise() + terrain.GetErosionRise());
    }

    TileBounds GetTileBounds(const Terrain& terrain, TileKey key, double lowest, double highest) {
        const double R = terrain.GetRadius();
        const auto x0 = static_cast<std::int64_t>(key.x) * TileQuads;
        const auto y0 = static_cast<std::int64_t>(key.y) * TileQuads;
        const auto at = [&](std::int64_t i, std::int64_t j) {
            return DirectionFromFace(key.face, GridToFace(x0 + i, key.level), GridToFace(y0 + j, key.level));
        };
        constexpr auto half = static_cast<std::int64_t>(TileQuads / 2);
        constexpr auto full = static_cast<std::int64_t>(TileQuads);
        TileBounds bounds;
        bounds.edge = Math::Length(at(full, 0) - at(0, 0)) * R;
        // Les jupes descendent sous le bord de la tuile.
        bounds.skirt = SkirtDepth(terrain, terrain.GetOctaves(key.level), bounds.edge);
        lowest -= bounds.skirt;
        bounds.origin = at(half, half) * R;
        bounds.center = at(half, half) * (0.5 * (lowest + highest));
        // Les coins et les milieux des bords, au plus bas et au plus haut.
        for (const std::int64_t j : {std::int64_t{0}, half, full}) {
            for (const std::int64_t i : {std::int64_t{0}, half, full}) {
                const Math::Vector3d d = at(i, j);
                for (const double r : {lowest, highest}) {
                    bounds.radius = std::max(bounds.radius, Math::Length(d * r - bounds.center));
                }
            }
        }
        return bounds;
    }

    void BuildTile(const Terrain& terrain, TileKey key, TileMesh& mesh) {
        const double R = terrain.GetRadius();
        const std::uint32_t octaves = terrain.GetOctaves(key.level);
        // Grille avec une rangée de plus tout autour : les normales du bord se calculent comme celles du milieu, et
        // celles des deux tuiles voisines tombent pareil (pas de marche de lumière).
        constexpr std::uint32_t Wide = TileSide + 2;
        thread_local std::vector<Math::Vector3d> positions;
        thread_local std::vector<Math::Vector3d> directions;
        thread_local std::vector<Terrain::Zones> zones;
        thread_local std::vector<double> heights;
        positions.resize(Wide * Wide);
        heights.resize(Wide * Wide);
        directions.resize(Wide * Wide);
        zones.resize(Wide * Wide);
        const auto x0 = static_cast<std::int64_t>(key.x) * TileQuads - 1;
        const auto y0 = static_cast<std::int64_t>(key.y) * TileQuads - 1;
        for (std::uint32_t j = 0; j < Wide; ++j) {
            const double t = GridToFace(y0 + j, key.level);
            for (std::uint32_t i = 0; i < Wide; ++i) {
                const Math::Vector3d d = DirectionFromFace(key.face, GridToFace(x0 + i, key.level), t);
                directions[j * Wide + i] = d;
                heights[j * Wide + i] = terrain.GetHeight(d, octaves, &zones[j * Wide + i]);
                positions[j * Wide + i] = d * (R + heights[j * Wide + i]);
            }
        }

        constexpr auto half = static_cast<std::int64_t>(TileQuads / 2);
        mesh.center = DirectionFromFace(key.face, GridToFace(x0 + 1 + half, key.level), GridToFace(y0 + 1 + half, key.level)) * R;
        mesh.vertices.resize(TileVertexCount);
        mesh.radius = 0.0;
        mesh.lowest = std::numeric_limits<double>::max();
        const auto vertex = [&](std::uint32_t i, std::uint32_t j) -> ModelVertex& { return mesh.vertices[j * TileSide + i]; };
        for (std::uint32_t j = 0; j < TileSide; ++j) {
            for (std::uint32_t i = 0; i < TileSide; ++i) {
                const std::uint32_t w = (j + 1) * Wide + (i + 1);
                const Math::Vector3d along = positions[w + 1] - positions[w - 1];
                const Math::Vector3d across = positions[w + Wide] - positions[w - Wide];
                const Math::Vector3d normal = Math::Normalize(Math::Cross(along, across));
                const Math::Vector3d local = positions[w] - mesh.center;
                // uv : zones du relief (biomes des forêts vues de loin, fragmentPlanet).
                vertex(i, j) = {Math::Vector3f(local), Math::Vector3f(normal),
                                {static_cast<float>(zones[w].hills), static_cast<float>(zones[w].mountains)}};
                mesh.radius = std::max(mesh.radius, Math::Length(local));
                mesh.lowest = std::min(mesh.lowest, Math::Length(positions[w]));
            }
        }

        // Forme de la parente : ses sommets (un sur deux de la tuile dans chaque sens) avec son nombre d'octaves, et ses
        // normales, calculées comme elle le fait (voisins à deux pas, une rangée de plus autour). Un sommet entre deux
        // des siens va au milieu du bord de son triangle (la diagonale pour le centre d'un carré : sommets a et c dans
        // BuildTileIndices).
        mesh.morph.resize(TileVertexCount);
        if (key.level == 0) {
            for (std::uint32_t v = 0; v < TileSide * TileSide; ++v) {
                mesh.morph[v] = {{0.0f, 0.0f, 0.0f}, mesh.vertices[v].normal};
            }
        } else {
            constexpr std::uint32_t Coarse = TileQuads / 2 + 3; // de -2 à TileQuads + 2, de deux en deux
            thread_local std::vector<Math::Vector3d> coarse;
            coarse.resize(Coarse * Coarse);
            const std::uint32_t parentOctaves = terrain.GetOctaves(key.level - 1u);
            // Le GPU prend les rivières de la tuile (vallée, lit) pour sa parente, même si la parente n'en a pas.
            for (std::uint32_t cj = 0; cj < Coarse; ++cj) {
                const double t = GridToFace(y0 + 1 + 2 * static_cast<std::int64_t>(cj) - 2, key.level);
                for (std::uint32_t ci = 0; ci < Coarse; ++ci) {
                    const Math::Vector3d d = DirectionFromFace(key.face, GridToFace(x0 + 1 + 2 * static_cast<std::int64_t>(ci) - 2, key.level), t);
                    coarse[cj * Coarse + ci] = d * (R + terrain.GetShapedHeight(d, parentOctaves, octaves));
                }
            }
            // Sommet de la parente au point (i, j) de la tuile (i et j pairs, de 0 à TileQuads) et sa normale.
            const auto parent = [&](std::uint32_t i, std::uint32_t j) -> const Math::Vector3d& {
                return coarse[(j / 2 + 1) * Coarse + (i / 2 + 1)];
            };
            const auto parentNormal = [&](std::uint32_t i, std::uint32_t j) {
                const std::uint32_t c = (j / 2 + 1) * Coarse + (i / 2 + 1);
                return Math::Normalize(Math::Cross(coarse[c + 1] - coarse[c - 1], coarse[c + Coarse] - coarse[c - Coarse]));
            };
            for (std::uint32_t j = 0; j < TileSide; ++j) {
                for (std::uint32_t i = 0; i < TileSide; ++i) {
                    // Les deux sommets de la parente dont celui-ci est le milieu (le même deux fois s'il est à elle).
                    const std::uint32_t i0 = i & ~1u;
                    const std::uint32_t j0 = j & ~1u;
                    const std::uint32_t i1 = i0 + (i & 1u) * 2;
                    const std::uint32_t j1 = j0 + (j & 1u) * 2;
                    const Math::Vector3d target = (parent(i0, j0) + parent(i1, j1)) * 0.5;
                    const Math::Vector3d normal = Math::Normalize(parentNormal(i0, j0) + parentNormal(i1, j1));
                    const Math::Vector3d position = positions[(j + 1) * Wide + (i + 1)];
                    mesh.morph[j * TileSide + i] = {Math::Vector3f(target - position), Math::Vector3f(normal)};
                    mesh.lowest = std::min(mesh.lowest, Math::Length(target));
                    mesh.radius = std::max(mesh.radius, Math::Length(target - mesh.center));
                }
            }
        }

        // Lacs : la surface de l'eau au-dessus de chaque sommet, comme le GPU (PlanetTile.slang) la calcule. Celle des
        // rivières est un ruban à part (ErosionMap::BuildRiverRibbon).
        thread_local std::array<float, TileSide * TileSide + 3> lakes;
        if (GetTileLakes(terrain, key, lakes)) {
            for (std::uint32_t j = 0; j < TileSide; ++j) {
                for (std::uint32_t i = 0; i < TileSide; ++i) {
                    const float level = lakes[j * TileSide + i];
                    if (level != ErosionMap::NoLake) {
                        mesh.morph[j * TileSide + i].lake = static_cast<float>(level - heights[(j + 1) * Wide + (i + 1)]);
                        continue;
                    }
                    // Voisin d'un sommet mouillé : l'eau juste sous son sol (LakeAt dans PlanetTile.slang).
                    for (std::uint32_t n = 0; n < 9; ++n) {
                        const auto x = static_cast<std::int32_t>(i) + static_cast<std::int32_t>(n % 3) - 1;
                        const auto y = static_cast<std::int32_t>(j) + static_cast<std::int32_t>(n / 3) - 1;
                        if (x >= 0 && y >= 0 && x < static_cast<std::int32_t>(TileSide) && y < static_cast<std::int32_t>(TileSide)
                            && lakes[static_cast<std::uint32_t>(y) * TileSide + static_cast<std::uint32_t>(x)] != ErosionMap::NoLake) {
                            mesh.morph[j * TileSide + i].lake = ShoreDepth;
                            break;
                        }
                    }
                }
            }
        }

        // Jupes : le bord parcouru dans le sens trigonométrique (bas, droite, haut, gauche), chaque sommet descendu
        // vers le centre de la planète. Assez profondes pour couvrir l'écart avec une voisine plus grossière (le
        // relief qu'elle n'a pas) ; la normale reste celle du bord, la jupe se confond avec le terrain.
        const double edge = Math::Length(directions[Wide + 1 + TileQuads] - directions[Wide + 1]) * R;
        const double depth = SkirtDepth(terrain, octaves, edge);
        std::uint32_t next = TileSide * TileSide;
        const auto skirt = [&](std::uint32_t i, std::uint32_t j) {
            const std::uint32_t w = (j + 1) * Wide + (i + 1);
            const Math::Vector3d local = positions[w] - directions[w] * depth - mesh.center;
            mesh.morph[next] = mesh.morph[j * TileSide + i]; // glisse avec son bord
            if (mesh.morph[next].lake != NoLakeDepth) {
                mesh.morph[next].lake += static_cast<float>(depth); // la même surface que le bord
            }
            mesh.vertices[next++] = {Math::Vector3f(local), vertex(i, j).normal, vertex(i, j).uv};
            mesh.radius = std::max(mesh.radius, Math::Length(local + Math::Vector3d(mesh.morph[j * TileSide + i].offset)));
        };
        for (std::uint32_t k = 0; k < TileSide; ++k) {
            skirt(k, 0);
        }
        for (std::uint32_t k = 0; k < TileSide; ++k) {
            skirt(TileQuads, k);
        }
        for (std::uint32_t k = 0; k < TileSide; ++k) {
            skirt(TileQuads - k, TileQuads);
        }
        for (std::uint32_t k = 0; k < TileSide; ++k) {
            skirt(0, TileQuads - k);
        }
    }

    double GetTreeGround(const Terrain& terrain, const TileGpuInputs& inputs, const Math::Vector3d& direction, double u, double v,
                         Terrain::Zones* zones) {
        constexpr std::uint32_t C = TileGpuInputs::Columns;
        const std::uint32_t octaves = inputs.options[0];
        const std::uint32_t flags = inputs.wetness[3];
        const double fine = terrain.GetReliefHeight(direction, octaves, zones);
        // Maille de la grille (décalage -2) et place dedans, comme CarveAt.
        const double x = std::clamp(u + 2.0, 0.0, static_cast<double>(C - 1));
        const double y = std::clamp(v + 2.0, 0.0, static_cast<double>(C - 1));
        const std::uint32_t ci = std::min(static_cast<std::uint32_t>(x), C - 2);
        const std::uint32_t cj = std::min(static_cast<std::uint32_t>(y), C - 2);
        const double fu = x - static_cast<double>(ci);
        const double fv = y - static_cast<double>(cj);
        const std::uint32_t p = cj * C + ci;
        const auto bilinear = [&](const float* a) {
            const double low = a[p] + (a[p + 1] - a[p]) * fu;
            const double high = a[p + C] + (a[p + C + 1] - a[p + C]) * fu;
            return low + (high - low) * fv;
        };
        // Relief aux octaves de la carte, lu une fois au plus (dépôts, plaine des cours d'eau).
        double coarse = 0.0;
        bool hasCoarse = false;
        const auto getCoarse = [&] {
            if (!hasCoarse) {
                coarse = terrain.GetReliefHeight(direction, std::min(octaves, flags >> 8 & 255u));
                hasCoarse = true;
            }
            return coarse;
        };
        const double deposit = (flags & 16u) != 0 ? bilinear(inputs.deposit.data()) : 0.0;
        const double settled = deposit > 0.0 ? fine + (getCoarse() - fine) * deposit : fine;
        const double carved = settled + ((flags & 1u) != 0 ? bilinear(inputs.carve.data()) : 0.0);
        const auto withLake = [&](double h) {
            if ((flags & 8u) == 0) {
                return h;
            }
            const double level = std::max({inputs.lakeLevel[p], inputs.lakeLevel[p + 1], inputs.lakeLevel[p + C], inputs.lakeLevel[p + C + 1]});
            return ApplyLake(h, LakePoint{level, bilinear(inputs.lakeGround.data()), bilinear(inputs.lakeWeight.data())});
        };
        double h = carved;
        double top = 1.0e7;
        if ((flags & 2u) != 0) {
            const double a = static_cast<double>(inputs.river[p] >> 24);
            const double b = static_cast<double>(inputs.river[p + 1] >> 24);
            const double c = static_cast<double>(inputs.river[p + C] >> 24);
            const double d = static_cast<double>(inputs.river[p + C + 1] >> 24);
            const double wa = (1.0 - fu) * (1.0 - fv) * a;
            const double wb = fu * (1.0 - fv) * b;
            const double wc = (1.0 - fu) * fv * c;
            const double wd = fu * fv * d;
            const double sum = wa + wb + wc + wd;
            if (sum > 0.0) {
                // Le niveau n'est donné que là où la plaine l'est : pondéré par elle.
                RiverPoint river;
                river.level = (wa * inputs.riverLevel[p] + wb * inputs.riverLevel[p + 1] + wc * inputs.riverLevel[p + C]
                               + wd * inputs.riverLevel[p + C + 1]) / sum;
                river.smooth = sum / 255.0;
                h += (getCoarse() - fine) * std::max(river.smooth - deposit, 0.0);
                h = LiftPlain(h, river);
            }
            top = bilinear(inputs.riverCeiling.data());
        }
        // Plancher des berges : après le lac, avant le plafond (qui ne descend jamais sous lui), comme GetShapedHeight.
        const double bound = (flags & 2u) != 0 ? bilinear(inputs.riverBound.data()) : NoRiverBound;
        return BoundRiver(std::min(std::max(withLake(h), bound), top), withLake(carved));
    }

    bool GetTileLakes(const Terrain& terrain, TileKey key, std::array<float, TileSide * TileSide + 3>& lake) {
        lake.fill(ErosionMap::NoLake);
        bool any = false;
        const ErosionMap* erosion = terrain.GetErosion();
        if (!terrain.HasLakes()) {
            return any;
        }
        const auto x0 = static_cast<std::int64_t>(key.x) * TileQuads;
        const auto y0 = static_cast<std::int64_t>(key.y) * TileQuads;
        const double n = static_cast<double>(erosion->GetResolution());
        std::array<double, TileSide> u{};
        std::array<double, TileSide> v{};
        for (std::uint32_t i = 0; i < TileSide; ++i) {
            u[i] = (GridToFace(x0 + static_cast<std::int64_t>(i), key.level) + 1.0) * 0.5 * n;
            v[i] = (GridToFace(y0 + static_cast<std::int64_t>(i), key.level) + 1.0) * 0.5 * n;
        }
        for (std::uint32_t j = 0; j < TileSide; ++j) {
            for (std::uint32_t i = 0; i < TileSide; ++i) {
                const LakePoint point = erosion->SampleLakePoint(key.face, u[i], v[j]);
                if (HasLakeWater(point)) {
                    lake[j * TileSide + i] = static_cast<float>(point.level);
                    any = true;
                }
            }
        }
        return any;
    }

    bool GetTileRivers(const Terrain& terrain, TileKey key, std::array<std::uint32_t, TileGpuInputs::RiverWords>& river, float* floor,
                       float* level, float* ceiling, float* bound) {
        constexpr std::uint32_t C = TileGpuInputs::Columns;
        river.fill(0u);
        const ErosionMap* erosion = terrain.GetErosion();
        const std::uint32_t octaves = terrain.GetOctaves(key.level);
        if (!erosion || !terrain.HasValleyDetail(octaves)) {
            return false;
        }
        const bool bed = terrain.HasRiverDetail(octaves);
        const auto x0 = static_cast<std::int64_t>(key.x) * TileQuads;
        const auto y0 = static_cast<std::int64_t>(key.y) * TileQuads;
        thread_local std::vector<Math::Vector3d> directions;
        thread_local std::vector<RiverPoint> points;
        directions.resize(C * C);
        points.resize(C * C);
        const double n = static_cast<double>(erosion->GetResolution());
        std::array<double, C> u{};
        std::array<double, C> v{};
        for (std::uint32_t i = 0; i < C; ++i) {
            u[i] = (GridToFace(x0 + static_cast<std::int64_t>(i) - 2, key.level) + 1.0) * 0.5 * n;
            v[i] = (GridToFace(y0 + static_cast<std::int64_t>(i) - 2, key.level) + 1.0) * 0.5 * n;
        }
        // Comme DirectionFromFace, les tangentes une fois par colonne et par ligne.
        const CubeFace& f = CubeFaces[key.face % 6];
        std::array<double, C> a{};
        std::array<double, C> b{};
        for (std::uint32_t i = 0; i < C; ++i) {
            a[i] = std::tan(GridToFace(x0 + static_cast<std::int64_t>(i) - 2, key.level) * QuarterPi);
            b[i] = std::tan(GridToFace(y0 + static_cast<std::int64_t>(i) - 2, key.level) * QuarterPi);
        }
        for (std::uint32_t j = 0; j < C; ++j) {
            for (std::uint32_t i = 0; i < C; ++i) {
                directions[j * C + i] = Math::Normalize(f.normal + f.s * a[i] + f.t * b[j]);
            }
        }
        erosion->GetRiverGrid(key.face, u, v, directions, terrain.GetRiverSettings(), points);
        bool any = false;
        for (std::uint32_t p = 0; p < C * C; ++p) {
            RiverPoint& point = points[p];
            if (!bed) { // la vallée seule, comme Terrain::GetRiver(direction, octaves)
                point.depth = point.bed = point.bank = point.flat = 0.0;
                point.water = ErosionMap::NoLake;
            }
            if (floor) {
                floor[p] = static_cast<float>(point.floor);
            }
            if (level) {
                level[p] = static_cast<float>(point.level);
            }
            if (ceiling) {
                ceiling[p] = static_cast<float>(point.ceiling);
            }
            if (bound) {
                bound[p] = static_cast<float>(point.bound);
            }
            if (point.bank <= 0.0 && point.flat <= 0.0 && point.smooth <= 0.0) {
                continue;
            }
            const auto byte = [](double value) { return static_cast<std::uint32_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255.0)); };
            river[p] = byte(point.bank) | byte(point.bed) << 8 | byte(point.flat) << 16 | byte(point.smooth) << 24;
            any = true;
        }
        return any;
    }

    void PrepareTileGpu(const Terrain& terrain, TileKey key, TileGpuInputs& inputs) {
        const CubeFace& f = CubeFaces[key.face % 6];
        const double R = terrain.GetRadius();
        const std::uint32_t octaves = terrain.GetOctaves(key.level);
        const auto x0 = static_cast<std::int64_t>(key.x) * TileQuads;
        const auto y0 = static_cast<std::int64_t>(key.y) * TileQuads;
        constexpr auto half = static_cast<std::int64_t>(TileQuads / 2);
        const auto tangent = [&](std::int64_t index) { return std::tan(GridToFace(index, key.level) * QuarterPi); };
        const double ac = tangent(x0 + half);
        const double bc = tangent(y0 + half);
        const Math::Vector3d vc = f.normal + f.s * ac + f.t * bc;
        const double lc = Math::Length(vc);
        const Math::Vector3d dc = vc / lc; // = DirectionFromFace au centre : le même que mesh.center / R
        const auto float4 = [](const Math::Vector3d& v, double w) {
            return std::array{static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z), static_cast<float>(w)};
        };
        // Profondeur des jupes : comme BuildTile.
        const double edge = Math::Length(DirectionFromFace(key.face, GridToFace(x0 + TileQuads, key.level), GridToFace(y0, key.level))
                                         - DirectionFromFace(key.face, GridToFace(x0, key.level), GridToFace(y0, key.level))) * R;
        const double depth = SkirtDepth(terrain, octaves, edge);
        inputs.center = float4(dc, lc);
        inputs.axisN = float4(f.normal, R);
        inputs.axisS = float4(f.s, terrain.GetRelief());
        inputs.axisT = float4(f.t, depth);
        inputs.options = {octaves, key.level > 0 ? terrain.GetOctaves(key.level - 1u) : octaves, key.level,
                           terrain.GetScaleShift() | terrain.GetZoneShift() << 8 | terrain.GetContinentShift() << 16
                               | terrain.GetCraterShift() << 24};
        const WetnessLayout wetness = GetWetnessLayout(terrain, key.level);
        inputs.wetness = {wetness.octaves, wetness.side, std::bit_cast<std::uint32_t>(wetness.fade), 0};
        // Creusement de l'érosion aux sommets de la grille, jupes et rangées des normales comprises : le même que
        // GetHeight (à l'arrondi du double près), en float il ne demande rien de plus au GPU. Une tuile sans vallée
        // n'envoie rien.
        if (const ErosionMap* erosion = terrain.GetErosion()) {
            constexpr std::uint32_t C = TileGpuInputs::Columns;
            const double n = static_cast<double>(erosion->GetResolution());
            std::array<double, C> u{};
            std::array<double, C> v{};
            for (std::uint32_t i = 0; i < C; ++i) {
                u[i] = (GridToFace(x0 + static_cast<std::int64_t>(i) - 2, key.level) + 1.0) * 0.5 * n;
                v[i] = (GridToFace(y0 + static_cast<std::int64_t>(i) - 2, key.level) + 1.0) * 0.5 * n;
            }
            erosion->SampleGrid(key.face, u, v, inputs.carve.data());
            // Rangées hors de la face (tuile du bord) : sur la face voisine, par la direction comme GetHeight.
            bool carved = false;
            for (std::uint32_t j = 0; j < C; ++j) {
                for (std::uint32_t i = 0; i < C; ++i) {
                    float& carve = inputs.carve[j * C + i];
                    if (u[i] < 0.0 || u[i] > n || v[j] < 0.0 || v[j] > n) {
                        const Math::Vector3d d = DirectionFromFace(key.face, GridToFace(x0 + static_cast<std::int64_t>(i) - 2, key.level),
                                                                   GridToFace(y0 + static_cast<std::int64_t>(j) - 2, key.level));
                        carve = static_cast<float>(erosion->GetCarve(d));
                    }
                    carved |= carve != 0.0f;
                }
            }
            // Lits des rivières : le GPU y mêle sa hauteur au fond (ApplyRiver), comme GetHeight. Leur eau est un ruban à
            // part (ErosionMap::BuildRiverRibbon).
            const bool rivers = GetTileRivers(terrain, key, inputs.river, inputs.riverFloor.data(), inputs.riverLevel.data(),
                                             inputs.riverCeiling.data(), inputs.riverBound.data());
            const bool lakes = GetTileLakes(terrain, key, inputs.lake);
            // Forme du sol autour des lacs, aux mêmes points (hors de la face : par la direction, comme GetHeight).
            bool shaped = false;
            if (terrain.HasLakes()) {
                for (std::uint32_t j = 0; j < C; ++j) {
                    for (std::uint32_t i = 0; i < C; ++i) {
                        LakePoint point;
                        if (u[i] < 0.0 || u[i] > n || v[j] < 0.0 || v[j] > n) {
                            point = erosion->GetLakePoint(DirectionFromFace(key.face, GridToFace(x0 + static_cast<std::int64_t>(i) - 2, key.level),
                                                                            GridToFace(y0 + static_cast<std::int64_t>(j) - 2, key.level)));
                        } else {
                            point = erosion->SampleLakePoint(key.face, u[i], v[j]);
                        }
                        inputs.lakeLevel[j * C + i] = static_cast<float>(point.level);
                        inputs.lakeGround[j * C + i] = static_cast<float>(point.ground);
                        inputs.lakeWeight[j * C + i] = static_cast<float>(point.weight);
                        shaped |= point.weight > 0.0;
                        if (rivers) {
                            inputs.riverCeiling[j * C + i] = static_cast<float>(KeepLakeShore(inputs.riverCeiling[j * C + i], point));
                            if (HasLakeWater(point)) {
                                inputs.riverBound[j * C + i] = static_cast<float>(NoRiverBound);
                            }
                        }
                    }
                }
            }
            // Dépôts : le détail fin du relief s'y efface (Terrain::GetShapedHeight).
            bool settled = false;
            if (erosion->HasDeposits()) {
                for (std::uint32_t j = 0; j < C; ++j) {
                    for (std::uint32_t i = 0; i < C; ++i) {
                        const double deposit = u[i] < 0.0 || u[i] > n || v[j] < 0.0 || v[j] > n
                                                   ? erosion->GetDeposit(DirectionFromFace(key.face, GridToFace(x0 + static_cast<std::int64_t>(i) - 2, key.level),
                                                                                           GridToFace(y0 + static_cast<std::int64_t>(j) - 2, key.level)))
                                                   : erosion->SampleDeposit(key.face, u[i], v[j]);
                        inputs.deposit[j * C + i] = static_cast<float>(deposit);
                        settled |= deposit > 0.0;
                    }
                }
            }
            inputs.wetness[3] = (carved ? 1u : 0u) | (rivers ? 2u : 0u) | (lakes ? 4u : 0u) | (shaped ? 8u : 0u) | (settled ? 16u : 0u)
                              | std::min(terrain.GetMapOctaves(), 255u) << 8;
        }
        const Terrain::ShapeConstants& shape = terrain.GetShapeConstants();
        const auto narrow = [](double v) { return static_cast<float>(v); };
        inputs.shape = {{{narrow(shape.chainStart), narrow(shape.chainEnd), narrow(shape.hillStart), narrow(shape.hillEnd)},
                         {narrow(shape.detailPlains), narrow(shape.detailHills), narrow(shape.detailMountains), narrow(shape.hillWeight)},
                         {narrow(shape.gullyAmplitude), narrow(shape.erosion), narrow(shape.warpLarge), narrow(shape.warpSmall)},
                         {narrow(shape.peakChance), narrow(shape.craterChance), narrow(shape.craterGain),
                          narrow(terrain.GetCraterOctaves())},
                         {narrow(shape.craterDepth), narrow(shape.craterRim), narrow(shape.craterWear), narrow(shape.craterComplex)},
                         {narrow(shape.gullyDetail), narrow(shape.undulation), narrow(terrain.GetUndulationShift()), 0.0f},
                         {narrow(shape.landscapes), narrow(shape.mesa), narrow(shape.vale), 0.0f},
                         {narrow(terrain.GetLandscapeShift()), narrow(terrain.GetMesaShift()), narrow(terrain.GetValeShift()), 0.0f}}};
        for (std::uint32_t i = 0; i < TileGpuInputs::Columns; ++i) {
            const double a = tangent(x0 + static_cast<std::int64_t>(i) - 2);
            const double b = tangent(y0 + static_cast<std::int64_t>(i) - 2);
            inputs.columns[i] = {static_cast<float>(a - ac), static_cast<float>(a + ac), static_cast<float>(b - bc), static_cast<float>(b + bc)};
        }
        // Point de chaque octave au centre de la tuile, calculé comme Fbm (doublé d'une octave à l'autre) : déformé pour
        // les couches lues aux points déformés, en double. Le GPU n'ajoute que le changement de la déformation.
        const Terrain::WarpedPoints warped = terrain.GetWarpedPoints(dc);
        std::uint32_t octave = 0;
        for (std::uint32_t index = 0; index < Layers.size(); ++index) {
            const Layer& layer = Layers[index];
            const bool small = index == PeakField || index == Hills;
            const bool large = index == Continents || index == MountainZone || index == HillZone || index == GullyField;
            const Math::Vector3d& point = small ? warped.small : large ? warped.large : dc;
            const double scale = FrequencyScale(terrain, layer.scale);
            Math::Vector3d p = point * (BaseFrequency * std::ldexp(1.0, static_cast<int>(layer.first)) * scale) + layer.offset;
            for (std::uint32_t k = layer.first; k < layer.last; ++k, ++octave) {
                const Math::Vector3d cell{std::floor(p.x), std::floor(p.y), std::floor(p.z)};
                inputs.cells[octave] = {static_cast<std::int32_t>(static_cast<std::int64_t>(cell.x) & 255),
                                        static_cast<std::int32_t>(static_cast<std::int64_t>(cell.y) & 255),
                                        static_cast<std::int32_t>(static_cast<std::int64_t>(cell.z) & 255), 0};
                inputs.fractions[octave] = float4(p - cell, BaseFrequency * std::ldexp(1.0, static_cast<int>(k)) * scale);
                p *= 2.0;
            }
        }
        const auto& permutation = terrain.GetPermutation();
        for (std::uint32_t i = 0; i < inputs.permutation.size(); ++i) {
            inputs.permutation[i] = static_cast<std::uint32_t>(permutation[4 * i]) | (static_cast<std::uint32_t>(permutation[4 * i + 1]) << 8)
                                  | (static_cast<std::uint32_t>(permutation[4 * i + 2]) << 16)
                                  | (static_cast<std::uint32_t>(permutation[4 * i + 3]) << 24);
        }
    }

    void BuildTileSurface(const Terrain& terrain, TileKey key, Math::Vector3d& center, std::vector<Math::Vector3f>& positions) {
        // Mêmes calculs que BuildTile, dans le même ordre : mêmes doubles, donc mêmes floats.
        const double R = terrain.GetRadius();
        const std::uint32_t octaves = terrain.GetOctaves(key.level);
        const auto x0 = static_cast<std::int64_t>(key.x) * TileQuads;
        const auto y0 = static_cast<std::int64_t>(key.y) * TileQuads;
        constexpr auto half = static_cast<std::int64_t>(TileQuads / 2);
        center = DirectionFromFace(key.face, GridToFace(x0 + half, key.level), GridToFace(y0 + half, key.level)) * R;
        positions.resize(TileSide * TileSide);
        for (std::uint32_t j = 0; j < TileSide; ++j) {
            const double t = GridToFace(y0 + j, key.level);
            for (std::uint32_t i = 0; i < TileSide; ++i) {
                const Math::Vector3d d = DirectionFromFace(key.face, GridToFace(x0 + i, key.level), t);
                positions[j * TileSide + i] = Math::Vector3f(d * (R + terrain.GetHeight(d, octaves)) - center);
            }
        }
    }
}
