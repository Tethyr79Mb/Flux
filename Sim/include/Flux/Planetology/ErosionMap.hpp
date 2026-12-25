#pragma once

#include "Flux/SimExport.hpp"
#include "Flux/Math/Vector3.hpp"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <vector>

// Carte d'érosion d'une planète : de vraies vallées, creusées par l'eau qui coule, que le bruit seul ne sait pas
// faire (une vallée dépend de tout l'amont). Calculée une fois depuis la graine, à l'échelle de toute la planète (une
// maille d'environ 1 km), puis gardée en cache ; le relief en formule garde le détail fin par-dessus.
// Le calcul est sur le CPU et déterministe (même carte sur le client et le serveur, quel que soit le nombre de fils) :
// seulement des + - * / et des racines, dans un ordre fixe ; les hauteurs de départ (Terrain::GetHeight, qui passe
// par exp, pow, sin) sont arrondies au 1/16 de mètre pour effacer l'écart d'une bibliothèque mathématique à l'autre.
// Les points de la carte sont les sommets des tuiles d'un niveau (GetLevel) : ceux d'une arête du cube sont partagés
// par ses deux faces, d'où un relief sans marche d'une face à l'autre.
namespace Flux::Planetology {
    class Terrain;

    struct ErosionSettings
    {
        double cellSize = 1000.0;   // m, écart visé entre deux points de la carte
        double strength = 1.0;      // force de l'érosion (vitesse de creusement des cours d'eau)
        double rain = 1.0;          // pluie : multiplie le débit de chaque maille
        double valleyDepth = 0.3;   // creusement le plus profond, en fraction du relief
        double valleySlope = 20.0;  // °, pente des versants des vallées (5 à 50)
        double channelArea = 4.0;   // mailles drainées à partir desquelles l'eau creuse (en dessous : crêtes intactes)
        double lakeArea = 2.0;      // km², surface d'un lac au moins (les plus petits creux restent secs)
        // m, profondeur d'un lac au moins : sur une carte d'un km par maille, les creux de quelques mètres sont des
        // défauts du relief grossier, pas des cuvettes (nappes de 2 à 6 m sur le fond des vallées) ; la rivière les entaille.
        double lakeDepth = 20.0;
        // %, part des terres sous les lacs au plus : les plus grands creux sont gardés, les autres percés (Lindsay 2016) :
        // le bruit du relief fait des cuvettes partout, que des millions d'années d'érosion auraient vidées.
        double lakeShare = 100.0;
        // km² drainés à partir desquels un cours d'eau a un lit (RiverSettings::minFlow) : le niveau de leur eau est relevé
        // finement le long de leur tracé (GetWaterLevel). 0 : pas de lit.
        double riverArea = 0.0;
        // Dépôts (Yuan et al. 2019, coefficient G) : part de la matière venue de l'amont que chaque maille garde, rapportée
        // à sa surface drainée. Là où le courant faiblit (pied des montagnes, fond des vallées), la matière arrachée plus
        // haut se pose : fonds plats, cônes de déjection. 0 : l'eau ne fait que creuser.
        double deposition = 0.0;
        std::uint32_t iterations = 24;
        // Mer : les points sous seaHeight (m au-dessus du rayon) reçoivent l'eau et ne changent pas.
        bool sea = false;
        double seaHeight = 0.0;

        bool operator==(const ErosionSettings&) const = default;
    };

    // Lits des rivières (ErosionMap::GetRiver) : un chenal de quelques mètres à quelques dizaines, creusé au fond des
    // vallées de la carte le long d'un tracé lissé, avec ses berges. Ne change pas la carte (pas dans sa clé).
    struct RiverSettings
    {
        double radius = 0.0;   // m, rayon de la planète
        double minFlow = 0.0;  // débit (mailles drainées, pluie comprise) à partir duquel un cours d'eau a un lit
        double fullFlow = 0.0; // débit où le lit atteint width (sa largeur suit la racine du débit)
        double width = 0.0;    // m, largeur des plus grands fleuves ; 0 : pas de lit
        double minWidth = 0.0; // m, largeur des plus petites rivières (au plus width)

