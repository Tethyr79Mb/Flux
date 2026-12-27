#pragma once

#include "Flux/Planetology/GroundDetail.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Flux/Math/Quaternion.hpp"
#include "Planetology/PlanetTileCompute.hpp"
#include "Planetology/VegetationLibrary.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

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
    static_assert(sizeof(PlanetGpu) == 352 + 96 * VegetationSet::MaxBiomes);

    // Tuiles des planètes (PlanetComponent) : pour chaque image, parcourt l'arbre de tuiles de chaque face et retient
    // celles à dessiner, plus fines près de la caméra (Flux/Planetology/Planet.hpp). Les tuiles manquantes sont calculées
    // par le GPU (PlanetTileCompute), les plus urgentes d'abord, au début de l'image suivante ; en attendant, le quart de
    // leur parente qu'elles couvrent reste affiché (jamais de trou). Le CPU ne fait que choisir les tuiles et préparer quelques valeurs
    // par tuile.
    // Chaque tuile occupe une case des pages de PlanetTileCompute (les indices sont communs à toutes) ; MeshRenderer
    // dessine chaque page en un appel indirect.
    class FLUX_API PlanetRenderer {
        public:
        static std::expected<std::unique_ptr<PlanetRenderer>, std::string> Create(RHI::Device& device);

        // Une tuile à dessiner : le point de référence de ses sommets relatif à la caméra (calculé en double) et sa
        // sphère englobante.
        struct Tile
        {
            std::uint32_t tile; // case dans les pages de sommets (PlanetTileCompute)
            Math::Vector3d center;
            Math::Vector3d local; // son centre dans le repère de la planète
            Math::Vector3d sphere; // centre de la sphère englobante, relatif à la caméra
            float radius;
            float edge; // côté de la tuile entière (TileBounds::edge) : écart entre ses sommets = edge / TileQuads
            // Glissement vers la forme parente (voir vertexPlanet dans shaders/Mesh.slang) : distance où il commence,
            // et 1 / sa longueur (0 : aucun).
            float morphStart;
            float morphScale;
            double lowest; // plus petite distance de ses sommets au centre de la planète (océan au-dessus ?)
            float lake;    // plus haute surface d'un lac au-dessus d'un de ses sommets (m, 0 : aucun lac)
            // Ses indices à dessiner (BuildTileIndices) : tous, ou un quart seulement (là où un enfant n'est pas prêt).
            std::uint32_t firstIndex;
            std::uint32_t indexCount;
            TileKey key; // la tuile, ou l'enfant dont elle tient la place (un quart)
            // Son sol est hors du champ : gardée pour l'ombre qu'elle y porte (Collect, castsShadow) ou pour la mer
            // au-dessus d'elle.
            bool shadowOnly = false;
            // Profondeur de ses jupes (TileBounds::skirt) : l'eau les remonte à la surface (vertexOcean).
            float skirt = 0.0f;
        };
        // Une tuile du niveau des plaines semées d'arbres (VegetationRenderer), en vue, qu'elle soit dessinée ou coupée
        // en plus fines ; ou, avec ahead, autour de la caméra et de son trajet (AddPlainsAround).
        struct Plain
        {
            TileKey key;
            Math::Vector3d origin; // point de référence de ses sommets (TileBounds::origin), relatif à la caméra
            double distance;       // de la caméra à sa sphère englobante
            bool ahead = false;    // à semer d'avance, pas à dessiner (peut aussi être en vue : alors en double)
        };
        // Champ de la caméra : la sphère (relative à la caméra) le touche.
        using ViewTest = std::function<bool(const Math::Vector3f& center, float radius)>;
        // Écart entre sommets suffisant pour une tuile gardée seulement pour son ombre, selon sa distance à la caméra
        // (en mètres) : la carte d'ombre n'en voit pas plus fin. Elle n'est pas découpée plus loin.
        using ShadowSpacing = std::function<double(double distance)>;

        // Début d'une image : avant les appels à Collect. Le GPU a fini l'image précédente de même indice. `now` : heure
        // de l'image, d'où vient la vitesse de la caméra (les tests en donnent une).
        void BeginFrame(std::uint32_t frameIndex, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
        // Ajoute à `tiles` les tuiles de la planète à dessiner (`craters` : ses cratères, s'il en a). `position` : son
        // centre relatif à la caméra. Avec
        // `plains`, y ajoute aussi les tuiles du niveau `plainLevel` en vue à moins de `plainRange` mètres : celles
        // visitées, et sous une tuile plus grossière dessinée, celles qu'elle couvre ; puis, marquées ahead, toutes
        // celles à moins de `plainRange` de la caméra ou de là où elle va, en vue ou non. Avec `castsShadow`, les tuiles
        // hors du champ dont l'ombre peut y tomber sont ajoutées aussi (Tile::shadowOnly), sans plaines : une montagne
        // derrière la caméra, soleil dans le dos ; près de la caméra, leurs tuiles fines sont calculées en avance.
        // Une tuile hors du champ est gardée aussi quand la surface de la mer au-dessus d'elle y est (caméra sous l'eau
        // qui regarde vers le haut, ou au ras d'une mer profonde). `waveMargin` : ce que les vagues la soulèvent (m).
        void Collect(Entity entity, const PlanetComponent& planet, const CraterComponent* craters, const ErosionComponent* erosion,
                     const Math::Vector3d& position,
                     const Math::Quaternionf& rotation, const ViewTest& inView, std::vector<Tile>& tiles,
                     std::vector<Plain>* plains = nullptr, std::uint32_t plainLevel = 0, double plainRange = 0.0,
                     const ViewTest* castsShadow = nullptr, const ShadowSpacing* shadowSpacing = nullptr, double waveMargin = 0.0);
        // Détail du sol (DefaultGroundDetail par défaut) : pris en compte au prochain Collect, les tuiles déjà calculées
        // restent bonnes.
        void SetGroundDetail(GroundDetail detail) {
            m_groundDetail = detail;
            m_splitFactor = GetSplitFactor(detail);
        }
        GroundDetail GetGroundDetail() const { return m_groundDetail; }
        // La tuile `key` de la planète est calculée (ou le sera au début de l'image suivante), dessinée ou non.
        bool IsTileReady(Entity entity, TileKey key) const;
        // Forme de la planète (après un Collect) ; nullptr si elle n'est pas dessinée.
        const Terrain* FindTerrain(Entity entity) const {
            const auto state = m_planets.find(entity);
            return state != m_planets.end() ? state->second.terrain.get() : nullptr;
        }
        // Fin de la préparation : choisit les tuiles demandées à calculer (leurs données préparées sur les fils de
        // `jobs`, nullptr : sur ce fil), oublie les planètes disparues et les tuiles inutilisées en trop.
        void EndFrame(std::uint32_t frameIndex, JobSystem* jobs = nullptr);
        // Durée (ms) de la préparation des données des tuiles au dernier EndFrame.
        double GetWriteMilliseconds() const { return m_writeMilliseconds; }
        // Calcule les tuiles choisies par EndFrame, hors d'une passe et avant les dessins.
        void Compute(RHI::CommandList& commands, std::uint32_t frameIndex) { m_compute->Record(commands, frameIndex); }

        // Pages de sommets des tuiles, et leurs indices (communs à toutes) ; nullptr avant la première image.
        const PlanetTileCompute& GetTiles() const { return *m_compute; }
        const RHI::Buffer* GetIndices() const { return m_indices.get(); }
        // Finesses des tuiles dans GetIndices : un sommet sur `step`, à la suite (TileIndexSteps), rangées de même par
        // quart (TileQuarterIndexCount(step) chacun). Les allégées servent aux cartes d'ombre du relief.
        static constexpr std::array<std::uint32_t, 5> TileIndexSteps{1, 2, 4, 8, 16};
        static constexpr std::uint32_t GetFirstIndex(std::uint32_t step) {
            std::uint32_t first = 0;
            for (const std::uint32_t s : TileIndexSteps) {
                if (s == step) {
                    break;
                }
                first += 4 * TileQuarterIndexCount(s);
            }
            return first;
        }
        // Cases occupées par une tuile (gardée pour plus tard ou dessinée), pour le panneau Moteur.
        std::uint32_t GetStoredTileCount() const {
            return m_compute->GetTileCount() - static_cast<std::uint32_t>(m_freeTiles.size());
        }
        // Tuiles demandées à la dernière image et pas encore prêtes (0 : le sol est au détail voulu partout où on le
        // voit). Sert à l'écran de chargement.
        std::uint32_t GetPendingTileCount() const { return m_pendingTiles; }
        // Une tuile demandée n'a pas trouvé de case, aucune ne devant se libérer (« trop de tuiles de planète »).
        bool HasRunOutOfTiles() const { return m_poolExhausted; }
        // Tuiles confiées au GPU à la dernière image (au plus PlanetTileCompute::MaxTilesPerFrame), pour le panneau Moteur.
        std::uint32_t GetScheduledTileCount() const { return m_scheduledTiles; }

        // Rayon de la surface de l'océan (seaLevel : en % du relief autour du rayon).
        static double GetSeaRadius(const PlanetComponent& planet) {
            return std::max(planet.radius, 1.0f) + planet.seaLevel * 0.01 * planet.relief;
        }
        // Sphère (centre `center`, rayon `radius`, repère de la planète) entièrement cachée à `camera` par la courbure
        // d'une sphère de rayon `occluder` (rien n'est plus bas qu'elle), quand rien en elle ne dépasse le rayon `top`.
        static bool IsBehindHorizon(const Math::Vector3d& camera, const Math::Vector3d& center, double radius, double occluder,
                                    double top);

        private:
        PlanetRenderer(RHI::Device& device, std::unique_ptr<PlanetTileCompute> compute)
            : m_device(device), m_compute(std::move(compute)) {}

        static constexpr std::uint32_t NoTile = ~0u;
        // Un nœud de l'arbre déjà visité : sa sphère englobante, et sa tuile si elle est calculée (ou le sera au début
        // de l'image suivante, avant tout dessin).
        struct Node
        {
            TileBounds bounds;
            std::uint32_t tile = NoTile; // sa case dans les pages ; NoTile : pas encore calculée
            double lowest = 0.0;   // au plus bas possible tant que le GPU n'a pas rendu le sien
            double highest = 0.0;  // plus grande distance d'un sommet au centre de la planète, une fois mesurée
            float lake = 0.0f;     // PlanetTileCompute::Stats::lake, une fois mesurée ; avant, celui de la parente
            float error = 0.0f;    // PlanetTileCompute::Stats::error, une fois mesurée
            float parentFactor = 1.0f; // ReliefFactor de la parente : sa distance de coupe règle le glissement de celle-ci
            std::uint64_t lastUsed = 0;
            bool measured = false; // lowest, highest et bounds viennent des hauteurs mesurées par le GPU
            // bounds tirée de ses hauteurs mesurées ou de celles de sa parente ; sinon de tout le relief de la planète
            // (une petite tuile se croirait alors haute de tout le relief : proche de la caméra, découpée pour rien).
            bool tight = false;
        };
        struct Request
        {
            TileKey key;
            double distance;
            bool ahead = false; // seulement pour là où va la caméra : ne retient pas l'écran de chargement
        };
        struct PlanetState
        {
            std::shared_ptr<const Terrain> terrain;
            std::uint64_t owner = 0; // identifie cette planète et cette forme auprès du générateur
            float radius = 0.0f;
            float relief = -1.0f;
            std::int32_t seed = 0;
            Planetology::ReliefShape shape;
            bool pending = false; // carte d'érosion en calcul : terrain sans elle, à refaire quand elle est prête
            std::unordered_map<std::uint64_t, Node> nodes;
            std::vector<Request> requests;
            std::uint64_t lastUsed = 0;
            // Vitesse de la caméra dans le repère de la planète (m/s, lissée) : le sol est demandé en avance là où
            // elle va (Prefetch).
            Math::Vector3d camera;
            Math::Vector3d velocity;
            std::chrono::steady_clock::time_point time;
        };
        // Ce qu'un parcours de l'arbre garde d'une planète (évite de passer dix paramètres).
        struct Visit
        {
            PlanetState& state;
            Math::Vector3d camera; // repère de la planète
            Math::Vector3d position;
            Math::Quaternionf rotation;
            Math::Vector3d ahead; // où sera la caméra dans LookAhead secondes (repère de la planète)
            double minRadius;     // sol le plus bas possible
            double maxRadius;     // sommet le plus haut possible
            const ViewTest& inView;
            std::vector<Tile>& tiles;
            std::vector<Plain>* plains;
            std::uint32_t plainLevel;
            double plainRange;
            const ViewTest* castsShadow;
            const ShadowSpacing* shadowSpacing;
            double seaRadius;     // 0 sans mer
            double waveMargin;
        };

        Node& GetNode(PlanetState& state, TileKey key, const Node* parent = nullptr);
        bool IsCulled(const Visit& visit, const TileBounds& bounds) const; // son sol seul
        bool IsCulled(const Visit& visit, const Node& node) const;         // son sol et la mer au-dessus
        // Dans le champ de la caméra (pas seulement pour son ombre) ; à appeler sur une tuile que IsCulled garde.
        bool IsBehindHorizon(const Visit& visit, const TileBounds& bounds) const;
        bool InView(const Visit& visit, const TileBounds& bounds) const;
        // La surface de la mer ou d'un lac au-dessus de cette tuile, que l'eau dessine avec ses sommets, est dans le champ.
        bool IsWaterInView(const Visit& visit, const Node& node) const;
        // Facteur de la distance de coupe d'un nœud selon son relief (GetSplitDistance x ce facteur) : voir le .cpp.
        static double ReliefFactor(std::uint32_t level, const Node& node);
        double GetNodeSplit(const Terrain& terrain, TileKey key, const Node& node) const;
        void VisitNode(Visit& visit, TileKey key, Node& node);
        void Prefetch(Visit& visit, TileKey key, Node& node, bool around);
        void PrefetchAround(Visit& visit, TileKey key, Node& node);
        void AddPlains(Visit& visit, TileKey key);
        void AddPlainsAround(Visit& visit, TileKey key, Node& node, double around);
        void AddTile(Visit& visit, TileKey key, const Node& node, const TileBounds& bounds, std::uint32_t quarter);
        PlanetState* FindOwner(std::uint64_t owner);
        bool Schedule(PlanetState& state, TileKey key, Node& node, std::uint32_t frameIndex);
        void Retire(Node& node);
        // Cases toutes prises : libère celles des tuiles vues il y a le plus longtemps, pour `requested` tuiles demandées.
        void MakeRoom(std::size_t requested);

        RHI::Device& m_device;
        std::unique_ptr<PlanetTileCompute> m_compute; // avant les nœuds : leurs groupes sont rendus à son layout
        std::unique_ptr<RHI::Buffer> m_indices; // communs à toutes les tuiles
        std::unordered_map<Entity, PlanetState> m_planets;
        std::chrono::steady_clock::time_point m_now;
        std::uint64_t m_frame = 0;
        GroundDetail m_groundDetail = DefaultGroundDetail;
        double m_splitFactor = GetSplitFactor(DefaultGroundDetail);
        bool m_poolFullLogged = false; // « trop de tuiles » signalé une seule fois
        bool m_poolExhausted = false;  // une tuile n'a pas eu de case, sans case rendue à attendre
        std::uint32_t m_pendingTiles = 0;
        std::uint32_t m_scheduledTiles = 0;
        // Cases libérées, réutilisables quand le GPU ne les lit plus (image `frame` + FramesInFlight).
        struct FreeTile
        {
            std::uint32_t tile;
            std::uint64_t frame;
        };
        std::vector<FreeTile> m_freeTiles;
        // Candidates de MakeRoom, gardée d'une image à l'autre (pas d'allocation quand les cases sont pleines).
        struct OldTile
        {
            std::uint64_t lastUsed;
            Node* node;
        };
        std::vector<OldTile> m_oldTiles;
        // Tuiles calculées avec chaque image en vol, dans l'ordre : leurs mesures reviennent quand le GPU a fini.
        struct Computed
        {
            std::uint64_t owner;
            std::uint64_t key;
        };
        std::array<std::vector<Computed>, RHI::FramesInFlight> m_computed;
        std::uint64_t m_nextOwner = 1;
        double m_writeMilliseconds = 0.0;
    };
}
