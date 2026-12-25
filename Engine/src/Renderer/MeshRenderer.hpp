#pragma once

#include "Flux/Animation/Animation.hpp"
#include "Flux/Graphics/ShadowCascades.hpp"
#include "Flux/Planetology/VegetationDistance.hpp"
#include "Flux/Renderer/ModelDetail.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Planetology/GroundTextures.hpp"
#include "Planetology/OceanWavesGpu.hpp"
#include "Renderer/ModelCache.hpp"
#include "Renderer/MorphTargets.hpp"
#include "Renderer/OcclusionCulling.hpp"
#include "Renderer/RayGround.hpp"
#include "Renderer/RayTracingScene.hpp"
#include "Renderer/ReflectionProbes.hpp"
#include "Planetology/PlanetRenderer.hpp"
#include "Planetology/ErosionTestRenderer.hpp"
#include "Planetology/RiverRenderer.hpp"
#include "Planetology/VegetationRenderer.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/SkyRenderer.hpp"
#include "Renderer/TemporalView.hpp"
#include "Renderer/DecalRenderer.hpp"
#include "Renderer/ThrusterRenderer.hpp"
#include "Renderer/TreeImpostors.hpp"

#include <array>
#include <chrono>
#include <expected>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace Flux {
    struct Camera;
    class ViewCone;
    class JobSystem;
    class AnimationLibrary;
    class WorldScreenRenderer;

    // Maillages de la scène (cubes et modèles glTF, animés ou non) : préparés sur le CPU pour chaque image
    // (matrices relatives à la caméra, poses des squelettes, cascades d'ombres), dessinés d'abord vus du soleil dans
    // la carte d'ombres (opaques seulement), puis dans la passe principale : les opaques d'abord, puis (après le fond
    // du ciel) les transparents (matériaux BLEND, ou teinte d'opacité < 1) de l'arrière vers l'avant. Éclairés par le
    // soleil et la texture cube du ciel (SkyRenderer).
    // Les tuiles des planètes (sol, eau, ombres) sont dessinées à part, par appels indirects : un par page de tuiles
    // (PlanetTileCompute) et par passe, plutôt qu'un appel par tuile.
    class MeshRenderer {
        public:
        // `motionFormat` : seconde cible de la passe de la scène, où les opaques écrivent leur mouvement propre
        // (PostRenderer::GetMotionTarget). `environment` préfiltre aussi les sondes de reflets ; il doit vivre plus longtemps.
        // `models` : le cache des modèles, partagé par les vues de rendu (Renderer) ; il doit vivre plus longtemps.
        static std::expected<std::unique_ptr<MeshRenderer>, std::string> Create(RHI::Device& device, EnvironmentRenderer& environment,
                                                                                 ModelCache& models, RHI::Format colorFormat,
                                                                                 RHI::Format motionFormat, RHI::Format depthFormat);

        ModelCache& GetModels() { return *m_models; }

        // Une matrice par maillage, calculée relativement à la caméra, les os des modèles animés et les cascades
        // d'ombres envoyés au GPU. `hidden` et ses descendants ne sont pas dessinés mais gardent leur ombre. Après
        // Device::BeginFrame : les ressources de l'image frameIndex sont libres.
        // Tuiles de planète de l'image préparée : dessinées, dont recouvertes d'eau, et gardées en mémoire.
        struct PlanetTileStats
        {
            std::uint32_t drawn = 0;
            std::uint32_t ocean = 0;
            std::uint32_t stored = 0;
            std::uint32_t pending = 0;  // demandées, pas encore prêtes
            std::uint32_t computed = 0; // confiées au GPU à cette image
            bool groundLoading = false; // textures du sol en cours de lecture
            std::uint32_t meshThreads = 0; // threads par groupe des mesh shaders du sol (0 : par les sommets)
            // Dessinés dans chaque carte du relief à cette image (0 : gardée).
            std::array<std::uint32_t, TerrainShadowCascadeCount> terrainShadowTiles{};
            std::array<std::uint32_t, TerrainShadowCascadeCount> terrainShadowTriangles{};
            // Dessinés dans chaque cascade proche à cette image (0 : gardée).
            std::array<std::uint32_t, ShadowCascadeCount> shadowTiles{};
            std::array<std::uint32_t, ShadowCascadeCount> shadowTriangles{};
        };
        PlanetTileStats GetPlanetTileStats() const;
        Planetology::VegetationRenderer::Stats GetVegetationStats() const { return m_vegetation->GetStats(); }
        // Arbres de l'image (litière : LitterRenderer).
        const Planetology::VegetationRenderer& GetVegetation() const { return *m_vegetation; }
        // Réacteurs de l'image préparée (ThrusterRenderer), leur lumière déjà comptée parmi celles de la scène.
        std::span<const ThrusterDraw> GetThrusters() const { return m_thrusters; }
        // Décalcomanies de l'image préparée (DecalRenderer), celles de l'entité cachée (Prepare) comprises.
        std::span<const DecalDraw> GetDecals() const { return m_decals; }
        // Voir Renderer::SetThrusterPreview.
        void SetThrusterPreview(bool preview) { m_thrusterPreview = preview; }
        bool IsThrusterPreview() const { return m_thrusterPreview; }
        // Voir Renderer::SetAnimations.
        void SetAnimations(const AnimationLibrary* animations) { m_animations = animations; }
        const AnimationLibrary* GetAnimations() const { return m_animations; }

        // Fils qui calculent les entités pendant Prepare (positions, champ, matrices) ; nul : tout sur le fil appelant.
        void SetJobSystem(JobSystem* jobs) { m_jobs = jobs; }
        // Fils pour les pics de travail (données des tuiles de planète), même quand SetJobSystem n'en donne pas : la
        // V-Sync cache le travail régulier d'un fil, pas une image qui prépare 64 tuiles d'un coup.
        void SetBurstJobSystem(JobSystem* jobs) { m_burstJobs = jobs; }
        void Prepare(const Scene& scene, const Camera& camera, float aspect, Entity hidden, const SkyLighting& sky,
                     const TemporalView& temporal, const std::filesystem::path& assetsDirectory, std::uint32_t frameIndex);
        // Calculs sur le GPU préparés par Prepare, avant toute passe et dans cet ordre : tuiles des planètes, arbres
        // semés, arbres triés, entités cachées écartées. Une étape chacun pour le panneau Moteur.
        void ComputeTiles(RHI::CommandList& commands, std::uint32_t frameIndex);
        void SowTrees(RHI::CommandList& commands, std::uint32_t frameIndex);
        void CullTrees(RHI::CommandList& commands, std::uint32_t frameIndex);
        void CullHidden(RHI::CommandList& commands, std::uint32_t frameIndex);
        // Formes des modèles animés dont les poids ont changé (MorphTargets), avant les dessins.
        void MorphModels(RHI::CommandList& commands, std::uint32_t frameIndex);
        // Vagues de la mer la plus proche de la caméra (OceanWavesGpu), avant la passe principale ; rien à faire à cette
        // image si HasOceanWaves est faux : aucun océan dans la scène, ou aucune eau de cette mer dans le champ assez
        // près pour que les shaders lisent les vagues (caméra trop haute, regard loin de la mer).
        bool HasOceanWaves() const { return m_wavePlanetIndex >= 0 && m_wavesSeen; }
        // SimulateOcean a encore à faire : vagues à calculer, ou textures à rendre lisibles une première fois.
        bool NeedsOceanStep() const { return HasOceanWaves() || !m_waves->IsReady(); }
        void SimulateOcean(RHI::CommandList& commands);
        // Après la passe principale (sa profondeur lisible), de taille `size` : de quoi écarter à l'image suivante ce
        // qui sera caché (OcclusionCulling).
        void BuildDepthPyramid(RHI::CommandList& commands, std::uint32_t frameIndex, const RHI::Texture& depth, RHI::Extent size);
        // Entités cachées écartées par le GPU (activé par défaut) ; sans, toutes celles du champ sont dessinées.
        void SetOcclusionCulling(bool enabled) { m_occlusion->SetEnabled(enabled); }
        bool IsOcclusionCullingEnabled() const { return m_occlusion->IsEnabled(); }
        OcclusionCulling::Stats GetOcclusionStats() const { return m_occlusion->GetStats(); }
        // Paquets des modèles fixes envoyés aux mesh shaders, et dont dessinés (les autres écartés par le GPU), deux
        // images plus tôt ; meshShaders à false : modèles dessinés par les sommets (GPU sans mesh shaders).
        struct MeshletStats
        {
            std::uint32_t sent = 0;
            std::uint32_t drawn = 0;
            bool meshShaders = false;
        };
        MeshletStats GetMeshletStats() const { return m_meshletStats; }
        // Mesure : le sol des planètes sans le calcul de ses pixels (voir fragmentPlanetGeometry).
        void SetGroundGeometryOnly(bool enabled) { m_groundGeometryOnly = enabled; }
        bool IsGroundGeometryOnly() const { return m_groundGeometryOnly; }
        // Sol des cascades proches dessiné avec un sommet sur 2 à 16 quand ses triangles sont plus fins que la carte
        // (par défaut) ; sinon en pleine finesse, pour comparer.
        void SetLightShadowGround(bool enabled) { m_lightShadowGround = enabled; }
        bool IsLightShadowGround() const { return m_lightShadowGround; }
        void SetShowShadowCascades(bool enabled) { m_showShadowCascades = enabled; }
        bool IsShowingShadowCascades() const { return m_showShadowCascades; }
        // Ombres des modèles fixes en rayons (avec ray tracing, par défaut) ; sinon dans les cascades, pour comparer.
        void SetRayTracedShadows(bool enabled) { m_rayTracedShadows = enabled; }
        bool IsRayTracingShadows() const { return m_rayTracing && m_rayTracedShadows; }
        // Reflets des surfaces lisses en rayons (avec ray tracing, par défaut) ; sinon la sonde de reflets ou le ciel.
        void SetRayTracedReflections(bool enabled) { m_rayTracedReflections = enabled; }
        bool IsRayTracingReflections() const { return m_rayTracing && m_rayTracedReflections; }
        // Troisième cible de la passe de la scène avec le ray tracing : la lumière directe du soleil des pixels opaques
        // (shaders/MeshRays.slang), que RayShadowRenderer ombre en rayons.
        static constexpr RHI::Format SunFormat = RHI::Format::RGBA16Float;
        // À cette image, les modèles fixes opaques sont dans la structure haute et plus dans les cascades : leur ombre
        // est à ajouter par RayShadowRenderer après la passe de la scène.
        bool AreRayShadowsActive() const { return m_rayShadowsActive; }
        // Reflets en rayons à cette image (structure haute construite et voulus) : FrameData::shadowOptions.w.
        bool AreRayReflectionsActive() const { return m_rayReflectionsActive; }
        const RHI::AccelerationStructure* GetSceneStructure(std::uint32_t frameIndex) const {
            return m_rayTracing ? m_rayTracing->GetTopLevel(frameIndex) : nullptr;
        }
        // La caméra de la dernière image préparée, vue par RayShadowRenderer (voir RayShadowParams dans RayShadows.slang).
        struct RayShadowView
        {
            std::array<float, 4> right;   // à l'échelle du champ ; w : décalage d'un sous-pixel
            std::array<float, 4> up;
            std::array<float, 4> forward; // w : plan proche
            std::array<float, 4> toSun;   // w : tangente du rayon apparent du soleil
            std::uint32_t noiseFrame = 0;
            // Écart toléré à l'écran des niveaux de détail (pixels, ModelDetail) : le ray tracing ne connaît que le
            // modèle complet, une surface simplifiée peut passer jusqu'à cet écart sous lui.
            float lodPixels = 1.0f;
        };
        const RayShadowView& GetRayShadowView() const { return m_rayShadowView; }
        void SetGroundDetail(GroundDetail detail) { m_planets->SetGroundDetail(detail); }
        GroundDetail GetGroundDetail() const { return m_planets->GetGroundDetail(); }
        void SetVegetationDistance(VegetationDistance distance) { m_vegetationDistance = distance; }
        VegetationDistance GetVegetationDistance() const { return m_vegetationDistance; }
        void SetModelDetail(ModelDetail detail) { m_modelDetail = detail; }
        ModelDetail GetModelDetail() const { return m_modelDetail; }
        // Hauteur de l'image affichée (pixels, après FSR), pour l'écart à l'écran des niveaux de détail ; avant Prepare.
        void SetViewHeight(float pixels) { m_viewHeight = pixels; }
        // Écrans de la scène (WorldScreenComponent), dessinés comme des modèles ; nul : pas dessinés. Doit vivre
        // jusqu'au dernier Prepare.
        void SetWorldScreens(WorldScreenRenderer* screens) { m_worldScreens = screens; }
        // Passe de la carte d'ombres, hors de la passe principale et avant elle ; à chaque image, GetShadowMap déjà
        // cible (le graphe de rendu la rend ensuite lisible pour la scène). Une étape par cascade, chacune
        // enregistrable dans sa liste : elle pose son viewport et ses liaisons.
        RHI::RenderPassDesc GetShadowPassDesc() const;
        // Temps CPU du dernier Prepare, par partie (millisecondes), pour le panneau Moteur.
        struct PrepareTimes
        {
            double entities = 0.0; // positions, champ, matrices, lumières (sans les planètes)
            double ground = 0.0;   // planètes : parcours des tuiles, tuiles demandées
            double groundVisit = 0.0; // dont parcours des tuiles (et des plaines d'arbres)
            double groundTiles = 0.0; // dont données des tuiles demandées (érosion, rivières, lacs)
            double trees = 0.0;    // plaines d'arbres
            double uploads = 0.0;  // envois au GPU, lots, tri des transparents
        };
        const PrepareTimes& GetPrepareTimes() const { return m_prepareTimes; }
        bool IsCascadeDrawn(std::uint32_t cascade) const { return m_drawCascade[cascade]; }
        void DrawShadowCascade(RHI::CommandList& commands, std::uint32_t frameIndex, std::uint32_t cascade) const;
        const RHI::Texture& GetShadowMap() const { return *m_shadowMap; }
        // Ombres du relief au loin : leur carte n'est redessinée que de temps en temps (ChooseTerrainCascades). Rien à
        // faire à cette image si TerrainShadowsPending est faux.
        bool TerrainShadowsPending() const;
        void DrawTerrainShadows(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        // Ray tracing (RHI::Device::HasRayTracing) : la scène des rayons préparée par Prepare (RayTracingScene), à
        // construire avant les passes qui y lancent des rayons. Nuls sans ray tracing.
        bool HasRayTracing() const { return m_rayTracing != nullptr; }
        void BuildRayTracingModels(RHI::CommandList& commands, std::uint32_t frameIndex);
        void BuildRayTracingScene(RHI::CommandList& commands, std::uint32_t frameIndex);
        RayTracingScene::Stats GetRayTracingStats() const { return m_rayTracing ? m_rayTracing->GetStats() : RayTracingScene::Stats{}; }
        const RHI::Texture& GetTerrainShadowMap() const { return *m_terrainShadowMap; }
        // Ombres des forêts au loin : les arbres seuls (imposteurs vus du soleil), de la fin des cascades proches à leur
        // portée, refaites à chaque image où il y a des arbres (ForestShadowsPending).
        bool ForestShadowsPending() const { return m_forestShadows; }
        void DrawForestShadows(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        const RHI::Texture& GetForestShadowMap() const { return *m_forestShadowMap; }
        // Dans la passe « G-buffer » (leur surface, éclairée ensuite par LightingRenderer), dans cet ordre : modèles
        // opaques, arbres (DrawVegetation), herbe, sol (DrawGround) ; le sol en dernier, ce que les autres en cachent (un
        // vaisseau posé dessus) ne lit pas ses matières. Puis la passe principale : fond du ciel, puis l'eau (DrawOcean),
        // avant les autres transparents : vue d'au-dessus de la mer, tout transparent devant elle est plus près (une
        // verrière). Séparés pour que le Renderer mesure chacun au GPU.
        void DrawOpaque(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        // Capture d'un imposteur d'arbre (TreeImpostors), hors d'une passe, avant la passe principale ; rien à faire à
        // cette image si ImpostorPending est faux.
        bool ImpostorPending(std::uint32_t frameIndex) const { return m_impostors->GetCapture(frameIndex).has_value(); }
        void BakeImpostor(RHI::CommandList& commands, std::uint32_t frameIndex);
        // Capture d'une sonde de reflets (ReflectionProbes), hors d'une passe, après les ombres et l'environnement et
        // avant la passe principale ; rien à faire à cette image si ProbeCapturePending est faux. Les objets seulement
        // (opaques), sur le ciel tel que les surfaces le reflètent.
        bool ProbeCapturePending() const { return m_probes->GetCapture().has_value() && !m_modelPasses[ProbeModelPass].empty(); }
        void CaptureProbe(RHI::CommandList& commands, std::uint32_t frameIndex);
        // Arbres des planètes (VegetationRenderer), après les objets et avant le sol qu'ils cachent en partie.
        void DrawVegetation(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        // Herbe des planètes (shaders/Grass.slang), avant le sol : il n'éclaire pas ce qu'elle cache.
        void DrawGrass(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        // Tuiles où pousse l'herbe à cette image (panneau Moteur) ; chemin des mesh shaders ou des sommets.
        std::uint32_t GetGrassTileCount() const;
        bool IsGrassMeshPath() const { return m_grassMesh != nullptr; }
        void DrawGround(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        void DrawOcean(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        // Une planète de l'image a des nuages (dessinés par Planetology::CloudRenderer).
        // Sous la mer, les nuages ne se voient pas : la surface, qui n'écrit pas la profondeur, ne les cacherait pas.
        bool HasClouds() const { return m_hasClouds && !m_underwater; }
        // Caméra sous la mer : ce que le fond du ciel en reprend (SkyRenderer::SetUnderwater), FrameData::waterUp et suivants.
        const std::array<std::array<float, 4>, 3>& GetUnderwater() const { return m_underwaterFrame; }
        // Hauteur de la caméra au-dessus du haut de la couche de nuages la plus proche (m), négative dedans ou dessous ;
        // très grande sans nuages (Planetology::CloudRenderer::SetCameraHeight).
        float GetCloudHeight() const { return m_cloudHeight; }
        // Groupes 0 à 2 des shaders de Mesh.slang (sol neutre, image, tables des modèles), pour les passes d'ailleurs
        // qui en incluent les données (nuages : shaders/Clouds.slang ; éclairage : Lighting.slang). BindScene les lie, après le pipeline.
        std::array<const RHI::BindGroupLayout*, 3> GetSceneLayouts() const;
        void BindScene(RHI::CommandList& commands, std::uint32_t frameIndex) const;
        void DrawTransparent(RHI::CommandList& commands, std::uint32_t frameIndex) const;

        private:
        void PrepareWaves();
        void PrepareUnderwater(float ambient);
        // Une entité à dessiner : son modèle et ses matrices, calculées pour l'image.
        struct MeshDraw
        {
            const GpuModel* model;
            Math::LinearColor tint;
            Math::LinearColor emissive; // cube qui émet (MeshRendererComponent::emission), ajouté à celui du matériau
            float metallic = 1.0f;  // multiplie celui du matériau (cube : celui de son MeshRendererComponent)
            float roughness = 1.0f; // idem
            bool materialOverride = false; // metallic et roughness à la place de ceux du matériau (ModelComponent)
            Math::Vector3f center; // de sa boîte, relatif à la caméra
            float radius = 0.0f;   // sphère englobant sa boîte : cascades, champ, ordre
            float distance = 0.0f; // du centre à la caméra : ordre des transparents
            bool visible = true;   // false : ombre seulement (personnage vu de l'intérieur)
            bool inView = true;    // sa sphère touche le champ de la caméra ; sinon ombre seulement
            bool uniformScale = false; // échelle uniforme et positive : le cône des normales des paquets reste juste
            std::uint32_t firstCluster = 0; // dans m_clusters, si son modèle est découpé en blocs (GpuModel::clusters)
            bool traced = false; // dans la structure haute du ray tracing de l'image
            std::uint32_t lod = 0; // niveau de détail dessiné (GpuModel::GetPrimitives)
            bool automaticLod = true;
            float scale = 1.0f;    // la plus grande échelle de l'entité : écart des niveaux en mètres du monde
            // Fondu entre deux niveaux (DrawData::surface.z) : > 0 le niveau qui arrive, < 0 celui qui part (une
            // seconde entrée de m_draws, sans ombre ni transparents ni ray tracing) ; 0 aucun.
            float fade = 0.0f;
            bool clothed = false; // EntityDraw::clothed
        };
        // Un bloc d'un grand modèle dessiné (GpuModel::clusters), relatif à la caméra.
        struct ClusterDraw
        {
            Math::Vector3f center;
            float radius;
            bool inView;
        };

        // Une tuile de planète à dessiner (toutes sont dans le champ de la caméra : PlanetRenderer::Collect).
        struct TileDraw
        {
            std::uint32_t tile;    // case dans les pages de sommets
            std::uint32_t data;    // dans m_tileData
            Math::Vector3f center; // de sa sphère englobante, relatif à la caméra
            float radius;
            float edge;            // côté de la tuile (PlanetRenderer::Tile::edge)
            float distance;        // au bord de sa sphère : ordre de près à loin
            bool ocean;            // l'eau la recouvre en partie, et touche le champ de la caméra
            std::uint32_t firstIndex; // toute la tuile ou un quart (PlanetRenderer::Tile)
            std::uint32_t indexCount;
            bool shadowOnly;          // hors du champ, seulement pour son ombre (PlanetRenderer::Tile::shadowOnly)
            bool grass = false;       // de l'herbe y pousse (proche ; entière, ou un quart avec les mesh shaders)
        };
        // Appel indirect : `count` commandes de m_tileCommands à partir de `first`, toutes de la même page.
        struct TileBatch
        {
            std::uint32_t page;
            std::uint32_t first;
            std::uint32_t count;
        };
        // Passes des tuiles : le sol, l'eau, une par cascade d'ombres, puis une par cascade du relief au loin.
        static constexpr std::size_t GroundPass = 0;
        static constexpr std::size_t OceanPass = 1;
        static constexpr std::size_t FirstTerrainShadowPass = 2 + ShadowCascadeCount;
        static constexpr std::size_t TilePassCount = FirstTerrainShadowPass + TerrainShadowCascadeCount;

        // Doit correspondre à DrawData dans shaders/Mesh.slang : matrices d'une entité, relatives à la caméra.
        struct DrawData
        {
            Math::Matrix4f world;
            // Matrice des normales par colonnes ; normal[1][3] : premier os dans le buffer des os (bits d'un entier)
            std::array<std::array<float, 4>, 3> normal;
            std::array<float, 4> rim; // lumière de contour : couleur x intensité ; finesse (0 : aucune)
            std::array<float, 4> ground; // tuile de planète : xyz, son centre modulo GroundPeriod (textures du sol) ; w, son altitude (m)
            // world à l'image précédente, relative à sa caméra (mouvement propre pour l'anticrénelage temporel) ; nulle
            // pour les tuiles de planète, immobiles.
            Math::Matrix4f previousWorld;
            // De l'entité, combinés dans le shader à ceux du matériau (DrawParams) : un même appel dessine des entités
            // de teintes différentes.
            std::array<float, 4> tint;     // multiplie la couleur du matériau
            std::array<float, 4> emissive; // ajouté à celui du matériau ; w : 1 si surface remplace métal et rugosité
            // x : métal, y : rugosité (multiplient ceux du matériau, ou les remplacent) ; z : fondu entre deux niveaux
            // de détail ; w : 1 si la caméra est dans la boîte du modèle (InsideAmount).
            std::array<float, 4> surface;
        };
        // Une entité qui a un modèle, pendant Prepare : ce qu'en a lu le fil appelant, puis ce qu'en calcule un fil de
        // travail (ComputeEntity).
        struct EntityDraw
        {
            const RelativeTransform* transform = nullptr;
            const GpuModel* model = nullptr;
            const GpuModel* farModel = nullptr;
            float farDistance = 0.0f;
            bool automaticLod = true;  // ModelComponent::automaticLod
            float lodBias = 1.0f;      // ModelComponent::lodBias
            std::int32_t forcedLod = -1; // ModelComponent::forcedLod
            Math::LinearColor tint;
            Math::LinearColor emissive{0.0f, 0.0f, 0.0f};
            float metallic = 1.0f;
            float roughness = 1.0f;
            bool materialOverride = false;
            bool worldScreen = false; // WorldScreenComponent : dit au WorldScreenRenderer s'il est dans le champ
            // Vêtement (ModelComponent::followParent) : le modèle animé du parent, dont il prend la pose.
            const GpuModel* poseModel = nullptr;
            Entity poseEntity = NullEntity;
            std::uint32_t firstJoint = 0; // modèle animé : ses os dans m_jointMatrices
            bool clothed = false; // corps dont des zones sont cachées sous un vêtement : pipeline à seuil (discard)
            // Formes (ModelComponent::morphs) : poids de l'entité et ceux de son parent suivi ; sa case dans m_morphs.
            std::string_view morphs;
            std::string_view poseMorphs;
            static constexpr std::uint32_t NoMorph = 0xFFFFFFFFu;
            std::uint32_t morphSlot = NoMorph;
            // Calculé :
            bool kept = false; // en vue ou dans une ombre
            bool inView = false;
            bool visible = true;
            bool uniformScale = false;
            Math::Vector3f center;
            float radius = 0.0f;
            float scale = 1.0f;
            std::uint32_t lod = 0;
            std::uint32_t fadeFrom = 0; // niveau qui part, si fade > 0
            float fade = 0.0f;          // avancée du fondu vers lod, dans ]0, 1[ ; 0 : aucun
            DrawData data;
        };
        // Niveau de détail d'une entité, d'une image à l'autre (par indice d'entité, comme m_previousWorld).
        struct LodState
        {
            const GpuModel* model = nullptr; // un autre modèle (version lointaine, rechargé) : on repart sans fondu
            std::uint32_t frame = 0;         // dernière image où elle a été préparée
            std::uint32_t level = 0;
            std::uint32_t previous = 0;
            double fadeStart = -1.0e9; // secondes (m_lodSeconds)
        };
        // Durée du fondu entre deux niveaux.
        static constexpr double LodFadeSeconds = 0.3;
        // Vers un niveau plus léger seulement sous cette part de l'écart toléré : pas d'aller-retour à la limite.
        static constexpr float LodHysteresis = 0.75f;
        // Objets hors du champ gardés dans la structure du ray tracing pour les reflets, jusqu'à cette distance (m).
        static constexpr float RayReflectionRange = 500.0f;
        // Tuiles du sol dans les rayons des reflets (RayGround) jusqu'à cette distance (bord de leur sphère, m) : le
        // relief d'en face dans une coque ou une vitre. Plus loin, le rayon manqué prend le ciel.
        static constexpr float RayGroundRange = 2000.0f;
        // Bit de l'indice d'une instance du sol dans les rayons (le reste : ses données dans l'image), comme dans
        // Lighting.slang.
        static constexpr std::uint32_t RayGroundFlag = 0x800000u;
        // Au-delà de cet écart (en multiples de l'écart toléré), le niveau trop grossier est remplacé sans fondu.
        static constexpr float LodSnapPixels = 3.0f;
        // Période (m) des coordonnées des textures du sol : multiple de leurs tailles (GroundScale dans Mesh.slang).
        static constexpr double GroundPeriod = 1024.0;

        // Doit correspondre à LightData dans shaders/Mesh.slang : une lumière de la scène.
        struct LightData
        {
            std::array<float, 4> positionRange; // relative à la caméra ; portée
            std::array<float, 4> color;         // couleur x intensité ; 1 spot, 0 ponctuelle
            std::array<float, 4> direction;     // axe du spot ; cosinus du demi-angle
            std::array<float, 4> spot;          // 1 / (cosinus du début du fondu - cosinus du demi-angle)
        };

        // Lumière retenue pour l'image, et sa distance à la caméra (les plus proches d'abord s'il y en a trop).
        struct PreparedLight
        {
            LightData data;
            float distance;
        };

        // Volume intérieur retenu pour l'image (InteriorComponent), relatif à la caméra.
        struct PreparedInterior
        {
            RelativeTransform transform;
            const InteriorComponent* interior;
            float distance; // de la caméra à la boîte : les plus proches d'abord s'il y en a trop
        };

        // Doit correspondre à instances dans shaders/Mesh.slang : une entité d'un lot et le matériau de la primitive.
        struct Instance
        {
            std::uint32_t draw;     // dans m_draws (et ses DrawData)
            std::uint32_t material; // GpuMaterial::index
        };
        // Un appel indirect : `count` commandes de m_modelCommands à partir de `first`, une par primitive de modèle
        // (chacune pour toutes ses entités, rangées dans m_instances, que le shader lit à la place de l'indice
        // d'instance). Tout ce qui partage pipeline et page de géométrie part dans le même appel, quels que soient le
        // modèle et le matériau.
        struct ModelBatch
        {
            const RHI::Pipeline* pipeline;
            std::uint32_t page; // ModelCache::GetPage
            std::uint32_t first;
            std::uint32_t count;
        };
        // Une entité à ranger : même pipeline, même modèle et même primitive = même commande ; même pipeline et même
        // page = même appel.
        struct BatchEntry
        {
            const RHI::Pipeline* pipeline;
            const GpuModel* model;
            const ModelPrimitive* primitive;
            std::uint32_t draw;
            float distance; // au bord de sa sphère
            // Passe principale : sphère testée contre les objets qui la cachent (OcclusionCulling::Item::sphere).
            std::array<float, 4> sphere{};
        };
        // Les entités d'une commande, dans m_batchEntries.
        struct BatchGroup
        {
            std::uint32_t first;
            std::uint32_t count;
            float distance; // du plus proche
        };
        // Les commandes d'un appel, dans m_batchGroups (après leur tri par pipeline et page).
        struct BatchBucket
        {
            std::uint32_t first;
            std::uint32_t count;
            float distance; // du plus proche
        };
        // Passes des modèles : opaques, transparents, une par cascade d'ombres, puis la capture d'une sonde de reflets.
        static constexpr std::size_t OpaqueModelPass = 0;
        static constexpr std::size_t TransparentModelPass = 1;
        static constexpr std::size_t ProbeModelPass = 2 + ShadowCascadeCount;
        static constexpr std::size_t ModelPassCount = 3 + ShadowCascadeCount;

        // Doit correspondre à MeshTask dans shaders/ModelMesh.slang : une tâche des mesh shaders, jusqu'à
        // MeshTaskMeshlets paquets d'une primitive d'une entité.
        static constexpr std::uint32_t MeshTaskMeshlets = 32;
        struct MeshTask
        {
            std::uint32_t draw;
            std::uint32_t material;      // GpuMaterial::index
            std::uint32_t firstMeshlet;  // dans les paquets de la page
            std::uint32_t countAndFlags; // bits 0-7 : paquets ; bit 8 : test des faces de dos permis
        };
        // Une primitive opaque d'un modèle fixe d'une entité, dessinée en mesh shaders.
        struct MeshEntry
        {
            const RHI::Pipeline* pipeline;
            std::uint32_t page;
            float distance; // au bord de sa sphère (ou de celle de son bloc)
            std::uint32_t draw;
            std::uint32_t material;
            std::uint32_t firstMeshlet;
            std::uint32_t meshletCount;
            bool backFaces; // MeshDraw::uniformScale
        };
        // Un appel DrawMeshTasks : `count` tâches de m_meshTasks à partir de `first`, même pipeline et même page.
        struct MeshBatch
        {
            const RHI::Pipeline* pipeline;
            std::uint32_t page;
            std::uint32_t first;
            std::uint32_t count;
        };
        // Modèles fixes opaques en mesh shaders (shaders/ModelMesh.slang), quand le GPU les a : nuls sinon.
        struct ModelMeshPipelines
        {
            std::unique_ptr<RHI::Pipeline> opaque;
            std::unique_ptr<RHI::Pipeline> opaqueDoubleSided;
            std::unique_ptr<RHI::Pipeline> masked;
            std::unique_ptr<RHI::Pipeline> maskedDoubleSided;
        };

        // Primitive transparente d'une entité, dessinée après les opaques.
        struct TransparentDraw
        {
            std::uint32_t draw;      // dans m_draws
            std::uint32_t primitive; // dans GpuModel::primitives
        };

        // Pipelines d'un type de sommets (statique ou animé).
        struct Pipelines
        {
            // Ombres : profondeur vue du soleil, sans programme de pixel sauf pour le seuil d'alpha.
            std::unique_ptr<RHI::Pipeline> shadow;             // faces tournées vers le soleil seules
            std::unique_ptr<RHI::Pipeline> shadowDoubleSided;  // les deux faces
            std::unique_ptr<RHI::Pipeline> shadowMasked;       // les deux faces, pixels sous le seuil d'alpha jetés
            std::unique_ptr<RHI::Pipeline> opaque;            // faces arrière éliminées, aucun pixel jeté
            std::unique_ptr<RHI::Pipeline> opaqueDoubleSided;  // faces arrière gardées, aucun pixel jeté
            std::unique_ptr<RHI::Pipeline> masked;             // seuil d'alpha, faces arrière éliminées
            std::unique_ptr<RHI::Pipeline> maskedDoubleSided;  // seuil d'alpha, faces arrière gardées
            std::unique_ptr<RHI::Pipeline> transparent;        // mélange alpha, profondeur lue mais pas écrite
            std::unique_ptr<RHI::Pipeline> transparentBack;    // idem, faces arrière seules (double face : avant les faces avant)
            std::unique_ptr<RHI::Pipeline> glass;              // verre (GpuMaterial::glass) : fond filtré par sa transmittance
            std::unique_ptr<RHI::Pipeline> glassBack;          // idem, faces arrière seules
            std::unique_ptr<RHI::Pipeline> geometryOnly;       // sol des planètes : pixel presque vide, pour la mesure
            // Arbres : pré-passe de profondeur du seuil d'alpha (masked n'éclaire ensuite que la même profondeur).
            std::unique_ptr<RHI::Pipeline> depthMasked;        // faces arrière éliminées
            std::unique_ptr<RHI::Pipeline> depthMaskedDoubleSided;
            // Capture d'une sonde de reflets (vertexProbe, fragmentProbe), couleur et profondeur seules. Vue en miroir
            // (faces d'une texture cube) : les faces avant d'un objet y tournent dans l'autre sens, d'où Front éliminé.
            std::unique_ptr<RHI::Pipeline> probe;
            std::unique_ptr<RHI::Pipeline> probeDoubleSided;
        };

        // Relie ce qui change d'un appel à l'autre (pipeline, sommets, groupes), seulement quand il le faut.
        struct BindState
        {
            static constexpr std::uint32_t NoPage = ~0u;
            const RHI::Pipeline* pipeline = nullptr;
            std::uint32_t page = NoPage; // page de géométrie liée (NoPage : aucune, ou les sommets d'autre chose)
            const RHI::BindGroup* group = nullptr;
            bool frameBound = false;
        };

        explicit MeshRenderer(RHI::Device& device) : m_device(device) {}
        std::expected<void, std::string> CreatePipelines(RHI::Format colorFormat, RHI::Format motionFormat, RHI::Format depthFormat);
        const Pipelines& GetPipelines(const MeshDraw& draw) const;
        bool GrowBuffer(std::unique_ptr<RHI::Buffer>& buffer, std::uint32_t frameIndex, std::uint32_t slot, std::uint64_t size);
        void AddPlanet(const RelativeTransform& transform, const PlanetComponent& planet, const CraterComponent* craters,
                       const ErosionComponent* erosion, const RimLightComponent* rim,
                       const CloudsComponent* clouds, const VegetationComponent* vegetation, const ViewCone& view,
                       const std::filesystem::path& assetsDirectory, std::uint32_t frameIndex);
        void PrepareRayTracing(std::uint32_t frameIndex);
        void PrepareVegetation(const Camera& camera, float aspect, const std::filesystem::path& assetsDirectory,
                               std::uint32_t frameIndex);
        // Les nuages d'une planète (ses PlanetGpu::cloud*), dans FrameData.
        void AddClouds(Planetology::PlanetGpu& data, const RelativeTransform& transform, const PlanetComponent& planet, const CloudsComponent& clouds) const;
        void AddLight(const Camera& camera, float aspect, const RelativeTransform& transform, const LightComponent& light);
        void AddThruster(const Scene& scene, const Camera& camera, float aspect, const RelativeTransform& transform,
                         const ThrusterComponent& thruster);
        void ClearDraws();
        bool BuildTileCommands(std::uint32_t frameIndex);
        void Pose(const GpuModel& model, const Scene& scene, Entity entity);
        // Matrices des nœuds d'un corps à cette image, pour ses vêtements : celles gardées par PoseModels, sinon
        // calculées ici (corps hors du champ). Valables jusqu'à la pose suivante.
        std::span<const Math::Matrix4f> BodyPose(const GpuModel& body, const Scene& scene, Entity entity);
        void KeepBodyPose(const GpuModel& body, Entity entity);
        // Os du corps dans les zones que cachent ses vêtements (BodyZones) marqués pour le GPU (Skin, Mesh.slang).
        bool HideCoveredJoints(const Scene& scene, const GpuModel& body, Entity entity, std::uint32_t firstJoint);
        const std::vector<std::int8_t>& JointZones(const GpuModel& body);
        const std::vector<NodeMatch>& MatchedNodes(const GpuModel& garment, const GpuModel& body);
        // Pose des modèles animés gardés, corps d'abord puis vêtements, et leurs os dans m_jointMatrices.
        void PoseModels(const Scene& scene);
        void Upload(const Camera& camera, float aspect, const SkyLighting& sky, const TemporalView& temporal, std::uint32_t frameIndex);
        static bool IsTransparent(const MeshDraw& draw, const GpuMaterial& material);
        // Choisit les cascades à redessiner ; les autres gardent leur carte de l'image d'avant, recalée sur la caméra.
        void ChooseShadowCascades(const Camera& camera, const Math::Vector3f& toSun);
        bool InCascade(const Math::Vector3f& center, float radius, std::size_t cascade) const;
        // `beyond` : mètres de plus vers le soleil (obstacles aplatis, CastsShadow).
        static bool InShadowVolume(const ShadowCascade& cascade, const Math::Vector3f& center, float radius, float beyond = 0.0f);
        // Choisit les cascades du relief à redessiner (rarement : seulement le sol, gardé plusieurs images).
        void ChooseTerrainCascades(const Camera& camera, float aspect, const Math::Vector3f& toSun);
        // La tuile (sa sphère) porte une ombre dans la carte de la passe `pass` (une passe d'ombres), redessinée à
        // cette image.
        // drawnOnly faux : même si la carte est gardée à cette image.
        bool TileCastsShadow(const Math::Vector3f& center, float radius, std::size_t pass, bool drawnOnly = true) const;
        bool CastsShadow(const Math::Vector3f& center, float radius, std::size_t cascade) const;
        bool CastsAnyShadow(const Math::Vector3f& center, float radius) const;
        // Sphère englobant `box` du modèle de l'entité, relative à la caméra.
        static std::pair<Math::Vector3f, float> SphereOf(const RelativeTransform& transform, const Math::Box3f& box);
        void ComputeEntity(const Scene& scene, const ViewCone& view, const TemporalView& temporal, Entity hidden, EntityDraw& draw);
        void SelectLod(std::size_t entity, float distance, EntityDraw& draw);
        std::uint32_t ShadowLod(const MeshDraw& draw, std::size_t cascade) const;
        // Niveau de détail pour la capture de la sonde en `capture` (relatif à la caméra), selon sa distance à elle.
        std::uint32_t ProbeLod(const MeshDraw& draw, const Math::Vector3f& capture) const;
        const ClusterDraw* FindCluster(const MeshDraw& draw, const ModelPrimitive& primitive) const; // nullptr : un bloc
        std::filesystem::path ShaderPath(std::string_view name) const;
        static const RHI::Pipeline& ShadowPipeline(const Pipelines& pipelines, const GpuMaterial& material);
        // fading : en fondu entre deux niveaux de détail, par le pipeline à seuil d'alpha (seul à avoir le discard).
        static const RHI::Pipeline& OpaquePipeline(const Pipelines& pipelines, const GpuMaterial& material, bool fading = false);
        const RHI::Pipeline& ModelMeshPipeline(const GpuMaterial& material, bool fading) const;
        const RHI::BindGroup* GetModelMeshGroup(std::uint32_t page);
        bool BuildMeshTasks(std::uint32_t frameIndex);
        void ReadMeshletStats(std::uint32_t frameIndex);
        void DrawModelMeshes(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex) const;
        void AddBatches(bool nearestFirst, bool occlusion);
        std::array<float, 4> OcclusionSphere(const MeshDraw& draw, const ModelPrimitive& primitive) const;
        void AddOcclusionItem(const BatchEntry& entry, std::uint32_t material);
        void AddCommand(const BatchEntry& entry, std::uint32_t count);
        void AddToBatch(const RHI::Pipeline& pipeline, std::uint32_t page, bool merge);
        bool BuildModelBatches(std::uint32_t frameIndex);
        void BindPipeline(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex, const RHI::Pipeline& pipeline) const;
        // cascade : DrawParams::cascade (face de la sonde pour ProbeModelPass) ; par défaut, la cascade de la passe d'ombres.
        void DrawBatches(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex, std::size_t pass,
                         std::uint32_t cascade = ~0u) const;
        void DrawTiles(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex, std::size_t pass,
                       const RHI::Pipeline& pipeline) const;
        void DrawTrees(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex,
                       Planetology::VegetationRenderer::List list, std::uint32_t cascade, bool depthOnly = false) const;

        RHI::Device& m_device;
        // Détruite après l'attente du GPU (~Renderer), avant le cache des modèles.
        std::unique_ptr<RayTracingScene> m_rayTracing; // nul sans ray tracing
        std::unique_ptr<RayGround> m_rayGround;        // de même : le sol proche dans les rayons
        std::uint64_t m_rayFrame = 0;                  // images préparées (RayGround::Begin)
        std::vector<std::uint32_t> m_rayTiles;         // tuiles à mettre dans les rayons, gardé pour ne pas allouer
        ModelCache* m_models = nullptr; // à Renderer, détruit après les vues
        std::unique_ptr<Planetology::PlanetRenderer> m_planets;
        // Eau des rivières de la première planète qui en a (ruban, dessiné avec l'eau des tuiles) ; sa case dans
        // m_tileData (NoRiverData : rien à dessiner).
        static constexpr std::uint32_t NoRiverData = ~0u;
        std::unique_ptr<Planetology::RiverRenderer> m_rivers;
        std::unique_ptr<Planetology::ErosionTestRenderer> m_erosionTests; // après m_models : détruit avant (lui rend ses places)
        WorldScreenRenderer* m_worldScreens = nullptr;
        std::uint32_t m_riverData = NoRiverData;
        std::unique_ptr<Planetology::VegetationRenderer> m_vegetation;
        std::unique_ptr<TreeImpostors> m_impostors; // avant m_models dans la destruction : il lui rend ses cases
        std::unique_ptr<RHI::Pipeline> m_impostorBake; // capture (vertexImpostorBake)
        std::unique_ptr<RHI::Pipeline> m_probeSky;     // fond de la capture d'une sonde (vertexProbeSky)
        std::unique_ptr<ReflectionProbes> m_probes;
        std::vector<ReflectionProbes::Probe> m_probeList; // sondes de l'image, les plus proches d'abord
        // Reflets liés à chaque case de sonde du groupe de chaque image (ceux du ciel tant qu'elle n'est pas prête).
        std::array<std::array<const RHI::Texture*, ReflectionProbes::MaxProbes>, RHI::FramesInFlight> m_boundProbes{};
        std::unique_ptr<RHI::Pipeline> m_impostor;     // dessin au loin (vertexImpostor)
        std::unique_ptr<RHI::Pipeline> m_impostorShadow; // ombre des forêts (vertexImpostorShadow)
        std::unique_ptr<RHI::Buffer> m_impostorIndices; // un carré : 0 1 2 2 1 3
        Planetology::VegetationLibrary m_vegetationLibrary; // biomes des planètes
        std::vector<Planetology::VegetationRenderer::Models> m_treeModels; // de chaque espèce, à cette image
        std::unique_ptr<OcclusionCulling> m_occlusion;
        std::unique_ptr<MorphTargets> m_morphs;
        bool m_occlusionActive = false; // les entités de la passe principale de l'image sont testées
        Pipelines m_static;
        // Modèles animés : un second flux de sommets (os et poids), lus avec les matrices des os.
        Pipelines m_skinned;
        // Tuiles de planète : un second flux (forme de la tuile parente), pour glisser d'un niveau de détail à l'autre.
        Pipelines m_planet;
        bool m_groundGeometryOnly = false;
        bool m_lightShadowGround = true;
        bool m_showShadowCascades = false; // vue de débogage : une teinte par carte d'ombre
        bool m_rayTracedShadows = true;    // choix de SetRayTracedShadows
        // À cette image : la structure haute est construite et les modèles fixes opaques qui y sont (MeshDraw::traced)
        // ne sont plus dessinés dans les cascades proches.
        bool m_rayShadowsActive = false;
        bool m_rayTracedReflections = true; // choix de SetRayTracedReflections
        bool m_rayReflectionsActive = false; // à cette image : structure haute construite et reflets en rayons voulus
        std::array<const RHI::AccelerationStructure*, RHI::FramesInFlight> m_boundStructure{}; // liée au groupe de l'image
        RayShadowView m_rayShadowView;
        // Le même sol en mesh shaders (shaders/PlanetMesh.slang), quand le GPU les a : nuls sinon. Le groupe 3 lit les
        // sommets et les boîtes des paquets d'une page de tuiles (un groupe par page, fait à sa première utilisation).
        std::unique_ptr<RHI::BindGroupLayout> m_tileMeshLayout;
        std::unique_ptr<RHI::Pipeline> m_planetMesh;
        std::uint32_t m_planetMeshThreads = 0; // 128 (PlanetMesh.slang) ou 64 (PlanetMeshSmall.slang)
        std::unique_ptr<RHI::Pipeline> m_planetMeshGeometry; // pixel presque vide, comme Pipelines::geometryOnly
        std::vector<std::unique_ptr<RHI::BindGroup>> m_tileMeshGroups;
        // Herbe (shaders/Grass.slang) : en mesh shaders (GrassMesh.slang) quand le GPU les a, sinon par les sommets
        // (m_grassVertex, indices de GrassClusterBlades brins). Ses commandes sont à la suite de celles des tuiles,
        // m_grassBatches dans m_tileBatches ; le groupe 3 est celui des pages de tuiles (m_tileMeshGroups).
        std::unique_ptr<RHI::Pipeline> m_grassMesh;
        std::unique_ptr<RHI::Pipeline> m_grassVertex;
        std::unique_ptr<RHI::Pipeline> m_grassMeshGeometry;   // pixel presque vide (m_groundGeometryOnly), pour la mesure
        std::unique_ptr<RHI::Pipeline> m_grassVertexGeometry;
        std::unique_ptr<RHI::Buffer> m_grassIndices;
        // Réglages de l'herbe de la planète à arbres de l'image (VegetationComponent), densité 0 : aucune.
        struct GrassSettings
        {
            float density = 0.0f; // brins par m²
            float height = 0.0f;
            float width = 0.0f;
            float range = 0.0f;
            float wind = 0.0f;
            float flowers = 0.0f; // part des brins fleuris (VegetationComponent::grassFlowers)
        };
        GrassSettings m_grass;
        std::span<const TileBatch> m_grassBatches;
        // Modèles fixes en mesh shaders : le groupe 3 lit les sommets et les paquets d'une page de géométrie (un groupe
        // par page, fait à sa première utilisation) ; les tâches de l'image sont au groupe 1.
        std::unique_ptr<RHI::BindGroupLayout> m_modelMeshLayout;
        ModelMeshPipelines m_modelMesh;
        std::vector<std::unique_ptr<RHI::BindGroup>> m_modelMeshGroups;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_meshTaskBuffers;
        // Paquets dessinés par le GPU, comptés sans fin (Readback) : l'écart entre deux lectures est celui d'une image.
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_meshletStatBuffers;
        std::array<std::uint32_t, RHI::FramesInFlight> m_meshletStatRead{};
        std::array<bool, RHI::FramesInFlight> m_meshletStatKnown{};
        std::array<std::uint32_t, RHI::FramesInFlight> m_meshletsSent{};
        MeshletStats m_meshletStats;
        std::vector<MeshEntry> m_meshEntries;
        std::vector<MeshTask> m_meshTasks;
        std::vector<MeshBatch> m_meshBatches;
        // Pyramide de profondeur liée au groupe de chaque image pour les mesh shaders (celle d'OcclusionCulling).
        std::array<const RHI::Buffer*, RHI::FramesInFlight> m_boundPyramid{};
        // Arbres des planètes : leur place et leur rotation lues dans les arbres retenus par VegetationRenderer.
        Pipelines m_tree;
        // Océans : les mêmes tuiles, posées sur la sphère du niveau de la mer (vertexOcean, fragmentOcean).
        Pipelines m_ocean;
        // Vagues : celles d'une seule mer à la fois, la plus proche de la caméra (AddPlanet la choisit), posées sur le plan
        // tangent qui la suit (OceanWavePlane). Textures liées une fois pour toutes au groupe de chaque image.
        std::unique_ptr<Planetology::OceanWavesGpu> m_waves;
        std::unique_ptr<RHI::Sampler> m_waveSampler;
        Planetology::OceanWavePlane m_wavePlane;
        Entity m_wavePlanet = NullEntity;         // planète du plan (un changement le repose)
        // La mer la plus proche de cette image, et ce qu'il en faut.
        struct WaveCandidate
        {
            Entity entity = NullEntity;
            double height = 0.0;   // m de la caméra au-dessus de la mer
            Math::Vector3d camera; // caméra dans le repère de la planète
            Math::Vector3d center; // centre de la planète, relatif à la caméra
            Math::Quaternionf rotation;
            double sea = 0.0;      // rayon de la mer (m)
            int index = -1;        // dans m_planetData
            Planetology::OceanWaveSettings settings;
            float clarity = 0.0f;           // m (PlanetComponent::waterClarity)
            Math::LinearColor tint, color;  // waterTint, waterColor
            bool seen = false;     // une tuile de sa mer est dans le champ à moins de WaveNormalRange
        };
        WaveCandidate m_waveCandidate;
        int m_wavePlanetIndex = -1;               // dans m_planetData, -1 : pas de vagues à cette image
        bool m_wavesSeen = false;                 // les shaders liront les vagues à cette image (SimulateOcean utile)
        float m_waveMargin = 0.0f;                // m : ce que les vagues soulèvent au plus (sphères des tuiles d'eau)
        double m_waveTime = -1.0;                 // s, à la dernière simulation
        std::array<std::array<float, 4>, 5> m_waveFrame{}; // FrameData::waveOrigin à waveOffsets
        std::array<std::array<float, 4>, 3> m_underwaterFrame{}; // FrameData::waterUp à waterColor
        bool m_underwater = false; // la caméra est sous la mer retenue (m_waveCandidate)
        bool m_hasClouds = false; // une planète de l'image a des nuages
        float m_cloudHeight = std::numeric_limits<float>::max();
        std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now(); // vagues
        // Groupe 1, un par image en vol : os, entités, données de l'image, carte d'ombres.
        std::unique_ptr<RHI::BindGroupLayout> m_frameLayout;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_jointBuffers;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_drawBuffers;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_frameBuffers;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_lightBuffers;
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_indirectBuffers; // m_tileCommands
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_instanceBuffers; // m_instances
        std::array<std::unique_ptr<RHI::Buffer>, RHI::FramesInFlight> m_modelCommandBuffers; // m_modelCommands
        std::array<std::unique_ptr<RHI::BindGroup>, RHI::FramesInFlight> m_frameGroups;
        // Texture cube du ciel liée au groupe de chaque image (celle de SkyLighting, refaite quand le ciel change).
        std::array<const RHI::Texture*, RHI::FramesInFlight> m_boundEnvironment{};
        std::array<const RHI::Texture*, RHI::FramesInFlight> m_boundAir{}; // table de l'air du ciel (SkyLighting::airRayleigh)
        std::array<const RHI::Texture*, RHI::FramesInFlight> m_boundMultiple{}; // SkyLighting::atmosphereMultiple
        // Une seule carte pour les deux images en vol : la passe d'ombres d'une image attend (même file) que la
        // précédente ait fini de la lire.
        std::unique_ptr<RHI::Texture> m_shadowMap;
        std::unique_ptr<RHI::Sampler> m_shadowSampler;
        std::unique_ptr<RHI::Sampler> m_shadowDepthSampler; // sans comparaison : profondeur des obstacles (pénombre)
        std::uint32_t m_shadowTaps = 16;                    // lectures de la pénombre par pixel (ShadowTaps)
        std::array<ShadowCascade, ShadowCascadeCount> m_cascades{};
        ShadowReceivers m_shadowReceivers;
        // Les deux cascades lointaines sont refaites à tour de rôle, une image sur deux : celle qui attend garde sa
        // carte (passe à profondeur gardée), sa matrice suit la caméra (MoveShadowCascade). Telles que dessinées, avec
        // la caméra et le soleil d'alors.
        struct DrawnCascade
        {
            bool valid = false;
            ShadowCascade cascade;
            Math::WorldPosition eye;
            Math::Vector3f toSun;
            std::uint64_t computedTiles = 0; // m_computedTiles quand elle a été dessinée
        };
        std::array<DrawnCascade, ShadowCascadeCount> m_drawnCascades{};
        PrepareTimes m_prepareTimes;
        std::array<bool, ShadowCascadeCount> m_drawCascade{}; // dessinée à cette image
        bool m_keepShadows = false;                            // au moins une gardée : la carte n'est pas effacée
        // Relief au loin : 2 cascades côte à côte, de m_terrainShadowResolution texels de côté chacune. Gardées tant
        // que la caméra et le soleil n'ont presque pas bougé, et refaites à tour de rôle toutes les
        // m_terrainRefreshFrames images (tuiles arrivées entre-temps).
        std::unique_ptr<RHI::Texture> m_terrainShadowMap;
        std::uint32_t m_terrainShadowResolution = 0;
        // Forêts au loin : deux tranches, refaites à chaque image (les arbres retenus sont ceux du champ de cette image).
        std::unique_ptr<RHI::Texture> m_forestShadowMap;
        std::array<ShadowCascade, 2> m_forestCascades{}; // côte à côte dans la carte
        float m_forestStart = 0.0f; // tranches couvertes, mètres devant la caméra
        float m_forestSplit = 0.0f;
        float m_forestEnd = 0.0f;
        bool m_forestShadows = false; // des arbres à cette image : la carte est dessinée et lue
        std::uint32_t m_terrainRefreshFrames = 0;
        std::array<ShadowCascade, TerrainShadowCascadeCount> m_terrainCascades{};
        std::array<DrawnCascade, TerrainShadowCascadeCount> m_drawnTerrain{};
        std::array<bool, TerrainShadowCascadeCount> m_drawTerrain{};
        bool m_keepTerrainShadows = false;
        // Tuiles de planète demandées depuis le lancement : une carte du relief n'est rafraîchie que s'il en est arrivé
        // depuis son dessin.
        std::uint64_t m_computedTiles = 0;
        std::array<std::uint32_t, TerrainShadowCascadeCount> m_terrainShadowTiles{};     // PlanetTileStats
        std::array<std::uint32_t, TerrainShadowCascadeCount> m_terrainShadowTriangles{};
        std::array<std::uint32_t, ShadowCascadeCount> m_shadowTiles{};
        std::array<std::uint32_t, ShadowCascadeCount> m_shadowTriangles{};

        // Préparés sur le CPU avant l'enregistrement des commandes, réutilisés d'une image à l'autre.
        std::vector<RelativeTransform> m_relativeTransforms;
        std::vector<EntityDraw> m_entityDraws;
        JobSystem* m_jobs = nullptr;
        JobSystem* m_burstJobs = nullptr;
        std::vector<MeshDraw> m_draws;
        std::vector<DrawData> m_drawData; // une par entité de m_draws, envoyées au GPU
        // Par indice d'entité : sa matrice world de la dernière image où elle a été préparée, et le numéro de cette
        // image (m_preparedFrame). Une entité absente de l'image précédente est prise pour immobile.
        std::vector<Math::Matrix4f> m_previousWorld;
        std::vector<std::uint32_t> m_previousFrame;
        std::uint32_t m_preparedFrame = 0;
        std::vector<LodState> m_lodStates; // par indice d'entité
        double m_lodSeconds = 0.0;         // depuis m_start, à cette image
        float m_lodPixelsPerMeter = 0.0f;  // pixels d'un mètre à 1 m de la caméra, divisés par l'écart toléré
        float m_viewHeight = 1080.0f;
        std::vector<std::uint32_t> m_opaque;        // dans m_draws, visibles
        std::vector<ClusterDraw> m_clusters;
        std::vector<TransparentDraw> m_transparent; // triés du plus loin au plus proche
        std::vector<Math::Matrix4f> m_jointMatrices;
        // Corps posés à cette image (matrices de leurs nœuds dans m_bodyNodes), pour leurs vêtements. Peu de
        // personnages à la fois : cherchés un à un.
        struct PosedBody
        {
            Entity entity = NullEntity;
            const GpuModel* model = nullptr;
            std::uint32_t firstNode = 0;
            std::uint32_t nodeCount = 0;
        };
        std::vector<PosedBody> m_posedBodies;
        std::vector<Math::Matrix4f> m_bodyNodes;
        // Nœuds d'un vêtement appariés à ceux d'un corps (MatchNodes), gardés d'une image à l'autre ; refaits quand
        // l'un des deux fichiers est relu (writeTime).
        struct NodeMatches
        {
            const GpuModel* garment = nullptr;
            const GpuModel* body = nullptr;
            std::filesystem::file_time_type garmentTime{};
            std::filesystem::file_time_type bodyTime{};
            std::vector<NodeMatch> matches;
        };
        std::vector<NodeMatches> m_nodeMatches;
        // Zone (BodyZones) de chaque os d'un corps, -1 : aucune ; gardée comme m_nodeMatches.
        struct JointZoneList
        {
            const GpuModel* model = nullptr;
            std::filesystem::file_time_type time{};
            std::vector<std::int8_t> zones;
        };
        std::vector<JointZoneList> m_jointZones;
        std::vector<PreparedLight> m_lights;
        std::vector<LightData> m_lightData; // les retenues, envoyées au GPU
        std::vector<PreparedInterior> m_interiors;
        std::vector<ThrusterDraw> m_thrusters;
        std::vector<DecalDraw> m_decals;
        bool m_thrusterPreview = false;
        const AnimationLibrary* m_animations = nullptr; // celle de la simulation (Renderer::SetAnimations)
        float m_rimScale = 1.0f; // 1 / pré-exposition de l'image en cours (lumière de contour)
        std::vector<Planetology::PlanetRenderer::Tile> m_planetTiles;
        std::vector<Planetology::PlanetRenderer::Plain> m_plains;
        const VegetationComponent* m_vegetationComponent = nullptr; // de la planète à arbres de l'image
        VegetationDistance m_vegetationDistance = DefaultVegetationDistance;
        ModelDetail m_modelDetail = DefaultModelDetail;
        std::uint32_t m_treeDraw = 0; // DrawData neutre des arbres (teinte blanche, sans contour)
        std::vector<TileDraw> m_tileDraws;
        std::vector<DrawData> m_tileData; // envoyées au GPU après m_drawData
        std::vector<RHI::DrawIndexedCommand> m_tileCommands;
        std::vector<TileBatch> m_tileBatches;
        std::array<std::span<const TileBatch>, TilePassCount> m_tilePasses; // dans m_tileBatches
        std::vector<BatchEntry> m_batchEntries; // de la passe en cours de rangement
        std::vector<BatchGroup> m_batchGroups;
        std::vector<BatchBucket> m_batchBuckets;
        std::vector<Instance> m_instances; // lot après lot
        std::vector<RHI::DrawIndexedCommand> m_modelCommands;
        std::vector<ModelBatch> m_modelBatches;
        std::array<std::span<const ModelBatch>, ModelPassCount> m_modelPasses; // dans m_modelBatches
        std::vector<Planetology::PlanetGpu> m_planetData; // sol des planètes dessinées, MaxPlanets au plus
        PoseEvaluator m_poseEvaluator;
        Planetology::GroundTextures m_ground;
        const RHI::BindGroup* m_groundGroup = nullptr; // celui de m_ground pour l'image en préparation
    };
}