        bool operator==(const RiverSettings&) const = default;
    };

    // Un point du sol près d'une rivière : creusement du lit sous son niveau, part du lit (sable, gravier, sans
    // végétation) et des berges (sol humide, forêts), de 0 à 1. Le sol y devient lerp(sol, floor, flat) (ApplyRiver) :
    // un fond lisse sous le niveau de l'eau dans le lit, sans le détail fin du relief, qui rejoint le sol sur le talus.
    // Du cours d'eau le plus proche : flat, floor et water.
    struct RiverPoint
    {
        double depth = 0.0; // m, positif : profondeur du fond sous le niveau du cours d'eau
        double bed = 0.0;
        double bank = 0.0;
        double flat = 0.0;  // 0 à 1, au 255e (le GPU le reçoit sur 8 bits)
        double floor = 0.0; // m au-dessus du rayon
        // Plaine du cours d'eau (0 à 1, au 255e) : 1 jusqu'au haut du talus, 0 trois largeurs plus loin (plus 60 m). Le
        // détail fin du relief s'y efface (Terrain::GetHeight) : le niveau de l'eau vient de la carte, que ce détail dépassait de
        // dizaines de mètres sur les grandes planètes (eau perchée qui débordait, ou lit en tranchée).
        double smooth = 0.0;
        double water = -3.0e38f; // surface de l'eau (m au-dessus du rayon), ErosionMap::NoLake loin d'un cours d'eau
        double level = -3.0e38f; // niveau du cours d'eau le plus proche (m au-dessus du rayon), dans toute sa plaine
        // Plafond du sol (m au-dessus du rayon, RiverValleyGrade) : le plus bas de tous les cours d'eau proches.
        double ceiling = 1.0e7;
        // Plancher du sol (m au-dessus du rayon, NoRiverBound loin de tout) : le plus haut de tous les cours d'eau
        // proches, le haut de leurs berges (niveau plus RiverBankRise) puis RiverBankFall au-delà du talus. L'eau d'une
        // rivière touche ainsi ses deux berges, même à côté d'une rivière plus basse (affluent, vallée voisine) ; le
        // plafond ne descend jamais sous lui. Pas dans l'eau d'un lac (Terrain::GetShapedHeight).
        double bound = -1.0e7;
    };
    constexpr double NoRiverBound = -1.0e7;

    // Haut des berges au-dessus du niveau d'un cours d'eau (m) : LiftPlain y remonte la plaine.
    constexpr double RiverBankRise = 0.5;
    // Pente du plancher (RiverPoint::bound) au-delà du talus (m par m, 45°) : la berge d'une rivière haute descend vers
    // une rivière plus basse voisine.
    constexpr double RiverBankFall = 1.0;
    // Pente des flancs de la vallée d'un cours d'eau (m par m, 35°) au-delà du haut du talus : le sol y reste sous ce
    // plafond. Sans lui, là où le niveau traverse une bosse de la carte, le lit était une tranchée de 30 m aux parois
    // verticales. Le plafond remonte très vite au bout de la plaine : pas de marche.
    constexpr double RiverValleyGrade = 0.7;
    // Ce que le cours d'eau (plaine, flancs, lit) change au sol, au plus (m, vers le bas et vers le haut) : il ne le
    // change que sur les tuiles assez fines (Terrain::HasValleyDetail), une voisine plus grossière n'en sait rien et les
    // jupes des tuiles doivent couvrir l'écart. Assez pour entailler les bosses que la carte ne voit pas (jusqu'à 290 m
    // sur Sol) : à 60 m, l'eau restait bloquée devant elles. Vers le haut, assez pour que les berges (RiverPoint::bound)
    // passent au-dessus d'un creux que la carte ne voit pas (jusqu'à 60 m sur Sol) : à 30 m, l'eau débordait d'un côté.
    // La jupe de la tuile la plus haute couvre l'écart.
    constexpr double RiverMaxCut = 400.0;
    constexpr double RiverMaxLift = 100.0;
    inline double BoundRiver(double shaped, double base) {
        return std::clamp(shaped, base - RiverMaxCut, base + RiverMaxLift);
    }

