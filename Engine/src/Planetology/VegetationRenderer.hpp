#pragma once

#include "Flux/Export.hpp"
#include "Flux/Graphics/ShadowCascades.hpp"
#include "Flux/Math/Quaternion.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Planetology/PlanetRenderer.hpp"
#include "Planetology/TreeSowing.hpp"
#include "Planetology/VegetationLibrary.hpp"
#include "Renderer/ModelCache.hpp"
#include "Renderer/OcclusionCulling.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Flux/Scene/Components/Planet.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace Flux::Planetology {
    // Arbres d'une planète (VegetationComponent), entièrement sur le GPU.
    // Semis : la surface est découpée en plaines, les tuiles de PlanetRenderer d'un niveau fixe (GetPlainLevel, bord
    // d'environ 200 à 400 m). Chaque plaine en vue est semée une fois par le GPU (computeTrees dans
    // shaders/PlanetTrees.slang) : 64 x 64 places, chacune gardée ou non selon le hasard de sa place (toujours le même),
    // les biomes (VegetationLibrary : zone du relief, altitude, climat, forêts), la pente, sur le relief le plus fin ;
    // le biome tire aussi l'espèce de l'arbre. Ses arbres restent en mémoire vidéo (MaxPlains plaines) tant qu'elle sert.
    // Chaque image : les arbres des plaines en vue sont triés par le GPU (shaders/Vegetation.slang) en listes : arbre
    // détaillé, simplifié, imposteur selon la distance, et une liste d'ombre par cascade (modèle simplifié), chacune
    // rangée par espèce. Chaque espèce d'une liste se dessine en un appel indirect par primitive de son modèle
    // (MeshRenderer) : le CPU ne voit aucun arbre.
    // Les plaines ne sont visitées par PlanetRenderer qu'à moins de 6 bords de tuile environ : au-delà, pas d'arbre.
    // Toutes celles à portée, autour de la caméra et de son trajet, sont semées d'avance, hors du champ (Plain::ahead),
    // quand les plaines en vue le sont toutes, et gardées : un regard qui tourne trouve ses arbres prêts. Une plaine
    // semée en vue (au chargement, ou au-delà de MaxPlains) fait apparaître ses arbres un à un (FadeTime).
    // Un arbre en vue caché derrière ce que voyait l'image précédente (SetOcclusion) n'est pas dessiné ; ses ombres le
    // sont toujours.
    // Exporté pour les tests (Tests/src/PlanetGpuTests.cpp).
    class FLUX_API VegetationRenderer {
        public:
        // Doivent correspondre à shaders/PlanetTrees.slang et shaders/Vegetation.slang.
        static constexpr std::uint32_t TreeGrid = Planetology::TreeGrid;
        // Places d'une plaine : celles des arbres, puis celles du sous-bois (VegetationBiome::understory).
        static constexpr std::uint32_t TreesPerPlain = 2 * TreeGrid * TreeGrid;
        // Groupes de computeTrees par plaine semée : une place par thread, 256 threads (GroupSize de PlanetTile.slang) ;
        // la moitié sans sous-bois sur la planète.
        static constexpr std::uint32_t SowGroupsPerPlain = TreesPerPlain / 256;

        // Plaines gardées semées (32 octets par place : 256 Ko par plaine, 416 Mo en tout) : tout le disque autour de la
        // caméra, en vue ou non, jusqu'à la portée Ultra de 4,5 km avec des plaines de 230 m (planète de 600 km de
        // rayon : environ 1 300), plus le trajet en vol. Au-delà, les plus lointaines ne sont semées qu'en vue.
        static constexpr std::uint32_t MaxPlains = 1664;
        // Plaines triées par image au plus : celles en vue (jusqu'à 5 ou 6 km avec les imposteurs), autant que de
        // plaines gardées semées. À 512, vu d'en haut, la limite tombait au milieu de l'écran.
        static constexpr std::uint32_t MaxVisiblePlains = MaxPlains;
        // Semées par image au plus : chacune coûte environ autant de relief que 8 tuiles de sol.
        static constexpr std::uint32_t MaxSownPerFrame = 4;
        // Temps (s) que met une plaine semée en vue à faire apparaître tous ses arbres.
        static constexpr float FadeTime = 0.5f;
        static constexpr std::uint32_t MaxSpecies = VegetationSet::MaxSpecies;
        // Une par primitive de chaque espèce de chaque liste (13 pour une espèce à deux primitives). Un modèle de plus de
        // 32 m est coupé en blocs de ModelClusterSize (un conifère de 42 m : 5 ou 6 primitives) : à 256, les 15
        // variantes du jeu dépassaient, et la dernière liste d'ombres (cascade 60-200 m) restait vide.
        static constexpr std::uint32_t MaxCommands = 1024;
        // Listes d'arbres de l'image.
        // ForestShadow : arbres hors du champ au-delà des cascades proches dont l'ombre peut y tomber (imposteurs
        // seulement, carte des forêts au loin).
        enum List : std::uint32_t { Near, Middle, Far, Shadow, ForestShadow = Shadow + ShadowCascadeCount, ListCount };
        // Arbres au plus par liste, toutes espèces ensemble (au-delà, les suivants ne sont pas dessinés).
        // Far : tous les arbres jusqu'à la portée (32 octets chacun, deux fois par image).
        // ForestShadow : aussi les arbres en vue cachés (SetOcclusion), d'où sa taille.
        // Le GPU remplit une liste dans un ordre qui change à chaque image : les arbres en trop seraient pris au hasard
        // et clignoteraient. Far et ForestShadow sont donc éclaircies d'avance s'il le faut (NextKeep).
        static constexpr std::array<std::uint32_t, ListCount> Capacities{8192, 32768, 393216, 16384, 16384, 16384, 16384, 131072};
        // Part des arbres de Far et ForestShadow qui y entrent, d'après leur nombre deux images plus tôt : 1 tant que
        // la liste suffit, sinon de quoi la remplir à KeepMargin. Un arbre y entre si un tirage fixé par sa place est
        // sous cette part : il ne clignote pas d'une image à l'autre. La part baisse d'un coup, remonte de KeepRecovery
        // par image au plus (sinon elle oscillerait autour de la limite).
        static constexpr float KeepMargin = 0.9f;
        static constexpr float KeepRecovery = 0.01f;
        static float NextKeep(float current, float used, std::uint32_t counted, std::uint32_t capacity);

        // Planetology::GetPlainLevel.
        static std::uint32_t GetPlainLevel(const Terrain& terrain);

        // memory : Readback pour relire les arbres semés sur le CPU (tests).
        static std::expected<std::unique_ptr<VegetationRenderer>, std::string> Create(RHI::Device& device,
                                                                                       RHI::MemoryType memory = RHI::MemoryType::GpuOnly);
        ~VegetationRenderer();
        VegetationRenderer(const VegetationRenderer&) = delete;
        VegetationRenderer& operator=(const VegetationRenderer&) = delete;

        // Début d'une image, avant SetPlanet : le GPU a fini l'image précédente de même indice. `now` : heure de
        // l'image, d'où vient l'apparition des arbres (FadeTime).
        void BeginFrame(std::uint32_t frameIndex, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
        // La planète à arbres de l'image (une seule : les suivantes sont ignorées) et ses plaines en vue ou à semer
        // d'avance (PlanetRenderer::Collect). rotation : celle de la planète, relative à la caméra.
        // biomes : ceux de vegetation (VegetationLibrary). rangeScale : facteur de vegetation.range (VegetationDistance).
        void SetPlanet(Entity entity, const Terrain& terrain, const PlanetComponent& planet, const VegetationComponent& vegetation,
                       const VegetationSet& biomes, const Math::Quaternionf& rotation, std::span<const PlanetRenderer::Plain> plains,
                       float rangeScale = 1.0f);

        // Champ de la caméra, comme ViewCone (MeshRenderer.cpp).
        struct View
        {
            Math::Vector3f forward, right, up;
            float tanX, tanY;
        };
        // Les trois modèles d'une espèce (ModelCache) ; nullptr tant qu'un n'est pas chargé : les plaines sont semées,
        // l'espèce n'est pas dessinée. impostor : case de l'atlas de son imposteur (TreeImpostors), dessiné au loin à
        // la place du modèle lointain ; 0 tant qu'il n'est pas capturé.
        struct Models
        {
            const GpuModel* near = nullptr;
            const GpuModel* middle = nullptr;
            const GpuModel* far = nullptr;
            std::uint32_t impostor = 0;
            // Litière au pied (TreeSpecies::litter) : un carré à plat dont le moteur ne prend que l'image et le rayon
            // (LitterRenderer) ; nullptr : aucune.
            const GpuModel* litter = nullptr;
        };
        // Pyramide de profondeur de l'image précédente (OcclusionCulling::GetSourcePyramid, buffer non nul) où tester
        // les arbres en vue de cette image, entre BeginFrame et EndFrame ; sans appel, aucun n'est caché.
        // previousViewProjection : vue de l'image précédente, sans décalage ; cameraDelta : caméra moins celle de
        // l'image précédente (TemporalView).
        void SetOcclusion(const OcclusionCulling::SourcePyramid& pyramid, const Math::Matrix4f& previousViewProjection,
                          const Math::Vector3f& cameraDelta);
        // Fin de la préparation : plaines à semer, plaines à trier, commandes de dessin. models : de chaque espèce de
        // VegetationSet::species.
        void EndFrame(std::uint32_t frameIndex, const View& view, const std::array<ShadowCascade, ShadowCascadeCount>& cascades,
                      const ShadowReceivers& receivers, std::span<const Models> models);
        // Semis puis tri, hors d'une passe et avant les dessins ; séparés pour que le panneau Moteur mesure chacun.
        void Sow(RHI::CommandList& commands, std::uint32_t frameIndex);
        void Cull(RHI::CommandList& commands, std::uint32_t frameIndex);

        // Un appel de dessin : une primitive du modèle d'une espèce dans sa liste, sa commande dans GetCommands.
        // Imposteur (impostor non nul) : model est le modèle détaillé (sa sphère), la commande dessine les 6 indices
        // d'un carré par arbre (ImpostorIndices).
        struct Draw
        {
            const GpuModel* model;
            std::uint32_t primitive;
            std::uint32_t command;
            std::uint32_t impostor = 0;
        };
        static constexpr std::uint32_t ImpostorIndices = 6;
        std::span<const Draw> GetDraws(List list) const { return m_lists[list]; }
        // Litière d'une espèce sous ses arbres de la liste Near : sa commande dans GetCommands (les LitterIndices
        // indices d'une boîte par arbre), son matériau (table des matériaux) et son rayon (m, à la taille du modèle).
        struct LitterDraw
        {
            std::uint32_t command;
            std::uint32_t material;
            float radius;
        };
        static constexpr std::uint32_t LitterIndices = 36;
        std::span<const LitterDraw> GetLitter() const { return m_litter; }
        // Fin de la liste Near (m) : la litière s'efface avant.
        float GetLodDistance() const { return m_lodDistance; }
        const RHI::Buffer& GetCommands(std::uint32_t frameIndex) const { return *m_frames[frameIndex].commands; }
        const RHI::Buffer& GetInstances(std::uint32_t frameIndex) const { return *m_frames[frameIndex].instances; }

        struct Stats
        {
            std::array<std::uint32_t, ListCount> trees{}; // de chaque liste, deux images plus tôt
            std::uint32_t plains = 0;   // triées à la dernière image
            std::uint32_t stored = 0;   // semées, en mémoire
            std::uint32_t pending = 0;  // en vue, pas encore semées
            std::uint32_t ahead = 0;    // à semer d'avance, pas encore semées
            std::uint32_t sown = 0;     // semées à cette image (au plus MaxSownPerFrame)
            std::uint32_t hidden = 0;   // en vue mais cachés (pas dessinés), deux images plus tôt
        };
        Stats GetStats() const { return m_stats; }
        // Bande de fondu des imposteurs sur les modèles de près, avant farDistance (shaders/Vegetation.slang, même
        // part) : les arbres y sont dessinés deux fois, l'imposteur s'effaçant en approchant. Le changement de modèle
        // se voyait d'un coup ; sur 15 %, l'écart de lumière restant passait en quelques mètres (« l'arbre s'allume »).
        static constexpr float ImpostorFadeShare = 0.3f;
        // Début de la bande (m) et 1 / sa largeur, pour ImpostorFade (shaders/TreeImpostor.slang) ; 0 : pas de fondu.
        std::array<float, 2> GetImpostorFade() const {
            const float width = m_farDistance * ImpostorFadeShare;
            return width > 0.0f ? std::array{m_farDistance - width, 1.0f / width} : std::array{0.0f, 0.0f};
        }

        // Un arbre semé, tel que l'écrit computeTrees.
        struct Tree
        {
            Math::Vector3f position; // relative au point de référence de la tuile de sa plaine
            float scale;
            Math::Vector3f ground;   // normale du sol sous lui, repère de la planète (le haut se déduit de la position)
            // (espèce (VegetationSet::species) + MaxSpecies pour le sous-bois) x 8 + angle autour du haut (radians)
            float speciesAngle;
        };
        // Relit les arbres d'une plaine semée (mémoire Readback, le GPU passé) ; false si elle ne l'est pas.
        bool ReadTrees(TileKey key, std::vector<Tree>& trees) const;

        private:
        explicit VegetationRenderer(RHI::Device& device) : m_device(device) {}

        // Doit correspondre à TreeJob dans shaders/PlanetTrees.slang.
        struct TreeJob
        {
            std::array<std::uint32_t, 4> cell;
            std::array<std::uint32_t, 4> options;
            std::array<float, 4> shape;
            std::array<float, 4> climate;
        };
        // Doit correspondre à SowVegetation dans shaders/PlanetTrees.slang.
        struct SowVegetation
        {
            std::array<BiomeGpu, VegetationSet::MaxBiomes> biomes;
            std::array<std::array<std::uint32_t, 4>, VegetationSet::MaxBiomes> biomeSpecies;
            std::array<std::array<float, 4>, VegetationSet::MaxBiomes> biomeShares;
            std::array<std::array<float, 4>, MaxSpecies> species;
            std::array<std::uint32_t, 4> counts;
            std::array<std::array<std::uint32_t, 4>, VegetationSet::MaxBiomes / 4> blocks;
            std::array<std::array<std::uint32_t, 4>, VegetationSet::MaxBiomes> understorySpecies;
            std::array<std::array<float, 4>, VegetationSet::MaxBiomes> understoryShares;
            std::array<std::array<float, 4>, MaxSpecies / 4> variantShares;
        };
        // Doit correspondre à CullCell dans shaders/Vegetation.slang.
        struct CullCell
        {
            std::array<float, 4> origin;
            std::array<float, 4> appear; // x : apparition ; yzw : point de référence, repère de la planète
        };
        // Doit correspondre à CullFrame dans shaders/Vegetation.slang.
        struct CullFrame
        {
            std::array<float, 4> forward;
            std::array<float, 4> right;
            std::array<float, 4> up;
            std::array<float, 4> distances;
            std::array<std::array<float, 4>, MaxSpecies> spheres;
            std::array<float, MaxSpecies> tints;
            std::array<float, MaxSpecies> widths; // TreeSpecies::widthVariation
            std::array<float, MaxSpecies> leans;  // TreeSpecies::lean, en radians
            std::array<float, 4> rotation;
            std::array<Math::Matrix4f, ShadowCascadeCount> cascades;
            std::array<std::array<float, 4>, ShadowCascadeCount> cascadeLimits;
            std::array<std::array<float, 4>, 4> receiverSides;
            std::array<float, 4> toSun;
            std::array<std::uint32_t, 8> firstInstances;
            std::array<std::uint32_t, 8> capacities;
            std::array<std::uint32_t, MaxCommands> commandLists; // liste x MaxSpecies + espèce
            std::array<std::uint32_t, 4> counts;
            std::array<float, 4> forest; // x, y : tranche des ombres des forêts au loin (m) ; z : fin du sous-bois (m)
            Math::Matrix4f previousViewProjection;
            std::array<float, 4> cameraDelta;
            std::array<std::uint32_t, 4> pyramidSize; // w : 1 si testés
            std::array<std::uint32_t, 16> pyramidOffsets;
            std::array<float, 4> keep; // x : part gardée de Far ; y : de ForestShadow (NextKeep)
        };
        struct Frame
        {
            std::unique_ptr<RHI::Buffer> inputs;    // TileGpuInputs des plaines à semer
            std::unique_ptr<RHI::Buffer> jobs;      // TreeJob
            std::unique_ptr<RHI::Buffer> vegetation; // SowVegetation
            std::unique_ptr<RHI::Buffer> cullFrame; // CullFrame
            std::unique_ptr<RHI::Buffer> cells;     // CullCell
            std::unique_ptr<RHI::Buffer> commands;  // commandes, puis les compteurs (CounterOffset dans le .cpp)
            std::unique_ptr<RHI::Buffer> staged;    // arbres retenus, dans l'ordre du tri
            std::unique_ptr<RHI::Buffer> instances; // les mêmes rangés par espèce (vertexTree)
            std::unique_ptr<RHI::Buffer> stats;     // Readback : arbres de chaque liste, puis cachés
            std::unique_ptr<RHI::BindGroup> sowGroup;
            std::unique_ptr<RHI::BindGroup> cullGroup;
            std::uint32_t sown = 0;    // plaines à semer
            std::uint32_t culled = 0;  // plaines à trier
            bool counted = false;      // stats écrit par cette image
            std::array<float, 2> keep{1.0f, 1.0f}; // parts de Far et ForestShadow écrites pour cette image
            const RHI::Buffer* boundPyramid = nullptr; // relié à cullGroup
        };
        // Une plaine semée : sa case, la dernière image où elle a servi, l'heure de son semis.
        struct StoredPlain
        {
            std::uint32_t slot;
            std::uint64_t lastUsed;
            std::chrono::steady_clock::time_point sown;
            // Point de référence de la plaine, repère de la planète (centre à l'origine) : le haut de chaque arbre, radial,
            // en vient (computeCull), la place du semis gardant la normale du sol.
            std::array<float, 3> local;
        };
        struct FreeSlot
        {
            std::uint32_t slot;
            std::uint64_t frame; // libérée à cette image : réutilisable quand le GPU ne la lit plus
        };

        std::uint32_t TakeSlot();
        // Sème `plain` si une place du semis de l'image et une case restent ; sinon m_stored.end().
        std::unordered_map<std::uint64_t, StoredPlain>::iterator Sow(const PlanetRenderer::Plain& plain, Frame& frame);
        void Forget();

        RHI::Device& m_device;
        std::unique_ptr<RHI::BindGroupLayout> m_sowLayout;
        std::unique_ptr<RHI::BindGroupLayout> m_cullLayout;
        std::unique_ptr<RHI::Pipeline> m_sow;
        std::unique_ptr<RHI::Pipeline> m_clearCounts; // compteurs des plaines à semer à zéro
        std::unique_ptr<RHI::Pipeline> m_cull;
        std::unique_ptr<RHI::Pipeline> m_finalize;
        std::unique_ptr<RHI::Pipeline> m_scatter;
        std::unique_ptr<RHI::Buffer> m_trees;      // TreesPerPlain places par case, 2 float4 chacune
        std::unique_ptr<RHI::Buffer> m_treeCounts; // un par case
        std::array<Frame, RHI::FramesInFlight> m_frames;

        // Planète de l'image et ce dont dépend son semis : s'il change, tout est à resemer.
        Entity m_entity = NullEntity;     // de l'image (NullEntity : aucune)
        Entity m_sownPlanet = NullEntity; // celle des plaines semées en mémoire
        const Terrain* m_terrain = nullptr;
        TreeJob m_job{};
        SowVegetation m_sowVegetation{};
        std::array<float, MaxSpecies> m_tints{}; // TreeSpecies::tint de chaque espèce
        std::array<float, MaxSpecies> m_widths{}, m_leans{}; // VegetationSet::Species::widthVariation et lean
        std::uint32_t m_plants = 0;              // TreeSpecies::plant : bit de chaque espèce
        std::array<float, 11> m_signature{};
        Math::Quaternionf m_rotation;
        float m_lodDistance = 0.0f, m_farDistance = 0.0f, m_range = 0.0f;
        float m_understoryRange = 0.0f;
        bool m_understory = false; // un biome de la planète a du sous-bois : ses groupes du semis tournent
        std::vector<PlanetRenderer::Plain> m_visible;
        std::vector<PlanetRenderer::Plain> m_ahead;
        std::chrono::steady_clock::time_point m_now;
        // SetOcclusion de l'image (pyramid.buffer nul : aucune).
        OcclusionCulling::SourcePyramid m_pyramid;
        Math::Matrix4f m_previousViewProjection;
        Math::Vector3f m_cameraDelta;

        std::unordered_map<std::uint64_t, StoredPlain> m_stored; // par TileKey::Pack
        std::vector<FreeSlot> m_freeSlots;
        std::uint32_t m_slotCount = 0;
        std::uint64_t m_frame = 0;
        std::array<std::vector<Draw>, ListCount> m_lists;
        std::vector<LitterDraw> m_litter;
        std::vector<RHI::DrawIndexedCommand> m_commands;
        bool m_commandsFull = false; // MaxCommands atteint une fois (prévenu dans le journal)
        std::array<float, 2> m_keep{1.0f, 1.0f}; // parts de Far et ForestShadow (NextKeep)
        std::vector<CullCell> m_cells;
        std::vector<TreeJob> m_jobs;
        TileGpuInputs m_inputs; // 15 Ko : pas sur la pile
        Stats m_stats;
    };
}