    // La plaine remontée au niveau du cours d'eau (plus RiverBankRise) là où elle passe dessous, selon smooth : entre
    // deux points de la carte, son relief creuse jusqu'à 25 m sous ce niveau (sur Sol), l'eau débordait du talus.
    inline double LiftPlain(double h, const RiverPoint& river) {
        return h + std::max(river.level + RiverBankRise - h, 0.0) * river.smooth;
    }
    // Le sol h (m au-dessus du rayon) au point d'une rivière : le lit ne fait que creuser (dans un lac, son fond reste).
    inline double ApplyRiver(double h, const RiverPoint& river) {
        const double cut = std::min(h, river.ceiling);
        return cut + std::min(river.floor - cut, 0.0) * river.flat;
    }

    // Forme du sol autour d'un lac (ErosionMap::SampleLakePoint) : sa surface (level, m au-dessus du rayon), le sol
    // lisse de la carte (ground) et la part du lac (weight : 1 dans le lac, 0,5 sur sa rive, 0 plus loin, bilinéaire).
    // Sans lui, le détail fin du sol dessinait la rive : de l'eau sur des kilomètres là où il passait sous le niveau.
    struct LakePoint
    {
        double level = -3.0e38f; // ErosionMap::NoLake
        double ground = 0.0;
        double weight = 0.0;
    };
    // Le sol h (m au-dessus du rayon) près d'un lac : sous l'eau, le fond lisse de la carte (le détail fin n'y fait plus
    // d'îlots) ; sur la rive, les creux du détail fin (jusqu'à des dizaines de mètres sous la carte) remontés à
    // LakeShoreRise au-dessus de l'eau au plus : une rive plate plutôt qu'un lac qui déborde. Les deux se rejoignent au
    // bord de l'eau de la carte ; s'efface avec la part du lac.
    constexpr double LakeShoreRise = 0.5;
    inline double LakeStep(double x) {
        x = std::clamp(x, 0.0, 1.0);
        return x * x * (3.0 - 2.0 * x);
    }
    // Part du sol lissé sur un dépôt d'épaisseur fill (m) : le détail fin du relief s'efface sur DepositSmoothing m de
    // dépôt (un fond de vallée comblé est plat, ses bosses sont sous la matière).
    constexpr double DepositSmoothing = 10.0;
    inline double DepositWeight(double fill) { return LakeStep(fill / DepositSmoothing); }

    inline double ApplyLake(double h, const LakePoint& lake) {
        if (lake.weight <= 0.0) {
            return h;
        }
        const double depth = lake.level - lake.ground; // de l'eau au-dessus du sol de la carte
        const double weight = LakeStep(lake.weight * 2.0);
        if (depth <= 0.0) {
            return h + std::max(std::min(lake.ground, lake.level + LakeShoreRise) - h, 0.0) * weight;
        }
        const double change = lake.ground - h;
        return h + (std::min(change, 0.0) * LakeStep(depth) + std::max(change, 0.0) * (1.0 - LakeStep(depth * 0.5))) * weight;
    }
    // Un lac a de l'eau en ce point (dans le lac ou sur sa rive, où le sol remonté la cache). La part vaut 0,5 tout
    // juste sur un point de rive : la marge garde la même réponse lue depuis l'une ou l'autre face d'une arête du cube.
    inline bool HasLakeWater(const LakePoint& lake) { return lake.level > -1.0e38 && lake.weight >= 0.5 - 1.0e-6; }
    // Le plancher d'une rivière (RiverPoint::bound), sauf dans l'eau d'un lac : il y ferait une digue.
    inline double RiverBound(const RiverPoint& river, const LakePoint& lake) {
        return HasLakeWater(lake) ? NoRiverBound : river.bound;
    }
    // Le plafond d'une vallée (RiverPoint::ceiling) jamais sous la rive d'un lac : la gorge d'une rivière plus basse
    // (celle qui sort du lac) entaillait sa rive sous sa surface, et l'eau du lac restait en l'air (un mur d'eau). Elle
    // en sort par une marche au bout du lac.
    inline double KeepLakeShore(double ceiling, const LakePoint& lake) {
        return HasLakeWater(lake) && ceiling < 1.0e7 ? std::max(ceiling, lake.level + LakeShoreRise) : ceiling;
    }

    // Surface de l'eau des cours d'eau qui ont un lit, en ruban le long de leur tracé (ErosionMap::BuildRiverRibbon) :
    // un maillage à part, l'eau n'existe que là. Chaque sommet est posé sur le fond du lit (m, repère de la planète,
    // relatif à l'origine donnée), l'eau à depth au-dessus : sa surface est plate en travers, au niveau de l'eau du
    // cours d'eau (RiverPoint::water) ; depth passe sous 0 au bord, où l'eau s'arrête.
    struct RiverRibbon
    {
        std::vector<Math::Vector3f> positions;
        std::vector<Math::Vector3f> ups; // verticale du sommet (unitaire)
        std::vector<float> depths;
        std::vector<std::uint32_t> indices; // triangles
        void Clear() {
            positions.clear();
            ups.clear();
            depths.clear();
            indices.clear();
        }
    };

    class FLUX_SIM_API ErosionMap {
        public:
        // Niveau de tuile le plus fin de la carte : 32 x 64 = 2 048 mailles par côté de face.
        static constexpr std::uint32_t MaxLevel = 6;
        // Pas de voisin (coin du cube, où trois faces se touchent).
        static constexpr std::uint32_t NoNode = 0xFFFFFFFFu;
        // Sens d'écoulement d'un point qui garde son eau (mer, ou point le plus bas d'une planète sans mer).
        static constexpr std::uint8_t Outlet = 0xFF;
        // Lits des rivières : largeur la plus petite (m), profondeur la plus grande (m).
        static constexpr double MinRiverWidth = 3.0;
        static constexpr double MaxRiverDepth = 4.0;
        // Morceaux droits du tracé d'un pas d'un cours d'eau ; le niveau de l'eau est relevé au bout de chacun.
        static constexpr std::uint32_t RiverPieces = 8;
        // Lacs : pas de lac en ce point ; profondeur (m) de l'eau sur la carte à partir de laquelle un point est dans un lac.
        static constexpr float NoLake = -3.0e38f;
        static constexpr double MinLakeDepth = 1.0;

        // Niveau de tuile dont les sommets sont les points de la carte (TileQuads.2^niveau mailles par côté de face),
        // celui dont l'écart des sommets est le plus proche de settings.cellSize.
        static std::uint32_t GetLevel(const Terrain& terrain, const ErosionSettings& settings);
        // Clé du cache : change avec le terrain (rayon, relief, graine, forme), les réglages et la méthode.
        static std::uint64_t GetKey(const Terrain& terrain, const ErosionSettings& settings);

        // Calcule la carte : plusieurs secondes sur une grande planète. threads : 0 = un par cœur.
        static ErosionMap Build(const Terrain& terrain, const ErosionSettings& settings, unsigned threads = 0);
        // Relit la carte dans cacheDirectory si elle y est et correspond, sinon la calcule et l'y enregistre. Un
        // fichier illisible ou d'une autre version est recalculé (avertissement au journal), jamais bloquant.
        static ErosionMap LoadOrBuild(const Terrain& terrain, const ErosionSettings& settings,
                                      const std::filesystem::path& cacheDirectory, unsigned threads = 0);
        // Carte partagée par tous ceux qui en ont besoin (affichage, collision, semis), relue ou calculée sur un fil
        // à part, dans bin/Cache : nullptr tant qu'elle n'est pas prête, sauf avec wait (attend la fin). Les quatre
        // dernières demandées restent en mémoire.
        static std::shared_ptr<const ErosionMap> Request(const Terrain& terrain, const ErosionSettings& settings, bool wait);

        bool IsEmpty() const { return m_resolution == 0; }
        std::uint32_t GetLevel() const { return m_level; }
        // Mailles par côté d'une face (TileQuads.2^GetLevel()) ; points par côté : une de plus.
        std::uint32_t GetResolution() const { return m_resolution; }
        std::uint32_t GetSide() const { return m_resolution + 1; }
        std::uint64_t GetKey() const { return m_key; }
        // Creusement le plus profond possible (m, positif) ; dépôt le plus haut au-dessus du départ (m, positif ou nul).
        double GetDepth() const { return m_depth; }
        double GetRise() const { return m_rise; }
        std::uint32_t GetNodeCount() const { return static_cast<std::uint32_t>(m_carve.size()); }

        // Points : index = (face.(n + 1) + j).(n + 1) + i, en s = -1 + 2i/n (de même pour t et j), comme les sommets
        // des tuiles du niveau GetLevel. Un point d'une arête existe sur chaque face qui la porte ; GetCanonical donne
        // celui qui le représente (le plus petit index), le seul à avoir des voisins et un sens d'écoulement.
        std::uint32_t GetNode(std::uint32_t face, std::uint32_t i, std::uint32_t j) const {
            return (face * GetSide() + j) * GetSide() + i;
        }
        std::uint32_t GetCanonical(std::uint32_t node) const;
        Math::Vector3d GetNodeDirection(std::uint32_t node) const;
        // Les voisins d'un point représentant (8 au plus, NoNode pour les places vides), de toutes ses faces.
        void GetNeighbors(std::uint32_t node, std::uint32_t (&neighbors)[8]) const;
        // Creusement (m, de -GetDepth() à GetRise() : positif là où les dépôts dépassent le départ), débit (mailles
        // drainées, pluie comprise, au moins rain) et voisin où part l'eau (index de GetNeighbors du représentant, ou
        // Outlet) ; les copies d'un point ont les mêmes valeurs. Épaisseur des dépôts (m, 0 hors des dépôts).
        float GetCarve(std::uint32_t node) const { return m_carve[node]; }
        float GetFill(std::uint32_t node) const { return m_fill[node]; }
        float GetFlow(std::uint32_t node) const { return m_flow[node]; }
        std::uint8_t GetFlowDirection(std::uint32_t node) const { return m_direction[node]; }
        std::uint32_t GetReceiver(std::uint32_t node) const;
        // Surface d'un lac (m au-dessus du rayon, comme Terrain::GetHeight) : celle des creux de la carte que l'eau
        // remplit jusqu'à leur seuil (MinLakeDepth au moins), plate, donnée aussi à leurs voisins ; NoLake ailleurs.
        // Rangée sur 16 bits (pas de GetLakeStep m, bien moins d'un mètre).
        double GetLakeLevel(std::uint32_t node) const {
            return m_lake[node] == 0 ? NoLake : m_lakeBase + m_lakeStep * static_cast<double>(m_lake[node]);
        }
        double GetLakeStep() const { return m_lakeStep; }
        // Niveau de l'eau d'un cours d'eau en ce point (m au-dessus du rayon), jamais plus bas que celui de son receveur :
        // la surface d'un lac ; sur le tracé d'un cours d'eau qui a un lit (ErosionSettings::riverArea), le milieu entre
        // le plus haut niveau qui ne dépasse nulle part le sol lissé en amont (bosses entaillées) et le plus bas qui ne
        // passe nulle part dessous en aval (creux remplis) ; ailleurs, le sol de la carte, jamais plus haut que l'amont.
        // Pas de GetWaterStep.
        double GetWaterLevel(std::uint32_t node) const { return m_waterBase + m_waterStep * static_cast<double>(m_water[node]); }
        double GetWaterStep() const { return m_waterStep; }

        // Creusement en un point de la face, u et v de 0 à n (unités de mailles) : Catmull-Rom (lisse, passe par les
        // points), mêlé au bilinéaire sur les deux mailles du bord de la face, où il ne dépend que des points de
        // l'arête (communs aux deux faces). Borné à [-GetDepth(), GetRise()]. Le GPU reçoit ses valeurs aux sommets de chaque
        // tuile (TileGpuInputs::carve).
        double SampleFace(std::uint32_t face, double u, double v) const;
        // SampleFace sur une grille de la face (u[i], v[j]) dans out[j.u.size() + i], plus vite (Catmull-Rom séparé) ;
        // les points hors de la face (u ou v hors de 0 à n) sont laissés tels quels.
        void SampleGrid(std::uint32_t face, std::span<const double> u, std::span<const double> v, float* out) const;
        // Creusement (SampleFace) et débit (bilinéaire) dans une direction (unitaire).
        struct Sample
        {
            double carve = 0.0;
            double flow = 0.0;
        };
        Sample Get(const Math::Vector3d& direction) const;
        double GetCarve(const Math::Vector3d& direction) const;
        // Surface d'un lac en un point de la face (u et v de 0 à n) : la plus haute des points de sa maille qui le
        // touchent (poids bilinéaire non nul), NoLake si aucun n'en a. Constante par morceaux : le sol plus haut fait
        // la rive. Par sa direction (unitaire) : GetLakeLevel.
        double SampleLake(std::uint32_t face, double u, double v) const;
        double GetLakeLevel(const Math::Vector3d& direction) const;
        // Forme du sol autour d'un lac (LakePoint, ApplyLake) en un point de la face, ou par sa direction : level de
        // SampleLake, ground et weight bilinéaires.
        LakePoint SampleLakePoint(std::uint32_t face, double u, double v) const;
        LakePoint GetLakePoint(const Math::Vector3d& direction) const;
        // Part du sol lissé par les dépôts (DepositWeight de leur épaisseur, puis bilinéaire) en un point de la face, ou
        // par sa direction : Terrain::GetShapedHeight y efface le détail fin du relief.
        double SampleDeposit(std::uint32_t face, double u, double v) const;
        double GetDeposit(const Math::Vector3d& direction) const;
        bool HasDeposits() const { return m_rise > 0.0 || m_hasFill; }

        // Lit des rivières dans une direction (unitaire). Le tracé passe par les points de la carte dont le débit
        // dépasse settings.minFlow (Catmull-Rom de point en point, un méandre doux tiré par point) ; à une maille au
        // moins de tout cours d'eau, une seule lecture. Déterministe (+ - * / et racines).
        RiverPoint GetRiver(const Math::Vector3d& direction, const RiverSettings& settings) const;
        // Le même en plusieurs points proches (une tuile) : bien plus vite, les tracés lointains écartés une fois.
        void GetRivers(std::span<const Math::Vector3d> directions, const RiverSettings& settings, std::span<RiverPoint> out) const;
        // Le même sur une grille de la face (directions[j.u.size() + i] au point u[i], v[j] de la face, comme
        // SampleGrid) : la place de chaque point dans la carte sans la chercher (hors de la face, par sa direction).
        void GetRiverGrid(std::uint32_t face, std::span<const double> u, std::span<const double> v,
                          std::span<const Math::Vector3d> directions, const RiverSettings& settings, std::span<RiverPoint> out) const;

        // Ruban de l'eau des cours d'eau dont un point du tracé est à range mètres au plus de direction (unitaire),
        // relatif à origin (m, repère de la planète). Ses sommets suivent le profil du lit (GetRiver) : la surface est
        // celle que GetRiver donne au plus près de chaque tracé.
        void BuildRiverRibbon(const Math::Vector3d& direction, double range, const RiverSettings& settings, const Math::Vector3d& origin,
                              RiverRibbon& out) const;

        bool Save(const std::filesystem::path& file) const;
        // Faux si le fichier manque, est abîmé ou ne porte pas cette clé.
        bool Load(const std::filesystem::path& file, std::uint64_t key);

        private:
        std::uint32_t m_level = 0;
        std::uint32_t m_resolution = 0;
        std::uint64_t m_key = 0;
        double m_depth = 0.0;
        double m_rise = 0.0;
        bool m_hasFill = false; // un dépôt au moins (refait après Build et Load)
        std::vector<double> m_tangents; // tan(s.π/4) des points, i = 0 à n
        std::vector<float> m_carve;
        std::vector<float> m_fill;
        std::vector<float> m_flow;
        std::vector<std::uint8_t> m_direction;
        std::vector<std::uint16_t> m_lake; // 0 : pas de lac
        double m_lakeBase = 0.0;
        double m_lakeStep = 1.0;
        std::vector<std::uint16_t> m_water;
        double m_waterBase = 0.0;
        double m_waterStep = 1.0;
        // Sol de la carte (m au-dessus du rayon, 16 bits) et part du lac (2 dans un lac, 1 sur sa rive, 0 ailleurs) :
        // SampleLakePoint.
        std::vector<std::uint16_t> m_ground;
        double m_groundBase = 0.0;
        double m_groundStep = 1.0;
        std::vector<std::uint8_t> m_lakeWeight;
        // Niveau de l'eau (comme m_water) aux RiverPieces - 1 points intérieurs du tracé de chaque cours d'eau qui a un
        // lit, dans l'ordre de m_profileNodes (représentants, croissants).
        std::vector<std::uint32_t> m_profileNodes;
        std::vector<std::uint16_t> m_profile;
        // Plus grand débit à RiverReach pas au plus de chaque représentant (16 bits hauts du float : l'ordre est
        // gardé) : GetRiver sort tout de suite loin des rivières. Refait après Build et Load, pas enregistré.
        std::vector<std::uint16_t> m_nearFlow;
        // Points du bord des faces (4(n + 1) par face, voir BorderSlot) : leur représentant et ses voisins.
        std::vector<std::uint32_t> m_borderCanonical;
        std::vector<std::uint32_t> m_borderNeighbors;

        void SetLevel(std::uint32_t level);
        void BuildNearFlow(unsigned threads);
        // Relève le sol lissé le long du tracé des cours d'eau qui ont un lit et en tire leur niveau (GetWaterLevel).
        void BuildRiverProfile(const Terrain& terrain, const ErosionSettings& settings, unsigned threads);
        // L'affluent le plus gros d'un point (NoNode s'il n'en a pas) : le tracé le prolonge sans cassure.
        std::uint32_t MainDonor(std::uint32_t node) const;
        // Tracé du pas d'un cours d'eau de node à son receveur : RiverPieces + 1 points (unités du rayon, pas unitaires).
        void GetRiverPoints(std::uint32_t node, Math::Vector3d* points) const;
        // Tracés des cours d'eau qui peuvent toucher la maille (i0, j0) de la face : RiverPieces + 1 points (unités
        // du rayon), largeurs et profondeurs du lit (m), niveaux de l'eau (GetWaterLevel) aux RiverPieces + 1 points.
        void BuildRiverCurves(std::uint32_t face, std::uint32_t i0, std::uint32_t j0, const RiverSettings& settings,
                              const std::function<void(const Math::Vector3d*, const double*, const double*, const double*)>& add) const;
        // Le tracé du pas de node à son receveur, comme BuildRiverCurves le donne.
        void AddRiverCurve(std::uint32_t node, const RiverSettings& settings,
                           const std::function<void(const Math::Vector3d*, const double*, const double*, const double*)>& add) const;
        // Face et place (u, v de 0 à n) d'une direction.
        void Locate(const Math::Vector3d& direction, std::uint32_t& face, double& u, double& v) const;
        std::uint32_t BorderSlot(std::uint32_t face, std::uint32_t i, std::uint32_t j) const;
        bool IsBorder(std::uint32_t i, std::uint32_t j) const {
            return i == 0 || j == 0 || i == m_resolution || j == m_resolution;
        }
        std::uint32_t Canonical(std::uint32_t face, std::uint32_t i, std::uint32_t j) const {
            return IsBorder(i, j) ? m_borderCanonical[BorderSlot(face, i, j)] : GetNode(face, i, j);
        }
    };
}
