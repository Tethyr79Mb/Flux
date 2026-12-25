#include "Renderer/MeshRenderer.hpp"

#include "Flux/Animation/AnimationLibrary.hpp"
#include "Flux/Animation/BodyZones.hpp"
#include "Flux/Animation/Animator.hpp"
#include "Flux/Core/JobSystem.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Graphics/Camera.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Planetology/PlanetLight.hpp"
#include "Planetology/TreeSowing.hpp"
#include "Renderer/LightingRenderer.hpp"
#include "Renderer/WorldScreenRenderer.hpp"
#include "Scene/Photometry.hpp"

#include <algorithm>
#include <chrono>
#include <bit>
#include <cmath>
#include <cstddef>
#include <format>
#include <numbers>
#include <array>
#include <span>

namespace Flux {
    // Champ de la caméra (à l'origine : positions relatives à la caméra), calculé une fois par image.
    class ViewCone {
        public:
        ViewCone(const Camera& camera, float aspect)
            : m_forward(camera.GetForward()), m_right(camera.GetRight()), m_up(camera.GetUp()),
              m_tanY(std::tan(0.5f * camera.verticalFov)), m_tanX(m_tanY * aspect),
              m_scaleX(1.0f / std::sqrt(1.0f + m_tanX * m_tanX)), m_scaleY(1.0f / std::sqrt(1.0f + m_tanY * m_tanY)) {}

        // La sphère touche le champ : devant la caméra et entre ses quatre bords. Distance signée au plan d'un
        // bord (dehors si positive) : (côté - profondeur x tan) / sqrt(1 + tan²).
        bool Contains(const Math::Vector3f& center, float radius) const {
            const float depth = Math::Dot(center, m_forward);
            if (depth < -radius) {
                return false;
            }
            return (std::abs(Math::Dot(center, m_right)) - depth * m_tanX) * m_scaleX <= radius
                && (std::abs(Math::Dot(center, m_up)) - depth * m_tanY) * m_scaleY <= radius;
        }

        private:
        Math::Vector3f m_forward, m_right, m_up;
        float m_tanY, m_tanX, m_scaleX, m_scaleY;
    };

    namespace {
        // 1 si la caméra (origine du repère relatif) est dans la boîte du modèle, 0 à InsideFade mètres au-dehors ; fondu
        // entre les deux : la teinte d'une verrière ne saute pas quand la tête passe le bord (Mesh.slang, fragmentGlass).
        constexpr float InsideFade = 0.5f;

        float InsideAmount(const RelativeTransform& transform, const Math::Box3f& box) {
            const Math::Vector3f eye = transform.rotation.Conjugate().Rotate(Math::Vector3f(transform.position) * -1.0f);
            const auto outside = [](float position, float a, float b) {
                return std::max({std::min(a, b) - position, position - std::max(a, b), 0.0f});
            };
            const Math::Vector3f gap{outside(eye.x, box.min.x * transform.scale.x, box.max.x * transform.scale.x),
                                     outside(eye.y, box.min.y * transform.scale.y, box.max.y * transform.scale.y),
                                     outside(eye.z, box.min.z * transform.scale.z, box.max.z * transform.scale.z)};
            return std::clamp(1.0f - Math::Length(gap) / InsideFade, 0.0f, 1.0f);
        }

        static_assert(sizeof(ModelVertex) == 32, "ModelVertex doit correspondre à VertexInput dans shaders/Mesh.slang");
        static_assert(sizeof(ModelSkinVertex) == 24, "ModelSkinVertex doit correspondre à SkinnedVertexInput dans shaders/Mesh.slang");
        static_assert(sizeof(Planetology::PackedTileVertex) == 32, "PackedTileVertex doit correspondre à PlanetVertexInput dans shaders/Mesh.slang");
        // Doit correspondre à NoTileCase dans shaders/Mesh.slang : boîte des sommets dans la donnée de dessin (rivières).
        constexpr std::uint32_t NoTileCase = 0xFFFFFFFFu;

        // Où les shaders trouvent la boîte des sommets compacts d'une tuile (ReadTileBox, shaders/Mesh.slang) :
        // previousWorld, que les tuiles ne lisent pas. Sa case dans PlanetTileCompute::GetBoxes, ou la boîte elle-même.
        Math::Matrix4f TileBoxColumns(std::uint32_t tileCase, const Planetology::TileBox& box = {}) {
            Math::Matrix4f columns;
            columns.columns[0] = {box.low.x, box.low.y, box.low.z, box.morphStep};
            columns.columns[1] = {box.step.x, box.step.y, box.step.z, std::bit_cast<float>(tileCase)};
            return columns;
        }

        // Volumes intérieurs envoyés au GPU au plus (les plus proches de la caméra) : chaque pixel les parcourt.
        constexpr std::size_t MaxInteriors = 8;

        // Doit correspondre à InteriorData dans shaders/Mesh.slang : une boîte (InteriorComponent).
        struct InteriorData
        {
            // Lignes de la rotation inverse ; w : de quoi passer d'une position relative à la caméra au repère de la
            // boîte (local = dot(axe.xyz, p) + axe.w).
            std::array<std::array<float, 4>, 3> axes;
            std::array<float, 4> halfSize; // w : fondu (m)
            std::array<float, 4> ambient;  // couleur x intensité
        };
        static_assert(sizeof(InteriorData) == 80);

        // Doit correspondre à ProbeData dans shaders/Mesh.slang : une sonde de reflets prête (ReflectionProbes).
        struct ProbeData
        {
            std::array<std::array<float, 4>, 3> axes;
            std::array<float, 4> halfSize; // w : fondu depuis les bords
            std::array<float, 4> origin;   // point de la capture ; w : intensité
        };
        static_assert(sizeof(ProbeData) == 80);

        // Planètes dessinées au plus dans une image (leur sol) : au-delà, les suivantes prennent la première.
        constexpr std::size_t MaxPlanets = 4;
        // Cime des forêts vue de loin : couleur moyenne (linéaire) de l'imposteur de l'épicéa par défaut
        // (Modeles/Coniferes/Epicea-1-loin.glb), assombrie par l'ombre entre les arbres (x 0,85). À tirer des modèles
        // de la végétation quand il y aura plusieurs espèces.

        // Doit correspondre à FrameData dans shaders/Mesh.slang.
        struct FrameData
        {
            Math::Matrix4f viewProjection; // décalée d'un sous-pixel (TemporalView::jitter)
            Math::Matrix4f previousViewProjection; // de l'image précédente, sans décalage
            std::array<Math::Matrix4f, ShadowCascadeCount + TerrainShadowCascadeCount + 2> cascades; // les deux dernières : forêts
            std::array<float, 4> cascadeEnds;
            std::array<float, 4> cascadeTexels;
            std::array<float, 4> terrainCascades; // xy : fin des tranches du relief ; zw : côté d'un texel
            std::array<float, 4> forestCascade;   // forêts au loin : x début (profondeur), y rayon de la première carte, z de la seconde ; w : 1 si dessinée
            std::array<float, 4> forestTexels;    // xy : côté d'un texel de chaque tranche
            std::array<float, 4> cameraForward;
            std::array<float, 4> cameraDelta; // TemporalView::cameraDelta
            std::array<float, 4> toSun;
            std::array<float, 4> sunColor;      // couleur x intensité
            // x : multiplie la texture cube du ciel ; y : niveau de mip de la lumière diffuse ; z : niveau de mip des
            // reflets les plus flous ; w : exposition
            std::array<float, 4> environment;
            // Rayon d'un pixel (nuages) : avant + droite x clip.x - haut x clip.y (droite et haut à l'échelle du champ) ;
            // w : décalage d'un sous-pixel (TemporalView::jitter), à retirer du clip du pixel.
            std::array<float, 4> cameraRight;
            std::array<float, 4> cameraUp;
            std::array<std::uint32_t, 4> lightCount; // x : lumières ; y : volumes intérieurs ; z : planètes ; w : TemporalView::noiseFrame
            std::array<float, 12> groundRotations; // GroundTextures::GetMaxAngles, une par GroundLayer ; [11] : fondu des échelles
            std::array<InteriorData, MaxInteriors> interiors;
            std::array<Planetology::PlanetGpu, MaxPlanets> planets;
            Planetology::AtmosphereGpu atmosphere;
            // Pyramide de profondeur lue par les mesh shaders du sol (OcclusionCulling::GetSourcePyramid) : x, y taille
            // de la source ; z niveaux ; w 1 si elle sert ; premier texel de chaque niveau.
            std::array<std::uint32_t, 4> pyramidSize;
            std::array<std::uint32_t, 16> pyramidOffsets;
            // x : 1 pour teinter chaque pixel selon sa carte d'ombre (panneau Moteur) ; y : lectures de la pénombre (ShadowTaps)
            std::array<std::uint32_t, 4> shadowOptions;
            std::array<float, 4> cascadeDepthRanges; // profondeur couverte par chaque cascade proche (mètres)
            std::array<float, 4> terrainDepthRanges; // xy : celle des deux cascades du relief
            std::array<ProbeData, ReflectionProbes::MaxProbes> probes;
            std::array<Math::Matrix4f, 6> probeFaces; // capture d'une sonde : relatif caméra -> clip de chaque face
            std::array<float, 4> probeEye;            // point de la capture
            std::array<std::uint32_t, 4> probeOptions; // x : sondes dans probes
            // Vagues (MeshRenderer::m_waveFrame) : waveOrigin, waveEast, waveNorth, waveOffsets[2].
            std::array<std::array<float, 4>, 5> waves;
            // Sous la mer (MeshRenderer::m_underwaterFrame) : waterUp, waterOptics, waterColor.
            std::array<std::array<float, 4>, 3> underwater;
            // Sol dans les rayons (RayGround) : xy, adresse de ses sommets copiés ; zw, des indices communs des tuiles.
            std::array<std::uint32_t, 4> rayGround;
        };
        static_assert(sizeof(FrameData) == 592 + 4 * 64 + 3 * 16 + MaxInteriors * sizeof(InteriorData) + MaxPlanets * sizeof(Planetology::PlanetGpu)
                                               + sizeof(Planetology::AtmosphereGpu) + 128
                                               + ReflectionProbes::MaxProbes * sizeof(ProbeData) + 6 * 64 + 32 + 5 * 16 + 3 * 16 + 16
                      && ShadowCascadeCount == 4 && TerrainShadowCascadeCount == 2);


        // Doit correspondre à DrawParams dans shaders/Mesh.slang : le matériau d'une primitive, envoyé avec chaque lot
        // (ModelBatch). Ce qui est propre à chaque entité (teinte, émissif, métal, rugosité) est dans ses DrawData.
        struct DrawParams
        {
            Math::LinearColor color;
            Math::LinearColor emissive;
            std::uint32_t cascade;
            float alphaCutoff;
            std::uint32_t transparent;
            float metallic;
            float roughness;
            float normalScale;
            float occlusionStrength;
            std::uint32_t material; // arbres (vertexTree) : GpuMaterial::index de la primitive
            std::uint32_t draw;     // arbres : DrawData neutre
            std::array<float, 3> padding;
        };
        static_assert(sizeof(DrawParams) == 80);

        // Emplacements du groupe 1 (voir shaders/Mesh.slang).
        constexpr std::uint32_t JointSlot = 0;
        constexpr std::uint32_t DrawSlot = 1;
        constexpr std::uint32_t FrameSlot = 2;
        constexpr std::uint32_t ShadowMapSlot = 3;
        constexpr std::uint32_t LightSlot = 4;
        constexpr std::uint32_t EnvironmentSlot = 5;
        constexpr std::uint32_t InstanceSlot = 6;
        constexpr std::uint32_t TreeSlot = 7;
        constexpr std::uint32_t AirRayleighSlot = 8;
        constexpr std::uint32_t AirMieSlot = 9;
        constexpr std::uint32_t PyramidSlot = 10; // mesh shaders seulement (shaders/MeshCulling.slang)
        constexpr std::uint32_t TileCommandSlot = 11;
        constexpr std::uint32_t MeshTaskSlot = 12;    // mesh shaders des modèles (shaders/ModelMesh.slang)
        constexpr std::uint32_t MeshletStatSlot = 13;
        constexpr std::uint32_t TerrainShadowMapSlot = 14;
        constexpr std::uint32_t IrradianceSlot = 15;
        // Les mêmes cartes d'ombres lues sans comparaison : profondeur des obstacles pour la pénombre (shaders/Mesh.slang).
        constexpr std::uint32_t ShadowDepthSlot = 16;
        constexpr std::uint32_t TerrainShadowDepthSlot = 17;
        constexpr std::uint32_t ForestShadowMapSlot = 18;
        // Cascades des forêts au loin dans FrameData::cascades.
        constexpr std::uint32_t ForestCascade = ShadowCascadeCount + TerrainShadowCascadeCount;
        constexpr std::uint32_t SceneStructureSlot = 19; // ray tracing seulement (shaders/MeshRays.slang)
        constexpr std::uint32_t AtmosphereMultipleSlot = 20; // diffusion multiple de l'air (SkyLighting::atmosphereMultiple)
        constexpr std::uint32_t FirstProbeSlot = 21; // reflets des sondes, un emplacement chacune (ReflectionProbes::MaxProbes)
        // Vagues de l'océan (OceanWavesGpu), un emplacement par cascade : déplacement, puis pentes.
        constexpr std::uint32_t FirstWaveDisplacementSlot = 25;
        constexpr std::uint32_t FirstWaveSlopesSlot = 28;
        constexpr std::uint32_t TileBoxSlot = 31; // boîtes des sommets compacts des tuiles (PlanetTileCompute::GetBoxes)
        constexpr std::uint32_t MorphSlot = 32;   // écarts des formes des modèles animés (MorphTargets)
        // Les vagues soulèvent les sommets de l'eau jusqu'à cette distance de la caméra (m), puis s'effacent au pixel
        // (normales, écume) jusqu'à la seconde : au-delà, plus fines qu'un pixel, elles ne font que rendre le reflet du
        // soleil plus large (rugosité).
        constexpr float WaveDisplacementRange = 4000.0f;
        constexpr float WaveNormalRange = 20000.0f;
        // Près de la capture d'une sonde, les faces du cube commencent à ce point (m) : plus près, un objet est coupé.
        constexpr float ProbeNearPlane = 0.05f;
        // Groupes de la page de modèles lue par les mesh shaders, un par page : bien au-delà de ce qu'une scène charge
        // (32 Mo de sommets par page). Au-delà, les modèles des pages suivantes restent sur le chemin des sommets.
        constexpr std::uint32_t MaxModelMeshPages = 64;
        // Tâches d'un appel DrawMeshTasks au plus : le minimum garanti par Vulkan (maxTaskWorkGroupCount).
        constexpr std::uint32_t MaxMeshTaskGroups = 65535;
        // Herbe (shaders/Grass.slang) : commandes des tuiles où elle pousse, vertexOffset = case de la tuile dans sa page
        // décalée de GrassVertexShift, firstInstance = sa DrawData décalée de GrassInstanceShift (plus le groupe de brins,
        // chemin des sommets). Chemin des sommets : GrassClusterBlades brins de GrassVertexSegments segments par
        // instance, moins denses et moins loin (repli des GPU sans mesh shaders).
        constexpr std::uint32_t GrassVertexShift = 9;
        constexpr std::uint32_t GrassInstanceShift = 12;
        constexpr std::uint32_t GrassClusterBlades = 32;
        constexpr std::uint32_t GrassVertexSegments = 2;
        constexpr std::uint32_t GrassBladeVertices = 2 * GrassVertexSegments + 1;
        constexpr std::uint32_t GrassBladeIndices = 3 * (2 * GrassVertexSegments - 1);
        constexpr std::uint32_t GrassClusterIndices = GrassClusterBlades * GrassBladeIndices;
        static_assert(GrassClusterBlades * GrassBladeVertices <= (1u << GrassVertexShift));
        constexpr float GrassVertexDensity = 0.25f;
        constexpr float GrassVertexRange = 0.6f;
        constexpr float GrassFullDistance = 20.0f; // m, Grass.slang
        constexpr float GrassFadeShare = 0.15f; // Grass.slang
        // Plus grande tuile qui porte de l'herbe : 10 m entre sommets au plus. Les tuiles de 80 m au plus d'avant
        // s'arrêtaient vers 50 m de la caméra, bien avant la portée de 150 m ; une tuile grossière à portée pendant le
        // chargement reste bornée (GrassMaxPatchArea et GrassMaxPatchBlades dans GrassMesh.slang, clusters ici).
        constexpr float GrassMaxTileEdge = 320.0f;

        // Tailles minimales des buffers de l'image : de quoi animer des dizaines de personnages et dessiner des
        // centaines d'entités sans réallouer.
        constexpr std::uint64_t MinJointBufferSize = 64 * 1024;
        constexpr std::uint64_t MinDrawBufferSize = 64 * 1024;
        constexpr std::uint64_t MinLightBufferSize = 16 * 1024;
        constexpr std::uint64_t MinInstanceBufferSize = 16 * 1024;
        constexpr std::uint64_t MinModelCommandBufferSize = 16 * 1024;
        // Commandes des tuiles de planète : de quoi dessiner un millier de tuiles dans chaque passe sans réallouer.
        constexpr std::uint64_t MinIndirectBufferSize = 128 * 1024;

        // Lumières envoyées au GPU au plus, les plus proches de la caméra parmi celles qui touchent son champ.
        // Chaque pixel les parcourt toutes : le coût croît avec leur nombre (voir SceneLights dans shaders/Mesh.slang).
        constexpr std::size_t MaxLights = 256;

        // Carte d'ombres : 2 x 2 cascades de 2048 texels de côté (64 Mo en profondeur 32 bits).
        constexpr std::uint32_t ShadowCascadeResolution = 2048;
        constexpr std::uint32_t ShadowMapResolution = 2 * ShadowCascadeResolution;
        // Lectures par pixel de la pénombre des ombres du soleil (recherche des obstacles, puis filtre) : 16 sur la
        // configuration recommandée, 8 sur le minimum (bord un peu plus bruité avant l'anticrénelage).
        constexpr std::uint32_t ShadowTaps = 16;
        constexpr std::uint32_t ShadowTapsMinimum = 8;
        // Relief au loin (2 cascades côte à côte) : 4096 texels sur la configuration recommandée (128 Mo), 2048 sur le
        // minimum (32 Mo), reconnu à l'absence de mesh shaders (GTX 1060, RX 5700). De 200 m à 3 km, un texel fait
        // environ 2 m en 4096 ; de 3 à 40 km, environ 25 m.
        constexpr std::uint32_t TerrainShadowResolution = 4096;
        constexpr std::uint32_t TerrainShadowResolutionMinimum = 2048;
        // Forêts au loin : de 180 m à la portée des arbres (5 km), une sphère d'environ 6 km de rayon : un texel fait
        // environ 3 m en 4096 (64 Mo), 6 m en 2048 (16 Mo) sur le minimum. La cime d'un arbre en couvre quelques-uns.
        constexpr std::uint32_t ForestShadowResolution = 4096;
        constexpr std::uint32_t ForestShadowResolutionMinimum = 2048;
        // Ombres des forêts : deux tranches côte à côte dans la carte, la première jusqu'à 1 km.
        constexpr std::uint32_t ForestShadowSlices = 2;
        constexpr float ForestShadowSplit = 1000.0f;
        // Une cascade du relief refaite au moins toutes les N images même immobile (tuiles arrivées), à tour de rôle.
        constexpr std::uint32_t TerrainRefreshFrames = 30;
        constexpr std::uint32_t TerrainRefreshFramesMinimum = 60;
        // Écart visé entre deux sommets du relief dans ses cartes d'ombre, en texels. À 2, une carte redessinée
        // comptait 3 à 3,6 millions de triangles de 2 à 4 texels (près de 2 ms sur une RX 7700 XT) ; à 4, quatre
        // fois moins, et le bord de l'ombre reste à quelques mètres près (6 m à 3 km, 86 m à 40 km).
        constexpr float TerrainShadowVertexTexels = 4.0f;
        // Même écart pour le sol des cascades proches, plus serré : ce sol est vu de près, une ombre trop grossière s'y
        // remarquerait (tache sur une bosse plus fine que l'écart). Sans lui, une tuile proche, découpée pour l'écran
        // (quelques centimètres entre deux sommets), était dessinée en pleine finesse dans la cascade de 60 à 200 m
        // (environ 20 cm par texel) : des triangles bien plus petits qu'un texel, que le GPU trace mal.
        constexpr float NearShadowVertexTexels = 2.0f;

        // `entity` est `ancestor` ou l'un de ses descendants.
        bool IsInside(const Scene& scene, Entity entity, Entity ancestor) {
            if (ancestor == NullEntity) {
                return false;
            }
            for (; entity != NullEntity; entity = scene.GetParent(entity)) {
                if (entity == ancestor) {
                    return true;
                }
            }
            return false;
        }

        std::array<float, 4> ToArray(const Math::Vector3f& v, float w = 0.0f) { return {v.x, v.y, v.z, w}; }

        bool InView(const Camera& camera, float aspect, const Math::Vector3f& center, float radius) {
            return ViewCone(camera, aspect).Contains(center, radius);
        }
    }

    std::expected<std::unique_ptr<MeshRenderer>, std::string> MeshRenderer::Create(RHI::Device& device, EnvironmentRenderer& environment,
                                                                                   ModelCache& models, RHI::Format colorFormat,
                                                                                   RHI::Format motionFormat, RHI::Format depthFormat) {
        static_assert(ReflectionProbes::MaxProbes == 4); // les emplacements FirstProbeSlot à + 3
        std::unique_ptr<MeshRenderer> renderer(new MeshRenderer(device));
        auto probes = ReflectionProbes::Create(device, environment);
        if (!probes) {
            return std::unexpected(probes.error());
        }
        renderer->m_probes = std::move(*probes);
        renderer->m_models = &models;
        if (device.HasRayTracing()) {
            renderer->m_rayTracing = std::make_unique<RayTracingScene>(device);
            auto ground = RayGround::Create(device);
            if (!ground) {
                return std::unexpected(ground.error());
            }
            renderer->m_rayGround = std::move(*ground);
        }
        auto planets = Planetology::PlanetRenderer::Create(device);
        if (!planets) {
            return std::unexpected(planets.error());
        }
        renderer->m_planets = std::move(*planets);
        renderer->m_rivers = std::make_unique<Planetology::RiverRenderer>(device);
        renderer->m_erosionTests = std::make_unique<Planetology::ErosionTestRenderer>(*renderer->m_models);
        auto vegetation = Planetology::VegetationRenderer::Create(device);
        if (!vegetation) {
            return std::unexpected(vegetation.error());
        }
        renderer->m_vegetation = std::move(*vegetation);
        auto impostors = TreeImpostors::Create(device, *renderer->m_models);
        if (!impostors) {
            return std::unexpected(impostors.error());
        }
        renderer->m_impostors = std::move(*impostors);
        constexpr std::array<std::uint32_t, Planetology::VegetationRenderer::ImpostorIndices> quad{0, 1, 2, 2, 1, 3};
        auto quadIndices = device.CreateBuffer({sizeof(quad), RHI::BufferUsage::Index}, quad.data());
        if (!quadIndices) {
            return std::unexpected(quadIndices.error());
        }
        renderer->m_impostorIndices = std::move(*quadIndices);
        auto occlusion = OcclusionCulling::Create(device);
        if (!occlusion) {
            return std::unexpected(occlusion.error());
        }
        renderer->m_occlusion = std::move(*occlusion);
        auto morphs = MorphTargets::Create(device);
        if (!morphs) {
            return std::unexpected(morphs.error());
        }
        renderer->m_morphs = std::move(*morphs);

        auto shadowMap = device.CreateRenderTarget(RHI::Format::D32Float, {ShadowMapResolution, ShadowMapResolution}, true);
        if (!shadowMap) {
            return std::unexpected(shadowMap.error());
        }
        renderer->m_shadowMap = std::move(*shadowMap);
        const bool recommended = device.HasMeshShaders();
        renderer->m_terrainShadowResolution = recommended ? TerrainShadowResolution : TerrainShadowResolutionMinimum;
        renderer->m_terrainRefreshFrames = recommended ? TerrainRefreshFrames : TerrainRefreshFramesMinimum;
        auto terrainShadowMap = device.CreateRenderTarget(RHI::Format::D32Float,
                                                          {2 * renderer->m_terrainShadowResolution, renderer->m_terrainShadowResolution}, true);
        if (!terrainShadowMap) {
            return std::unexpected(terrainShadowMap.error());
        }
        renderer->m_terrainShadowMap = std::move(*terrainShadowMap);
        const std::uint32_t forestResolution = recommended ? ForestShadowResolution : ForestShadowResolutionMinimum;
        auto forestShadowMap = device.CreateRenderTarget(RHI::Format::D32Float, {ForestShadowSlices * forestResolution, forestResolution}, true);
        if (!forestShadowMap) {
            return std::unexpected(forestShadowMap.error());
        }
        renderer->m_forestShadowMap = std::move(*forestShadowMap);
        auto shadowSampler = device.CreateSampler({.filter = RHI::Filter::Linear, .mipFilter = RHI::Filter::Nearest,
                                                   .address = RHI::AddressMode::ClampToEdge, .compare = true});
        if (!shadowSampler) {
            return std::unexpected(shadowSampler.error());
        }
        renderer->m_shadowSampler = std::move(*shadowSampler);
        auto shadowDepthSampler = device.CreateSampler({.filter = RHI::Filter::Nearest, .mipFilter = RHI::Filter::Nearest,
                                                        .address = RHI::AddressMode::ClampToEdge});
        if (!shadowDepthSampler) {
            return std::unexpected(shadowDepthSampler.error());
        }
        renderer->m_shadowDepthSampler = std::move(*shadowDepthSampler);
        renderer->m_shadowTaps = recommended ? ShadowTaps : ShadowTapsMinimum;

        // Les pixels et l'éclairage des modèles opaques (LightingRenderer, en compute) lisent les mêmes données.
        constexpr RHI::ShaderStage pixels = RHI::ShaderStage::Fragment | RHI::ShaderStage::Compute;
        constexpr RHI::ShaderStage both = RHI::ShaderStage::Vertex | pixels;
        constexpr std::array bindings{
            RHI::Binding{JointSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            RHI::Binding{DrawSlot, RHI::BindingType::StorageBuffer, both},
            RHI::Binding{FrameSlot, RHI::BindingType::StorageBuffer, both},
            RHI::Binding{ShadowMapSlot, RHI::BindingType::Texture, pixels},
            RHI::Binding{LightSlot, RHI::BindingType::StorageBuffer, pixels},
            RHI::Binding{EnvironmentSlot, RHI::BindingType::Texture, pixels},
            RHI::Binding{InstanceSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            // Lue aussi par pixel : la litière (Litter.slang) se pose dans le repère de son arbre.
            RHI::Binding{TreeSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex | RHI::ShaderStage::Fragment},
            RHI::Binding{AirRayleighSlot, RHI::BindingType::Texture, both}, // lue par sommet (sol, eau, arbres) et par pixel
            RHI::Binding{AirMieSlot, RHI::BindingType::Texture, both},
            RHI::Binding{PyramidSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            RHI::Binding{TileCommandSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            RHI::Binding{MeshTaskSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            RHI::Binding{MeshletStatSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            RHI::Binding{TerrainShadowMapSlot, RHI::BindingType::Texture, pixels},
            RHI::Binding{IrradianceSlot, RHI::BindingType::Texture, pixels},
            RHI::Binding{ShadowDepthSlot, RHI::BindingType::Texture, pixels},
            RHI::Binding{TerrainShadowDepthSlot, RHI::BindingType::Texture, pixels},
            RHI::Binding{ForestShadowMapSlot, RHI::BindingType::Texture, pixels},
            RHI::Binding{AtmosphereMultipleSlot, RHI::BindingType::Texture, both}, // marche de l'air hors des tables, ciel dans l'eau
            RHI::Binding{FirstProbeSlot + 0, RHI::BindingType::Texture, pixels},
            RHI::Binding{FirstProbeSlot + 1, RHI::BindingType::Texture, pixels},
            RHI::Binding{FirstProbeSlot + 2, RHI::BindingType::Texture, pixels},
            RHI::Binding{FirstProbeSlot + 3, RHI::BindingType::Texture, pixels},
            RHI::Binding{FirstWaveDisplacementSlot + 0, RHI::BindingType::Texture, both},
            RHI::Binding{FirstWaveDisplacementSlot + 1, RHI::BindingType::Texture, both},
            RHI::Binding{FirstWaveDisplacementSlot + 2, RHI::BindingType::Texture, both},
            RHI::Binding{FirstWaveSlopesSlot + 0, RHI::BindingType::Texture, pixels},
            RHI::Binding{FirstWaveSlopesSlot + 1, RHI::BindingType::Texture, pixels},
            RHI::Binding{FirstWaveSlopesSlot + 2, RHI::BindingType::Texture, pixels},
            RHI::Binding{TileBoxSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            RHI::Binding{MorphSlot, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
            // En dernier : absente sans ray tracing.
            RHI::Binding{SceneStructureSlot, RHI::BindingType::AccelerationStructure, pixels},
        };
        // La structure de la scène n'existe qu'avec le ray tracing (sinon, type de liaison inconnu du pilote).
        const std::span<const RHI::Binding> frameBindings = renderer->m_rayTracing ? std::span(bindings)
                                                                                    : std::span(bindings).first(bindings.size() - 1);
        auto layout = device.CreateBindGroupLayout({.bindings = frameBindings, .maxGroups = RHI::FramesInFlight});
        if (!layout) {
            return std::unexpected(layout.error());
        }
        renderer->m_frameLayout = std::move(*layout);
        // Vagues : 3 cascades ; 2 sur la configuration minimum (sans les vaguelettes de moins d'un mètre, rendues par la
        // rugosité).
        auto waves = Planetology::OceanWavesGpu::Create(device, recommended ? Planetology::OceanCascadeCount : 2u);
        if (!waves) {
            return std::unexpected(waves.error());
        }
        renderer->m_waves = std::move(*waves);
        auto waveSampler = device.CreateSampler({.address = RHI::AddressMode::Repeat, .anisotropy = 8.0f});
        if (!waveSampler) {
            return std::unexpected(waveSampler.error());
        }
        renderer->m_waveSampler = std::move(*waveSampler);
        for (std::uint32_t f = 0; f < RHI::FramesInFlight; ++f) {
            renderer->m_frameGroups[f] = device.CreateBindGroup(*renderer->m_frameLayout);
            if (!renderer->m_frameGroups[f]) {
                return std::unexpected("allocation des groupes de l'image");
            }
            if (!renderer->GrowBuffer(renderer->m_jointBuffers[f], f, JointSlot, MinJointBufferSize)
                || !renderer->GrowBuffer(renderer->m_drawBuffers[f], f, DrawSlot, MinDrawBufferSize)
                || !renderer->GrowBuffer(renderer->m_frameBuffers[f], f, FrameSlot, sizeof(FrameData))
                || !renderer->GrowBuffer(renderer->m_lightBuffers[f], f, LightSlot, MinLightBufferSize)
                || !renderer->GrowBuffer(renderer->m_instanceBuffers[f], f, InstanceSlot, MinInstanceBufferSize)) {
                return std::unexpected("création des buffers de l'image");
            }
            renderer->m_frameGroups[f]->SetBuffer(TileBoxSlot, renderer->m_planets->GetTiles().GetBoxes());
            renderer->m_frameGroups[f]->SetBuffer(MorphSlot, renderer->m_morphs->GetDeltas(f));
            renderer->m_frameGroups[f]->SetTexture(ShadowMapSlot, *renderer->m_shadowMap, *renderer->m_shadowSampler);
            renderer->m_frameGroups[f]->SetTexture(TerrainShadowMapSlot, *renderer->m_terrainShadowMap, *renderer->m_shadowSampler);
            renderer->m_frameGroups[f]->SetTexture(ShadowDepthSlot, *renderer->m_shadowMap, *renderer->m_shadowDepthSampler);
            renderer->m_frameGroups[f]->SetTexture(TerrainShadowDepthSlot, *renderer->m_terrainShadowMap, *renderer->m_shadowDepthSampler);
            renderer->m_frameGroups[f]->SetTexture(ForestShadowMapSlot, *renderer->m_forestShadowMap, *renderer->m_shadowSampler);
            renderer->m_frameGroups[f]->SetBuffer(TreeSlot, renderer->m_vegetation->GetInstances(f));
            // Sans troisième cascade, la deuxième une seconde fois (non lue : FrameData::waveOffsets[1].z).
            for (std::uint32_t c = 0; c < Planetology::OceanCascadeCount; ++c) {
                const std::uint32_t cascade = std::min(c, renderer->m_waves->GetCascadeCount() - 1);
                renderer->m_frameGroups[f]->SetTexture(FirstWaveDisplacementSlot + c, renderer->m_waves->GetDisplacement(cascade),
                                                       *renderer->m_waveSampler);
                renderer->m_frameGroups[f]->SetTexture(FirstWaveSlopesSlot + c, renderer->m_waves->GetSlopes(cascade),
                                                       *renderer->m_waveSampler);
            }
        }
        // Page de tuiles lue par les mesh shaders du sol et par l'herbe (mesh shaders ou sommets) : sommets, forme
        // parente, boîtes des paquets.
        constexpr std::array pageBindings{RHI::Binding{0, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
                                          RHI::Binding{1, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex},
                                          RHI::Binding{2, RHI::BindingType::StorageBuffer, RHI::ShaderStage::Vertex}};
        auto pageLayout = device.CreateBindGroupLayout({.bindings = pageBindings, .maxGroups = Planetology::PlanetTileCompute::MaxPages});
        if (!pageLayout) {
            return std::unexpected(pageLayout.error());
        }
        renderer->m_tileMeshLayout = std::move(*pageLayout);
        if (device.HasMeshShaders()) {
            // Page de modèles : sommets, paquets, leurs sommets et triangles (même forme, autre nombre de groupes).
            auto modelLayout = device.CreateBindGroupLayout({.bindings = pageBindings, .maxGroups = MaxModelMeshPages});
            if (!modelLayout) {
                return std::unexpected(modelLayout.error());
            }
            renderer->m_modelMeshLayout = std::move(*modelLayout);
            for (std::uint32_t f = 0; f < RHI::FramesInFlight; ++f) {
                auto stats = device.CreateBuffer({16, RHI::BufferUsage::Storage, RHI::MemoryType::Readback});
                if (!stats || !renderer->GrowBuffer(renderer->m_meshTaskBuffers[f], f, MeshTaskSlot, MinInstanceBufferSize)) {
                    return std::unexpected(!stats ? stats.error() : "création des tâches des mesh shaders");
                }
                renderer->m_meshletStatBuffers[f] = std::move(*stats);
                renderer->m_frameGroups[f]->SetBuffer(MeshletStatSlot, *renderer->m_meshletStatBuffers[f]);
            }
        }

        // Indices d'un groupe de brins d'herbe (chemin des sommets) : par brin, deux triangles par étage, un pour la
        // pointe, comme GrassTriangle (shaders/Grass.slang).
        {
            std::array<std::uint32_t, GrassClusterIndices> indices{};
            for (std::uint32_t blade = 0; blade < GrassClusterBlades; ++blade) {
                const std::uint32_t v = blade * GrassBladeVertices;
                std::uint32_t* out = indices.data() + blade * GrassBladeIndices;
                for (std::uint32_t level = 0; level < GrassVertexSegments; ++level) {
                    const std::uint32_t a = v + 2 * level;
                    if (level + 1 == GrassVertexSegments) {
                        *out++ = a;
                        *out++ = a + 1;
                        *out++ = a + 2;
                    } else {
                        for (const std::uint32_t index : {a, a + 1, a + 3, a, a + 3, a + 2}) {
                            *out++ = index;
                        }
                    }
                }
            }
            auto grassIndices = device.CreateBuffer({sizeof(indices), RHI::BufferUsage::Index, RHI::MemoryType::Upload});
            if (!grassIndices) {
                return std::unexpected(grassIndices.error());
            }
            (*grassIndices)->Write(indices.data(), sizeof(indices));
            renderer->m_grassIndices = std::move(*grassIndices);
        }
        if (auto pipelines = renderer->CreatePipelines(colorFormat, motionFormat, depthFormat); !pipelines) {
            return std::unexpected(pipelines.error());
        }
        return renderer;
    }

    std::expected<void, std::string> MeshRenderer::CreatePipelines(RHI::Format colorFormat, RHI::Format motionFormat, RHI::Format depthFormat) {
        // Troisième cible de la passe de la scène : la lumière du soleil à part, ombrée en rayons (RayShadowRenderer).
        const RHI::Format sunFormat = m_rayTracing ? SunFormat : RHI::Format::Undefined;
        // Flux 0 : ModelVertex pour tous. Flux 1 : os et poids (modèles animés) ou forme parente (tuiles de planète).
        const std::array staticBuffers{RHI::VertexBufferLayout{0, sizeof(ModelVertex)}};
        const std::array skinnedBuffers{RHI::VertexBufferLayout{0, sizeof(ModelVertex)},
                                        RHI::VertexBufferLayout{1, sizeof(ModelSkinVertex)}};
        const std::array planetBuffers{RHI::VertexBufferLayout{0, sizeof(Planetology::PackedTileVertex)}};
        const RHI::VertexAttribute position{0, 0, RHI::Format::RGB32Float, offsetof(ModelVertex, position)};
        const RHI::VertexAttribute normal{1, 0, RHI::Format::RGB32Float, offsetof(ModelVertex, normal)};
        const RHI::VertexAttribute uv{2, 0, RHI::Format::RG32Float, offsetof(ModelVertex, uv)};
        const RHI::VertexAttribute joints{3, 1, RHI::Format::RGBA16Uint, offsetof(ModelSkinVertex, joints)};
        const RHI::VertexAttribute weights{4, 1, RHI::Format::RGBA32Float, offsetof(ModelSkinVertex, weights)};
        // Sommets compacts des tuiles (shaders/TileVertex.slang), décodés par le shader : deux fois quatre mots.
        const RHI::VertexAttribute tileFirst{0, 0, RHI::Format::RGBA32Uint, 0};
        const RHI::VertexAttribute tileSecond{1, 0, RHI::Format::RGBA32Uint, 16};
        // Ombres : les normales ne sont pas lues (profondeur seule) ; les déclarer quand même fait avertir la
        // validation Vulkan (attribut non consommé, lu pour rien par le GPU).
        const std::array staticAttributes{position, normal, uv};
        const std::array staticShadow{position, uv};
        const std::array skinnedAttributes{position, normal, uv, joints, weights};
        const std::array skinnedShadow{position, uv, joints, weights};
        const std::array planetAttributes{tileFirst, tileSecond};
        const std::array planetShadow{tileFirst}; // position et glissement
        // L'eau fait sa normale et sa profondeur elle-même ; le second mot porte la surface d'un lac au-dessus du sommet.
        const std::array oceanAttributes{tileFirst, tileSecond};
        const std::array<const RHI::BindGroupLayout*, 3> layouts{&m_models->GetGroundLayout(), m_frameLayout.get(),
                                                                 &m_models->GetSceneLayout()};

        struct Kind
        {
            std::span<const RHI::VertexBufferLayout> buffers;
            std::span<const RHI::VertexAttribute> attributes;
            std::span<const RHI::VertexAttribute> shadowAttributes;
            const char* vertex;
            const char* shadowVertex;
            const char* fragment = "fragmentOpaque";
            const char* maskedFragment = "fragmentMain"; // seuil d'alpha
            bool motion = true; // le fragment écrit le mouvement propre (SV_Target1)
            // Modèles : variantes double face et à seuil d'alpha (le sol et l'eau des planètes n'en ont pas).
            bool materials = false;
            // Variantes transparentes (Pipelines::transparent, transparentBack) : ni les arbres ni le sol n'en dessinent,
            // et fragmentMain ne lit pas tout ce que sortent leurs programmes de sommets.
            bool transparent = true;
            // Programme de pixel presque vide pour la mesure (Pipelines::geometryOnly), ou aucun.
            const char* geometryFragment = nullptr;
            // Seuil d'alpha avec pré-passe de profondeur (Pipelines::depthMasked, ce programme de sommets) : les
            // pipelines à seuil n'éclairent ensuite que les pixels de même profondeur, sans l'écrire.
            const char* depthVertex = nullptr;
            // Opaques dans la passe « G-buffer » (modèles, arbres, sol : fragment, maskedFragment et geometryFragment
            // l'écrivent, la pré-passe des arbres y est aussi), éclairés ensuite par LightingRenderer ; sinon dans la
            // passe de la scène.
            bool gbuffer = false;
        };
        // Cibles de la passe « G-buffer » après l'image de la scène : mouvement, les trois textures du G-buffer, puis la
        // lumière du soleil à part (ray tracing), effacée sans être écrite.
        const auto setGBufferTargets = [&](RHI::PipelineDesc& desc) {
            desc.extraColors = {};
            desc.extraColors[0] = {motionFormat, true};
            desc.extraColors[1] = {LightingRenderer::BaseFormat, true};
            desc.extraColors[2] = {LightingRenderer::NormalFormat, true};
            desc.extraColors[3] = {LightingRenderer::SurfaceFormat, true};
            desc.extraColors[4] = {sunFormat, false};
        };
        const auto create = [&](std::unique_ptr<RHI::Pipeline>& pipeline, const RHI::PipelineDesc& desc) {
            auto created = m_device.CreatePipeline(desc);
            if (created) {
                pipeline = std::move(*created);
            }
            return created.has_value() ? std::expected<void, std::string>{} : std::unexpected(created.error());
        };
        const auto createAll = [&](Pipelines& pipelines, const Kind& kind) -> std::expected<void, std::string> {
            RHI::PipelineDesc desc;
            desc.shaderPath = ShaderPath("Mesh");
            desc.vertexBuffers = kind.buffers;
            desc.bindGroupLayouts = layouts;
            desc.pushConstantsSize = sizeof(DrawParams);
            desc.depthTest = true;
            desc.depthWrite = true;

            // Carte d'ombres : profondeur seule, la plus proche du soleil (0 côté soleil). Le décalage de profondeur
            // (selon la pente) évite qu'une surface s'ombre elle-même par endroits (« acné »), avec le décalage le
            // long de la normale fait à la lecture. Sans programme de pixel : rien à calculer par texel, sauf pour le
            // seuil d'alpha (feuillage), qui doit lire son image.
            desc.vertexEntryPoint = kind.shadowVertex;
            desc.vertexAttributes = kind.shadowAttributes;
            desc.fragmentEntryPoint = nullptr;
            desc.colorFormat = RHI::Format::Undefined;
            desc.depthFormat = RHI::Format::D32Float;
            desc.depthCompare = RHI::CompareOp::Less;
            desc.depthBiasConstant = 1.0f;
            desc.depthBiasSlope = 0.5f; // le reste par la pente du plan à la lecture (LocateShadow) ; à 1,5, l'ombre
                                        // d'une plaque à 5 cm du sol pâlissait dès la deuxième cascade
            desc.depthClamp = true; // obstacles jusqu'à ShadowFlattenDistance vers le soleil (CastsShadow)
            // Les deux faces : une coque ouverte ou un matériau double face fait aussi de l'ombre.
            desc.cullMode = RHI::CullMode::None;
            if (auto result = create(pipelines.shadowDoubleSided, desc); !result) {
                return result;
            }
            // Objet fermé, une face : seules celles tournées vers le soleil, les plus proches de lui, comptent. Vues
            // du soleil, elles tournent dans le sens inverse de celles vues de la caméra (profondeur vers le soleil
            // en 0, au lieu de 1 vers la caméra) : on élimine donc les faces « avant » de la convention du rendu.
            desc.cullMode = RHI::CullMode::Front;
            if (auto result = create(pipelines.shadow, desc); !result) {
                return result;
            }
            if (kind.materials) {
                desc.fragmentEntryPoint = "fragmentShadow";
                desc.cullMode = RHI::CullMode::None;
                if (auto result = create(pipelines.shadowMasked, desc); !result) {
                    return result;
                }
            }

            desc.vertexEntryPoint = kind.vertex;
            desc.vertexAttributes = kind.attributes;
            desc.fragmentEntryPoint = kind.fragment;
            desc.colorFormat = colorFormat;
            desc.extraColors[0].format = motionFormat;
            desc.extraColors[1].format = sunFormat;
            desc.depthFormat = depthFormat;
            desc.depthCompare = RHI::CompareOp::Greater; // reverse-Z
            desc.depthBiasConstant = 0.0f;
            desc.depthBiasSlope = 0.0f;
            desc.depthClamp = false;
            // scenePass : dessiné dans la passe de la scène (l'eau, mélangée, y est aussi), sinon dans celle des transparents.
            const auto createMain = [&](std::unique_ptr<RHI::Pipeline>& pipeline, RHI::CullMode cullMode, bool transparent,
                                        bool scenePass = true, RHI::BlendMode transparentBlend = RHI::BlendMode::Premultiplied) {
                desc.cullMode = cullMode;
                // Transparents : mélangés à ce qui est déjà dessiné, cachés par les opaques plus proches, mais sans
                // écrire la profondeur (un transparent ne doit pas masquer ce qui est derrière lui).
                desc.depthWrite = !transparent;
                desc.blend = transparent ? transparentBlend : RHI::BlendMode::Opaque;
                if (kind.gbuffer && !transparent) {
                    setGBufferTargets(desc);
                    return create(pipeline, desc);
                }
                desc.extraColors = {};
                desc.extraColors[0].format = motionFormat;
                // Transparents : le mouvement reste celui de ce qu'on voit à travers.
                desc.extraColors[0].write = kind.motion && !transparent;
                // Lumière du soleil à part (ray tracing) : écrite par les mêmes programmes que le mouvement ; l'eau,
                // mélangée, voile celle du fond (fragmentOcean). La passe des transparents n'a pas cette cible.
                desc.extraColors[1].format = scenePass ? sunFormat : RHI::Format::Undefined;
                desc.extraColors[1].write = transparent ? scenePass && sunFormat != RHI::Format::Undefined : kind.motion;
                desc.extraColors[1].blend = transparent;
                return create(pipeline, desc);
            };
            if (auto result = createMain(pipelines.opaque, RHI::CullMode::Back, false); !result) {
                return result;
            }
            if (kind.geometryFragment) {
                desc.fragmentEntryPoint = kind.geometryFragment;
                if (auto result = createMain(pipelines.geometryOnly, RHI::CullMode::Back, false); !result) {
                    return result;
                }
                desc.fragmentEntryPoint = kind.fragment;
            }
            if (!kind.materials) {
                if (!kind.transparent) {
                    return {};
                }
                // L'eau : vue d'en dessous (caméra sous la mer), ce sont les faces arrière de sa surface.
                if (auto result = createMain(pipelines.transparent, RHI::CullMode::Back, true); !result) {
                    return result;
                }
                return createMain(pipelines.transparentBack, RHI::CullMode::Front, true);
            }
            if (auto result = createMain(pipelines.opaqueDoubleSided, RHI::CullMode::None, false); !result) {
                return result;
            }
            if (kind.depthVertex) {
                // Pré-passe : profondeur seule, pixels non couverts jetés (couverture tramée comme la passe qui
                // éclaire, voir fragmentTreeDepth) ; mêmes attributs que les ombres.
                desc.vertexEntryPoint = kind.depthVertex;
                desc.vertexAttributes = kind.shadowAttributes;
                desc.fragmentEntryPoint = "fragmentTreeDepth";
                // Mêmes cibles que la passe où elle est dessinée (celles de createMain), aucune écrite :
                // fragmentTreeDepth n'écrit que la profondeur.
                desc.writeColor = false;
                for (RHI::ExtraColorTarget& extra : desc.extraColors) {
                    extra.write = false;
                    extra.blend = false;
                }
                desc.depthWrite = true;
                desc.blend = RHI::BlendMode::Opaque;
                // Profondeur écrite un peu plus loin (reverse-Z : plus petite) : rien ne garantit au bit près la même
                // profondeur depuis deux programmes de sommets, et la feuille éclairée ensuite, trouvée un peu plus
                // loin, était perdue par endroits (feuilles qui clignotent). Quelques unités de précision, plus selon
                // la pente (feuilles vues de profil) : invisible entre deux feuilles.
                desc.depthBiasConstant = -16.0f;
                desc.depthBiasSlope = -1.0f;
                desc.cullMode = RHI::CullMode::Back;
                if (auto result = create(pipelines.depthMasked, desc); !result) {
                    return result;
                }
                desc.cullMode = RHI::CullMode::None;
                if (auto result = create(pipelines.depthMaskedDoubleSided, desc); !result) {
                    return result;
                }
                desc.depthBiasConstant = 0.0f;
                desc.depthBiasSlope = 0.0f;
                desc.vertexEntryPoint = kind.vertex;
                desc.vertexAttributes = kind.attributes;
                desc.writeColor = true;
            }
            // Seuil d'alpha et transparents : le programme qui peut jeter des pixels. Après une pré-passe : la
            // profondeur est déjà écrite ; sans l'écrire à nouveau, les pixels cachés sont écartés avant le programme
            // malgré son seuil.
            desc.fragmentEntryPoint = kind.maskedFragment;
            const auto createMasked = [&](std::unique_ptr<RHI::Pipeline>& pipeline, RHI::CullMode cullMode) {
                if (!kind.depthVertex) {
                    return createMain(pipeline, cullMode, false);
                }
                desc.cullMode = cullMode;
                desc.depthWrite = false;
                // Plus proche ou égal à la profondeur de la pré-passe, écrite un peu plus loin exprès (voir plus haut).
                desc.depthCompare = RHI::CompareOp::GreaterOrEqual;
                desc.blend = RHI::BlendMode::Opaque;
                if (kind.gbuffer) {
                    setGBufferTargets(desc);
                } else {
                    desc.extraColors[0].write = kind.motion;
                    desc.extraColors[1].format = sunFormat;
                    desc.extraColors[1].write = kind.motion;
                    desc.extraColors[1].blend = false;
                }
                auto result = create(pipeline, desc);
                desc.depthCompare = RHI::CompareOp::Greater;
                return result;
            };
            if (auto result = createMasked(pipelines.masked, RHI::CullMode::Back); !result) {
                return result;
            }
            if (auto result = createMasked(pipelines.maskedDoubleSided, RHI::CullMode::None); !result) {
                return result;
            }
            if (!kind.transparent) {
                return {};
            }
            desc.fragmentEntryPoint = "fragmentTransparent";
            if (auto result = createMain(pipelines.transparent, RHI::CullMode::Back, true, false); !result) {
                return result;
            }
            if (auto result = createMain(pipelines.transparentBack, RHI::CullMode::Front, true, false); !result) {
                return result;
            }
            // Verre : sa seule sortie est la couleur (deux sources, une cible) ; la cible du mouvement reste sans écriture.
            desc.fragmentEntryPoint = "fragmentGlass";
            if (auto result = createMain(pipelines.glass, RHI::CullMode::Back, true, false, RHI::BlendMode::Transmission); !result) {
                return result;
            }
            return createMain(pipelines.glassBack, RHI::CullMode::Front, true, false, RHI::BlendMode::Transmission);
        };
        if (auto result = createAll(m_static, {staticBuffers, staticAttributes, staticShadow, "vertexMain", "vertexShadow",
                                               "fragmentGBuffer", "fragmentGBufferMasked", true, true, true, nullptr, nullptr, true});
            !result) {
            return result;
        }
        if (auto result = createAll(m_skinned, {skinnedBuffers, skinnedAttributes, skinnedShadow, "vertexSkinned", "vertexShadowSkinned",
                                                "fragmentGBuffer", "fragmentGBufferMasked", true, true, true, nullptr, nullptr, true});
            !result) {
            return result;
        }
        // Capture des sondes de reflets : la couleur seule, dans une face de texture cube (ReflectionProbes::Format),
        // sans mouvement ni lumière du soleil à part. Le ciel d'abord, sans profondeur (vertexProbeSky).
        const auto createProbe = [&](Pipelines& pipelines, std::span<const RHI::VertexBufferLayout> buffers,
                                     std::span<const RHI::VertexAttribute> attributes,
                                     const char* vertex) -> std::expected<void, std::string> {
            RHI::PipelineDesc desc;
            desc.shaderPath = ShaderPath("Mesh");
            desc.vertexBuffers = buffers;
            desc.vertexAttributes = attributes;
            desc.bindGroupLayouts = layouts;
            desc.pushConstantsSize = sizeof(DrawParams);
            desc.vertexEntryPoint = vertex;
            desc.fragmentEntryPoint = "fragmentProbe";
            desc.colorFormat = ReflectionProbes::Format;
            desc.depthFormat = RHI::Format::D32Float;
            desc.depthTest = true;
            desc.depthWrite = true;
            desc.depthCompare = RHI::CompareOp::Greater; // reverse-Z
            desc.cullMode = RHI::CullMode::Front;        // vue en miroir : ce sont les faces arrière
            if (auto result = create(pipelines.probe, desc); !result) {
                return result;
            }
            desc.cullMode = RHI::CullMode::None;
            return create(pipelines.probeDoubleSided, desc);
        };
        if (auto result = createProbe(m_static, staticBuffers, staticAttributes, "vertexProbe"); !result) {
            return result;
        }
        if (auto result = createProbe(m_skinned, skinnedBuffers, skinnedAttributes, "vertexProbeSkinned"); !result) {
            return result;
        }
        {
            RHI::PipelineDesc desc;
            desc.shaderPath = ShaderPath("Mesh");
            desc.bindGroupLayouts = layouts;
            desc.pushConstantsSize = sizeof(DrawParams);
            desc.vertexEntryPoint = "vertexProbeSky";
            desc.fragmentEntryPoint = "fragmentProbeSky";
            desc.colorFormat = ReflectionProbes::Format;
            desc.depthFormat = RHI::Format::D32Float; // celle de la passe, ni lue ni écrite
            if (auto result = create(m_probeSky, desc); !result) {
                return result;
            }
        }
        if (auto result = createAll(m_tree, {staticBuffers, staticAttributes, staticShadow, "vertexTree", "vertexTreeShadow",
                                             "fragmentTreeOpaque", "fragmentTree", true, true, false, nullptr, "vertexTreeDepth", true});
            !result) {
            return result;
        }
        // Imposteurs des arbres : capture des vues dans les deux atlas (TreeImpostors), puis dessin au loin, un carré
        // par arbre sans tampon de sommets. Les deux faces : le carré, tourné vers la caméra, et les feuilles capturées.
        {
            RHI::PipelineDesc desc;
            desc.shaderPath = ShaderPath("Mesh");
            desc.bindGroupLayouts = layouts;
            desc.pushConstantsSize = sizeof(DrawParams);
            desc.depthTest = true;
            desc.depthWrite = true;
            desc.depthCompare = RHI::CompareOp::Greater;
            desc.cullMode = RHI::CullMode::None;
            desc.vertexEntryPoint = "vertexImpostorBake";
            desc.fragmentEntryPoint = "fragmentImpostorBake";
            desc.vertexBuffers = staticBuffers;
            desc.vertexAttributes = staticAttributes;
            desc.colorFormat = TreeImpostors::ColorFormat;
            desc.extraColors[0].format = TreeImpostors::NormalFormat;
            desc.extraColors[0].write = true;
            desc.depthFormat = TreeImpostors::DepthFormat;
            if (auto result = create(m_impostorBake, desc); !result) {
                return result;
            }
            desc.vertexEntryPoint = "vertexImpostor";
            desc.fragmentEntryPoint = "fragmentImpostor";
            desc.vertexBuffers = {};
            desc.vertexAttributes = {};
            desc.colorFormat = colorFormat;
            setGBufferTargets(desc); // dans la passe « G-buffer », comme les arbres de près
            desc.depthFormat = depthFormat;
            if (auto result = create(m_impostor, desc); !result) {
                return result;
            }
            // Ombre des forêts : profondeur seule vue du soleil (0 côté soleil), décalée comme les autres ombres.
            desc.vertexEntryPoint = "vertexImpostorShadow";
            desc.fragmentEntryPoint = "fragmentImpostorShadow";
            desc.colorFormat = RHI::Format::Undefined;
            desc.extraColors = {};
            desc.depthFormat = RHI::Format::D32Float;
            desc.depthCompare = RHI::CompareOp::Less;
            desc.depthBiasConstant = 1.0f;
            desc.depthBiasSlope = 1.5f;
            if (auto result = create(m_impostorShadow, desc); !result) {
                return result;
            }
        }
        if (auto result = createAll(m_planet, {planetBuffers, planetAttributes, planetShadow, "vertexPlanet", "vertexShadowPlanet",
                                               "fragmentPlanet", "fragmentMain", true, false, false, "fragmentPlanetGeometry", nullptr, true});
            !result) {
            return result;
        }
        if (auto result = createAll(m_ocean, {planetBuffers, oceanAttributes, planetShadow, "vertexOcean", "vertexShadowPlanet",
                                              "fragmentOcean", "fragmentMain", false});
            !result) {
            return result;
        }
        // Sol en mesh shaders, si le GPU les a : comme m_planet.opaque et geometryOnly, plus le groupe 3. En cas d'échec
        // (pilote), le sol reste sur le chemin des sommets.
        if (m_device.HasMeshShaders()) {
            const std::array<const RHI::BindGroupLayout*, 4> meshLayouts{layouts[0], layouts[1], layouts[2], m_tileMeshLayout.get()};
            RHI::PipelineDesc mesh;
            // Groupes de 128 threads, ou de 64 si le pilote préfère moins (NVIDIA) : PlanetMeshSmall.slang.
            m_planetMeshThreads = m_device.GetMeshPreferredThreads() >= 128 ? 128u : 64u;
            mesh.shaderPath = ShaderPath(m_planetMeshThreads == 128 ? "PlanetMesh" : "PlanetMeshSmall");
            mesh.taskEntryPoint = "taskPlanet";
            mesh.meshEntryPoint = "meshPlanet";
            mesh.fragmentEntryPoint = "fragmentPlanet";
            mesh.bindGroupLayouts = meshLayouts;
            mesh.pushConstantsSize = sizeof(DrawParams);
            mesh.colorFormat = colorFormat;
            setGBufferTargets(mesh); // dans la passe « G-buffer », comme m_planet
            mesh.depthFormat = depthFormat;
            mesh.depthTest = true;
            mesh.depthWrite = true;
            mesh.depthCompare = RHI::CompareOp::Greater;
            mesh.cullMode = RHI::CullMode::Back;
            auto created = create(m_planetMesh, mesh);
            if (created) {
                mesh.fragmentEntryPoint = "fragmentPlanetGeometry";
                created = create(m_planetMeshGeometry, mesh);
            }
            if (created) {
                Log::Info("Sol des planètes : mesh shaders, groupes de {} threads (le pilote en préfère {})", m_planetMeshThreads,
                          m_device.GetMeshPreferredThreads());
            } else {
                Log::Warning("Sol des planètes : mesh shaders indisponibles ({}), chemin des sommets", created.error());
                m_planetMesh.reset();
                m_planetMeshGeometry.reset();
            }
        }
        // Herbe : mesh shaders si le GPU les a (GrassMesh.slang), sinon, ou si leur pipeline échoue, par les sommets
        // (Grass.slang). Les deux faces des brins, sans tampon de sommets : tout est lu dans la page de tuiles.
        {
            const std::array<const RHI::BindGroupLayout*, 4> grassLayouts{layouts[0], layouts[1], layouts[2], m_tileMeshLayout.get()};
            RHI::PipelineDesc grass;
            grass.fragmentEntryPoint = "fragmentGrass";
            grass.bindGroupLayouts = grassLayouts;
            grass.pushConstantsSize = sizeof(DrawParams);
            grass.colorFormat = colorFormat;
            setGBufferTargets(grass); // dans la passe « G-buffer », avec le sol
            grass.depthFormat = depthFormat;
            grass.depthTest = true;
            grass.depthWrite = true;
            grass.depthCompare = RHI::CompareOp::Greater;
            grass.cullMode = RHI::CullMode::None;
            if (m_device.HasMeshShaders()) {
                grass.shaderPath = ShaderPath("GrassMesh");
                grass.taskEntryPoint = "taskGrass";
                grass.meshEntryPoint = "meshGrass";
                auto created = create(m_grassMesh, grass);
                if (created) {
                    grass.fragmentEntryPoint = "fragmentGrassGeometry";
                    created = create(m_grassMeshGeometry, grass);
                    grass.fragmentEntryPoint = "fragmentGrass";
                }
                if (!created) {
                    Log::Warning("Herbe : mesh shaders indisponibles ({}), chemin des sommets", created.error());
                    m_grassMesh.reset();
                    m_grassMeshGeometry.reset();
                }
                grass.taskEntryPoint = nullptr;
                grass.meshEntryPoint = nullptr;
            }
            if (!m_grassMesh) {
                grass.shaderPath = ShaderPath("Grass");
                grass.vertexEntryPoint = "vertexGrass";
                if (auto result = create(m_grassVertex, grass); !result) {
                    return result;
                }
                grass.fragmentEntryPoint = "fragmentGrassGeometry";
                if (auto result = create(m_grassVertexGeometry, grass); !result) {
                    return result;
                }
            }
        }
        // Modèles fixes opaques en mesh shaders, si le GPU les a : comme m_static.opaque et ses variantes, plus le groupe
        // 3. En cas d'échec (pilote), les modèles restent sur le chemin des sommets.
        if (m_modelMeshLayout && m_models->HasMeshlets()) {
            const std::array<const RHI::BindGroupLayout*, 4> meshLayouts{layouts[0], layouts[1], layouts[2], m_modelMeshLayout.get()};
            RHI::PipelineDesc mesh;
            mesh.shaderPath = ShaderPath("ModelMesh");
            mesh.taskEntryPoint = "taskModel";
            mesh.meshEntryPoint = "meshModel";
            mesh.bindGroupLayouts = meshLayouts;
            mesh.pushConstantsSize = sizeof(DrawParams);
            mesh.colorFormat = colorFormat;
            setGBufferTargets(mesh); // dans la passe « G-buffer », comme m_static
            mesh.depthFormat = depthFormat;
            mesh.depthTest = true;
            mesh.depthWrite = true;
            mesh.depthCompare = RHI::CompareOp::Greater;
            const auto createMesh = [&](std::unique_ptr<RHI::Pipeline>& pipeline, const char* fragment, RHI::CullMode cullMode) {
                mesh.fragmentEntryPoint = fragment;
                mesh.cullMode = cullMode;
                return create(pipeline, mesh);
            };
            auto created = createMesh(m_modelMesh.opaque, "fragmentGBuffer", RHI::CullMode::Back);
            if (created) {
                created = createMesh(m_modelMesh.opaqueDoubleSided, "fragmentGBuffer", RHI::CullMode::None);
            }
            if (created) {
                created = createMesh(m_modelMesh.masked, "fragmentGBufferMasked", RHI::CullMode::Back);
            }
            if (created) {
                created = createMesh(m_modelMesh.maskedDoubleSided, "fragmentGBufferMasked", RHI::CullMode::None);
            }
            if (created) {
                Log::Info("Modèles : mesh shaders, paquets écartés par le GPU");
            } else {
                Log::Warning("Modèles : mesh shaders indisponibles ({}), chemin des sommets", created.error());
                m_modelMesh = {};
            }
        }
        return {};
    }

    // Avec le ray tracing, la variante *Rays du module : ombres du soleil en rayons (shaders/MeshRays.slang).
    std::filesystem::path MeshRenderer::ShaderPath(std::string_view name) const {
        return Platform::GetExecutableDirectory() / "shaders" / std::format("{}{}.spv", name, m_rayTracing ? "Rays" : "");
    }

    const RHI::Pipeline& MeshRenderer::ShadowPipeline(const Pipelines& pipelines, const GpuMaterial& material) {
        return material.alphaCutoff > 0.0f ? *pipelines.shadowMasked
             : material.doubleSided        ? *pipelines.shadowDoubleSided
                                           : *pipelines.shadow;
    }

    const RHI::Pipeline& MeshRenderer::OpaquePipeline(const Pipelines& pipelines, const GpuMaterial& material, bool fading) {
        if (material.alphaCutoff > 0.0f || fading) {
            return material.doubleSided ? *pipelines.maskedDoubleSided : *pipelines.masked;
        }
        return material.doubleSided ? *pipelines.opaqueDoubleSided : *pipelines.opaque;
    }

    const RHI::Pipeline& MeshRenderer::ModelMeshPipeline(const GpuMaterial& material, bool fading) const {
        if (material.alphaCutoff > 0.0f || fading) {
            return material.doubleSided ? *m_modelMesh.maskedDoubleSided : *m_modelMesh.masked;
        }
        return material.doubleSided ? *m_modelMesh.opaqueDoubleSided : *m_modelMesh.opaque;
    }

    const MeshRenderer::Pipelines& MeshRenderer::GetPipelines(const MeshDraw& draw) const {
        return draw.model->IsAnimated() ? m_skinned : m_static;
    }

    // Buffer de l'image f (emplacement `slot` du groupe 1) agrandi à size octets au moins, et son groupe mis à jour.
    // Appelé quand le GPU n'utilise plus cette image (après BeginFrame).
    bool MeshRenderer::GrowBuffer(std::unique_ptr<RHI::Buffer>& buffer, std::uint32_t f, std::uint32_t slot, std::uint64_t size) {
        if (buffer && buffer->GetSize() >= size) {
            return true;
        }
        auto grown = m_device.CreateBuffer({std::bit_ceil(size), RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
        if (!grown) {
            Log::Error("{}", grown.error());
            return false;
        }
        buffer = std::move(*grown);
        m_frameGroups[f]->SetBuffer(slot, *buffer);
        return true;
    }

    void MeshRenderer::Prepare(const Scene& scene, const Camera& camera, float aspect, Entity hidden, const SkyLighting& sky,
                               const TemporalView& temporal, const std::filesystem::path& assetsDirectory,
                               std::uint32_t frameIndex) {
        using Clock = std::chrono::steady_clock;
        const auto since = [](Clock::time_point start) {
            return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        };
        const Clock::time_point start = Clock::now();
        double groundMilliseconds = 0.0;
        m_prepareTimes.groundVisit = 0.0;
        m_models->Update();
        m_lodSeconds = std::chrono::duration<double>(start - m_start).count();
        m_lodPixelsPerMeter = m_viewHeight / (2.0f * std::tan(0.5f * camera.verticalFov)) / GetModelDetailPixels(m_modelDetail);
        // La lumière de contour est un effet, pas une lumière : la même à l'écran à toute exposition (réglée pour
        // l'exposition 1, le plein soleil), sinon elle éblouirait dans un intérieur ou dans le noir de l'espace.
        m_rimScale = 1.0f / std::max(sky.preExposure, 1.0e-6f);
        // Textures de l'environnement : les mêmes d'une image à l'autre (refaites sur place quand le ciel change).
        if (sky.environment && sky.irradiance && sky.environment != m_boundEnvironment[frameIndex]) {
            m_frameGroups[frameIndex]->SetTexture(EnvironmentSlot, *sky.environment, *sky.environmentSampler);
            m_frameGroups[frameIndex]->SetTexture(IrradianceSlot, *sky.irradiance, *sky.environmentSampler);
            m_boundEnvironment[frameIndex] = sky.environment;
        }
        if (sky.airRayleigh != m_boundAir[frameIndex]) {
            m_frameGroups[frameIndex]->SetTexture(AirRayleighSlot, *sky.airRayleigh, *sky.airSampler);
            m_frameGroups[frameIndex]->SetTexture(AirMieSlot, *sky.airMie, *sky.airSampler);
            m_boundAir[frameIndex] = sky.airRayleigh;
        }
        if (sky.atmosphereMultiple != m_boundMultiple[frameIndex]) {
            m_frameGroups[frameIndex]->SetTexture(AtmosphereMultipleSlot, *sky.atmosphereMultiple, *sky.airSampler);
            m_boundMultiple[frameIndex] = sky.atmosphereMultiple;
        }
        // La soustraction des positions se fait en double (secteurs compris) : le GPU ne voit que de petits nombres.
        scene.ComputeRelativeTransforms(camera.position, m_relativeTransforms);
        ClearDraws();
        m_morphs->Begin(frameIndex);
        m_drawData.clear();
        m_tileData.clear();
        m_riverData = NoRiverData;
        m_jointMatrices.clear();
        m_lights.clear();
        m_interiors.clear();
        m_probeList.clear();
        m_thrusters.clear();
        m_decals.clear();
        m_planetData.clear();
        m_hasClouds = false;
        m_cloudHeight = std::numeric_limits<float>::max();
        m_waveCandidate = {};
        ++m_preparedFrame;
        m_occlusionActive = m_occlusion->Begin(frameIndex, temporal.continuous, temporal.previousViewProjection);
        ReadMeshletStats(frameIndex);
        // Textures du sol : lues (sur un autre fil) seulement quand la scène a une planète.
        const bool planets = std::ranges::any_of(m_relativeTransforms, [&scene](const RelativeTransform& transform) {
            return scene.TryGet<PlanetComponent>(transform.entity) != nullptr;
        });
        m_groundGroup = planets ? m_ground.Get(m_device, *m_models, assetsDirectory) : nullptr;
        const ViewCone view(camera, aspect);
        // Avant les entités : celles qui ne sont ni en vue ni dans une ombre sont écartées dès maintenant.
        m_cascades = ComputeShadowCascades(camera, aspect, sky.toSun, ShadowCascadeResolution, ShadowDepthDistance);
        m_shadowReceivers = ShadowReceivers(camera, aspect, sky.toSun);
        ChooseShadowCascades(camera, sky.toSun);
        ChooseTerrainCascades(camera, aspect, sky.toSun);
        m_planets->BeginFrame(frameIndex);
        m_vegetation->BeginFrame(frameIndex);
        if (m_occlusionActive) {
            // Arbres cachés : testés dans la même pyramide que les entités et le sol.
            if (const OcclusionCulling::SourcePyramid pyramid = m_occlusion->GetSourcePyramid(); pyramid.buffer) {
                m_vegetation->SetOcclusion(pyramid, temporal.previousViewProjection, temporal.cameraDelta);
            }
        }
        m_vegetationComponent = nullptr;
        m_grass = {};
        // Trois temps : sur ce fil, ce qui touche un état partagé (planètes, lumières, modèles cherchés dans le cache) ;
        // puis, en parallèle, le calcul de chaque entité dessinée (sphère, champ, matrices), dans sa case ; enfin, sur
        // ce fil et dans l'ordre des entités, les poses (un seul évaluateur), les blocs et les listes de l'image.
        m_entityDraws.clear();
        for (const RelativeTransform& transform : m_relativeTransforms) {
            if (const auto* planet = scene.TryGet<PlanetComponent>(transform.entity)) {
                const Clock::time_point planetStart = Clock::now();
                AddPlanet(transform, *planet, scene.TryGet<CraterComponent>(transform.entity), scene.TryGet<ErosionComponent>(transform.entity),
                          scene.TryGet<RimLightComponent>(transform.entity),
                          scene.TryGet<CloudsComponent>(transform.entity), scene.TryGet<VegetationComponent>(transform.entity), view,
                          assetsDirectory, frameIndex);
                groundMilliseconds += since(planetStart);
            }
            if (const auto* light = scene.TryGet<LightComponent>(transform.entity)) {
                AddLight(camera, aspect, transform, *light);
            }
            if (const auto* thruster = scene.TryGet<ThrusterComponent>(transform.entity)) {
                AddThruster(scene, camera, aspect, transform, *thruster);
            }
            if (const auto* decal = scene.TryGet<DecalComponent>(transform.entity)) {
                m_decals.push_back({transform, decal});
            }
            if (const auto* interior = scene.TryGet<InteriorComponent>(transform.entity)) {
                // Distance de la caméra (l'origine) à la boîte : 0 dedans.
                const Math::Vector3f center(transform.position);
                const Math::Vector3f local = transform.rotation.Conjugate().Rotate(-center);
                const auto outside = [&](float value, float size, float scale) {
                    return std::max(std::abs(value) - 0.5f * size * std::abs(scale), 0.0f);
                };
                const Math::Vector3f gap{outside(local.x, interior->size.x, transform.scale.x),
                                         outside(local.y, interior->size.y, transform.scale.y),
                                         outside(local.z, interior->size.z, transform.scale.z)};
                m_interiors.push_back({transform, interior, Math::Length(gap)});
            }
            if (const auto* probe = scene.TryGet<ReflectionProbeComponent>(transform.entity)) {
                m_probeList.push_back({transform, probe, static_cast<float>(Math::Length(transform.position))});
            }
            EntityDraw draw{.transform = &transform};
            if (const auto* test = scene.TryGet<ErosionTestComponent>(transform.entity)) {
                draw.model = m_erosionTests->Find(transform.entity, *test, assetsDirectory);
                draw.automaticLod = false; // pas de niveaux simplifiés : les ravines resteraient de près
                draw.tint = {1.0f, 1.0f, 1.0f, 1.0f};
            } else if (const auto* screen = scene.TryGet<WorldScreenComponent>(transform.entity); screen && m_worldScreens) {
                draw.model = m_worldScreens->Find(transform.entity, *screen);
                draw.automaticLod = false; // deux triangles
                draw.tint = {1.0f, 1.0f, 1.0f, 1.0f};
                draw.worldScreen = true;
            } else if (const auto* renderer = scene.TryGet<MeshRendererComponent>(transform.entity)) {
                draw.model = renderer->mesh == MeshType::Sphere ? &m_models->GetSphere() : &m_models->GetCube();
                draw.tint = renderer->color;
                const float luminance = Photometry::FromNits(std::max(renderer->luminance, 0.0f));
                draw.emissive = {draw.tint.r * luminance, draw.tint.g * luminance, draw.tint.b * luminance};
                draw.metallic = std::clamp(renderer->metallic, 0.0f, 1.0f);
                draw.roughness = std::clamp(renderer->roughness, 0.0f, 1.0f);
            } else if (const auto* component = scene.TryGet<ModelComponent>(transform.entity);
                       component && component->visible && !component->model.empty() && !assetsDirectory.empty()) {
                draw.model = m_models->Find(assetsDirectory, component->model, component->materials);
                draw.morphs = component->morphs;
                if (component->followParent) {
                    const Entity parent = scene.GetParent(transform.entity);
                    const auto* body = parent != NullEntity ? scene.TryGet<ModelComponent>(parent) : nullptr;
                    if (body && !body->model.empty()) {
                        draw.poseModel = m_models->Find(assetsDirectory, body->model, body->materials);
                        draw.poseEntity = parent;
                        draw.poseMorphs = body->morphs;
                    }
                }
                if (!component->farModel.empty()) {
                    draw.farModel = m_models->Find(assetsDirectory, component->farModel);
                    draw.farDistance = component->farDistance;
                    if (!draw.model) {
                        std::swap(draw.model, draw.farModel); // complet pas encore chargé : la version lointaine, même de près
                    }
                }
                draw.automaticLod = component->automaticLod;
                draw.lodBias = component->lodBias;
                draw.forcedLod = component->forcedLod;
                draw.tint = component->tint;
                if (component->overrideMaterial) {
                    draw.materialOverride = true;
                    draw.metallic = std::clamp(component->metallic, 0.0f, 1.0f);
                    draw.roughness = std::clamp(component->roughness, 0.0f, 1.0f);
                }
            }
            if (!draw.model) {
                continue;
            }
            // Agrandi ici, une fois : chaque fil n'écrit ensuite que la case de son entité.
            const auto index = static_cast<std::size_t>(entt::to_entity(transform.entity));
            if (index >= m_previousWorld.size()) {
                m_previousWorld.resize(index + 1);
                m_previousFrame.resize(index + 1, 0);
                m_lodStates.resize(index + 1);
            }
            m_entityDraws.push_back(draw);
        }
        m_erosionTests->EndFrame();

        // Sondes de reflets : les plus proches de la caméra, et celle à capturer à cette image (ses objets voisins sont
        // gardés par ComputeEntity, même hors du champ).
        if (m_probeList.size() > ReflectionProbes::MaxProbes) {
            std::ranges::nth_element(m_probeList, m_probeList.begin() + ReflectionProbes::MaxProbes, {},
                                     &ReflectionProbes::Probe::distance);
            m_probeList.resize(ReflectionProbes::MaxProbes);
        }
        const double probeSeconds = std::chrono::duration<double>(Clock::now() - m_start).count();
        m_probes->Prepare(m_probeList, camera.position,
                          {sky.toSun, sky.sunColor, sky.ambient, sky.environmentSource}, m_models->GetLoadingCount() > 0,
                          probeSeconds);

        const auto computeEntities = [&](std::uint32_t begin, std::uint32_t end) {
            for (std::uint32_t i = begin; i < end; ++i) {
                ComputeEntity(scene, view, temporal, hidden, m_entityDraws[i]);
            }
        };
        const auto entityCount = static_cast<std::uint32_t>(m_entityDraws.size());
        // Par tranches de 64 : en dessous, lancer une tâche coûte autant que le calcul.
        if (m_jobs) {
            m_jobs->ParallelFor(entityCount, 64, computeEntities);
        } else {
            computeEntities(0, entityCount);
        }

        PoseModels(scene);
        // Formes : une case par entité gardée qui en a ; les mélanges à refaire sont choisis ici, enregistrés par
        // MorphModels.
        for (EntityDraw& draw : m_entityDraws) {
            if (draw.kept && draw.model->morphs) {
                draw.morphSlot = m_morphs->Use(draw.transform->entity, *draw.model, draw.poseMorphs, draw.morphs);
            }
        }
        if (m_morphs->End(frameIndex)) {
            m_frameGroups[frameIndex]->SetBuffer(MorphSlot, m_morphs->GetDeltas(frameIndex));
        }
        for (EntityDraw& draw : m_entityDraws) {
            if (!draw.kept) {
                continue;
            }
            const GpuModel& model = *draw.model;
            if (draw.worldScreen && draw.inView) {
                m_worldScreens->SetVisible(draw.transform->entity);
            }
            if (!model.skeleton.joints.empty()) {
                draw.data.normal[1][3] = std::bit_cast<float>(draw.firstJoint);
            }
            // Place de ses écarts moins son premier sommet : le shader y ajoute l'indice du sommet dans la page.
            if (draw.morphSlot != EntityDraw::NoMorph) {
                if (const std::optional<std::uint32_t> base = m_morphs->GetDeltaBase(draw.morphSlot, frameIndex)) {
                    draw.data.ground = {std::bit_cast<float>(*base - model.resources.firstVertex), 1.0f, 0.0f, 0.0f};
                }
            }
            m_drawData.push_back(draw.data);
            // Blocs d'un grand modèle : chacun écarté à part, du champ ici et des cascades au rangement des ombres.
            const auto firstCluster = static_cast<std::uint32_t>(m_clusters.size());
            for (const Math::Box3f& cluster : model.clusters) {
                const auto [clusterCenter, clusterRadius] = SphereOf(*draw.transform, cluster);
                m_clusters.push_back({clusterCenter, clusterRadius, draw.inView && view.Contains(clusterCenter, clusterRadius)});
            }
            MeshDraw added{draw.model, draw.tint, draw.emissive, draw.metallic, draw.roughness, draw.materialOverride,
                           draw.center, draw.radius, Math::Length(draw.center), draw.visible, draw.inView,
                           draw.uniformScale, firstCluster, false};
            added.lod = draw.lod;
            added.automaticLod = draw.automaticLod;
            added.scale = draw.scale;
            added.fade = draw.fade;
            added.clothed = draw.clothed;
            m_draws.push_back(added);
            // En fondu : le niveau qui part, dessiné une seconde fois sur les pixels que l'autre laisse.
            if (draw.fade > 0.0f) {
                m_drawData.back().surface[2] = draw.fade;
                added.lod = draw.fadeFrom;
                added.fade = -draw.fade;
                m_draws.push_back(added);
                DrawData leaving = m_drawData.back();
                leaving.surface[2] = -draw.fade;
                m_drawData.push_back(leaving);
            }
        }
        m_prepareTimes.entities = since(start) - groundMilliseconds;
        // Tuiles manquantes des planètes (calculées au début de l'image suivante, dessinées à partir d'elle).
        Clock::time_point partStart = Clock::now();
        m_planets->EndFrame(frameIndex, m_burstJobs);
        m_computedTiles += m_planets->GetScheduledTileCount();
        m_prepareTimes.ground = groundMilliseconds + since(partStart);
        m_prepareTimes.groundTiles = m_planets->GetWriteMilliseconds();
        partStart = Clock::now();
        PrepareVegetation(camera, aspect, assetsDirectory, frameIndex);
        m_prepareTimes.trees = since(partStart);
        partStart = Clock::now();
        if (!m_boundEnvironment[frameIndex]) {
            ClearDraws(); // pas de texture du ciel (mémoire épuisée) : rien plutôt qu'une lecture invalide
        }
        PrepareRayTracing(frameIndex);
        Upload(camera, aspect, sky, temporal, frameIndex);
        if (!BuildTileCommands(frameIndex)) {
            m_tileDraws.clear();
            m_tilePasses = {};
            m_grassBatches = {};
        }

        // Transparents de l'arrière vers l'avant : chacun se mélange à ce qui est derrière lui. Trié par entité (le
        // centre de sa boîte) : deux transparents qui s'entrecroisent peuvent se superposer dans le mauvais ordre.
        // Opaques : rangés en lots (BuildModelBatches). Hors champ : ombre seulement.
        m_transparent.clear();
        m_opaque.clear();
        for (std::uint32_t d = 0; d < m_draws.size(); ++d) {
            const GpuModel& model = *m_draws[d].model;
            if (!m_draws[d].visible || !m_draws[d].inView) {
                continue;
            }
            bool opaque = false;
            const std::vector<ModelPrimitive>& primitives = model.GetPrimitives(m_draws[d].lod);
            for (std::uint32_t p = 0; p < primitives.size(); ++p) {
                if (const ClusterDraw* cluster = FindCluster(m_draws[d], primitives[p]); cluster && !cluster->inView) {
                    continue;
                }
                if (IsTransparent(m_draws[d], model.materials[primitives[p].material])) {
                    // Un fondu ne tramerait pas les transparents : seuls ceux du niveau qui arrive.
                    if (m_draws[d].fade >= 0.0f) {
                        m_transparent.push_back({d, p});
                    }
                } else {
                    opaque = true;
                }
            }
            if (opaque) {
                m_opaque.push_back(d);
            }
        }
        // Stable : les primitives d'une même entité gardent l'ordre du fichier.
        std::stable_sort(m_transparent.begin(), m_transparent.end(), [this](const TransparentDraw& a, const TransparentDraw& b) {
            return m_draws[a.draw].distance > m_draws[b.draw].distance;
        });
        if (!BuildModelBatches(frameIndex)) {
            m_modelPasses = {};
        }
        m_prepareTimes.uploads = since(partStart);
    }

    // Ray tracing : toutes les entités gardées, en vue ou non (une hors du champ peut faire de l'ombre dedans).
    // Une entité teintée transparente laisse passer la lumière : pas de rayon arrêté par elle. Avec les reflets en
    // rayons, les tuiles du sol à moins de RayGroundRange (RayGround), vues des seuls reflets (RayMaskGround). Après
    // PrepareVegetation : les données des tuiles suivent alors toutes celles des entités (leur indice est connu).
    void MeshRenderer::PrepareRayTracing(std::uint32_t frameIndex) {
        m_rayShadowsActive = false;
        m_rayReflectionsActive = false;
        if (!m_rayTracing) {
            return;
        }
        m_rayTracing->Begin();
        for (std::uint32_t d = 0; d < m_draws.size(); ++d) {
            m_draws[d].traced = m_draws[d].tint.a >= 1.0f && m_draws[d].fade >= 0.0f
                             && m_rayTracing->Add(*m_draws[d].model, m_drawData[d].world, d);
        }
        if (m_rayGround) {
            m_rayGround->Begin(++m_rayFrame);
            const RHI::Buffer* indices = m_planets->GetIndices();
            if (m_rayTracedReflections && indices) {
                const auto firstTile = static_cast<std::uint32_t>(m_drawData.size());
                // De près à loin : quand les cases ou le budget de l'image manquent, ce sont les plus lointaines qui attendent.
                m_rayTiles.clear();
                for (std::uint32_t t = 0; t < m_tileDraws.size(); ++t) {
                    if (m_tileDraws[t].distance < RayGroundRange) {
                        m_rayTiles.push_back(t);
                    }
                }
                std::ranges::sort(m_rayTiles, {}, [this](std::uint32_t t) { return m_tileDraws[t].distance; });
                for (const std::uint32_t t : m_rayTiles) {
                    const TileDraw& tile = m_tileDraws[t];
                    const std::uint32_t entry = m_rayGround->Request(m_planets->GetTiles(), *indices, tile.tile, tile.firstIndex,
                                                                     tile.indexCount);
                    if (entry == RayGround::NoEntry) {
                        continue;
                    }
                    DrawData& data = m_tileData[tile.data];
                    if (m_rayTracing->AddStructure(m_rayGround->GetStructure(entry), m_rayGround->GetBuilt(entry), data.world,
                                                   (firstTile + tile.data) | RayGroundFlag, RayTracingScene::RayMaskGround)) {
                        // Lus au point touché (RayGroundHit dans Lighting.slang) : sa case et son premier indice.
                        data.tint[1] = std::bit_cast<float>(entry);
                        data.tint[2] = std::bit_cast<float>(tile.firstIndex);
                    }
                }
            }
        }
        const bool built = m_rayTracing->End(frameIndex);
        m_rayShadowsActive = built && m_rayTracedShadows;
        m_rayReflectionsActive = built && m_rayTracedReflections;
    }

    void MeshRenderer::BuildRayTracingModels(RHI::CommandList& commands, std::uint32_t frameIndex) {
        if (m_rayTracing) {
            if (m_rayGround) {
                m_rayGround->Copy(commands, m_planets->GetTiles()); // avant la construction de leurs structures
            }
            m_rayTracing->BuildBottomLevels(commands, frameIndex);
        }
    }

    void MeshRenderer::BuildRayTracingScene(RHI::CommandList& commands, std::uint32_t frameIndex) {
        if (m_rayTracing) {
            m_rayTracing->BuildTopLevel(commands, frameIndex);
        }
    }

    // Niveau de détail de l'entité : le plus léger dont l'écart au modèle complet reste sous l'écart toléré à l'écran
    // (ModelDetail), vu de `distance` (au bord de sa sphère). Un changement de niveau passe par un fondu de
    // LodFadeSeconds ; un autre ne commence qu'à la fin du précédent, sauf vers un niveau plus fin (sans fondu). Sur un
    // fil de travail : n'écrit que la case de l'entité.
    void MeshRenderer::SelectLod(std::size_t entity, float distance, EntityDraw& draw) {
        const GpuModel& model = *draw.model;
        draw.lod = 0;
        draw.fade = 0.0f;
        const std::uint32_t count = draw.automaticLod ? model.GetLodCount() : 1u;
        LodState& state = m_lodStates[entity];
        if (draw.forcedLod >= 0) { // visualiseur de modèles : ce niveau, sans fondu
            draw.lod = std::min(static_cast<std::uint32_t>(draw.forcedLod), model.GetLodCount() - 1);
            state = {&model, m_preparedFrame, draw.lod, draw.lod};
            return;
        }
        if (count <= 1) {
            state = {&model, m_preparedFrame};
            return;
        }
        // Pixels d'un écart d'un mètre du modèle, divisés par l'écart toléré.
        const float pixels = m_lodPixelsPerMeter * draw.scale * std::max(draw.lodBias, 0.01f) / std::max(distance, 1.0e-3f);
        const auto fits = [&](std::uint32_t level, float tolerance) { return model.lods[level - 1].error * pixels <= tolerance; };
        std::uint32_t target = 0;
        while (target + 1 < count && fits(target + 1, 1.0f)) {
            ++target;
        }
        if (state.model != &model || state.frame + 1 != m_preparedFrame || state.level >= count) {
            state = {&model, m_preparedFrame, target, target};
        } else if (target < state.level && !fits(state.level, LodSnapPixels)) {
            // Bien trop grossier pour sa distance (caméra arrivée vite ou déplacée d'un coup) : le niveau juste tout
            // de suite, sans attendre ni fondre, plutôt que des facettes visibles pendant le fondu.
            state = {&model, m_preparedFrame, target, target};
        } else {
            if (target > state.level) {
                std::uint32_t level = state.level;
                while (level < target && fits(level + 1, LodHysteresis)) {
                    ++level;
                }
                target = level;
            }
            const bool fading = state.previous != state.level && m_lodSeconds - state.fadeStart < LodFadeSeconds;
            if (target != state.level && !fading) {
                state.previous = state.level;
                state.level = target;
                state.fadeStart = m_lodSeconds;
            } else if (target < state.level) {
                // Plus fin pendant un fondu (caméra qui arrive vite) : tout de suite, sans fondu. Attendre la fin du
                // fondu, puis en refaire un, gardait 0,6 s un niveau trop grossier : facettes des sphères.
                state.previous = state.level = target;
            } else if (fading && state.previous > state.level && !fits(state.previous, LodSnapPixels)) {
                state.previous = state.level; // le niveau qui part est devenu bien trop grossier : retiré
            }
            state.frame = m_preparedFrame;
        }
        draw.lod = state.level;
        const double progress = (m_lodSeconds - state.fadeStart) / LodFadeSeconds;
        if (state.previous != state.level && progress < 1.0) {
            draw.fadeFrom = state.previous;
            draw.fade = std::max(static_cast<float>(progress), 1.0e-3f);
        }
    }

    // Niveau de l'ombre d'une entité dans une cascade : le plus léger dont l'écart reste sous un demi-texel de la
    // carte, sans descendre sous celui qu'on voit (une ombre plus fine que l'objet ne se remarquerait pas).
    std::uint32_t MeshRenderer::ShadowLod(const MeshDraw& draw, std::size_t cascade) const {
        const GpuModel& model = *draw.model;
        if (!draw.automaticLod) {
            return 0;
        }
        const float tolerance = 0.5f * m_cascades[cascade].texelSize / std::max(draw.scale, 1.0e-6f);
        std::uint32_t level = draw.lod;
        while (level < model.lods.size() && model.lods[level].error <= tolerance) {
            ++level;
        }
        return level;
    }

    std::uint32_t MeshRenderer::ProbeLod(const MeshDraw& draw, const Math::Vector3f& capture) const {
        const GpuModel& model = *draw.model;
        if (!draw.automaticLod) {
            return 0;
        }
        // Comme SelectLod, écart d'au plus un pixel, mais dans une face de la sonde (90°) : Size / 2 pixels pour un
        // mètre à un mètre.
        const float distance = std::max(Math::Length(draw.center - capture) - draw.radius, 1.0e-3f);
        const float pixels = 0.5f * static_cast<float>(ReflectionProbes::Size) * draw.scale / distance;
        std::uint32_t level = 0;
        while (level < model.lods.size() && model.lods[level].error * pixels <= 1.0f) {
            ++level;
        }
        return level;
    }

    std::pair<Math::Vector3f, float> MeshRenderer::SphereOf(const RelativeTransform& transform, const Math::Box3f& box) {
        const Math::Vector3f center = box.GetCenter();
        const Math::Vector3f half = box.GetSize() * 0.5f;
        const Math::Vector3f scaledHalf{half.x * std::abs(transform.scale.x), half.y * std::abs(transform.scale.y),
                                        half.z * std::abs(transform.scale.z)};
        const Math::Vector3f scaledCenter{center.x * transform.scale.x, center.y * transform.scale.y, center.z * transform.scale.z};
        return {Math::Vector3f(transform.position) + transform.rotation.Rotate(scaledCenter), Math::Length(scaledHalf)};
    }

    // Sur un fil de travail : ne lit que la scène et l'état fixé avant (cascades, caméra), et n'écrit que `draw` et la
    // case de son entité dans m_previousWorld.
    void MeshRenderer::ComputeEntity(const Scene& scene, const ViewCone& view, const TemporalView& temporal, Entity hidden,
                                     EntityDraw& draw) {
        const RelativeTransform& transform = *draw.transform;
        draw.kept = false;
        // Celle de tout le modèle (un modèle animé peut sortir de sa boîte : ombre coupée au pire).
        const auto [relativeCenter, radius] = SphereOf(transform, draw.model->bounds);
        // Loin du modèle (de sa sphère, pas de son centre : une station de 4 km), sa version allégée. Même place et
        // même taille : la sphère du modèle complet sert aux deux.
        if (draw.farModel && Math::Length(relativeCenter) - radius > draw.farDistance) {
            draw.model = draw.farModel;
        }
        // Un modèle animé peut sortir de sa boîte de repos (bras levés) : marge pour ne pas l'écarter trop tôt.
        draw.inView = view.Contains(relativeCenter, draw.model->IsAnimated() ? 1.5f * radius : radius);
        // Ni en vue ni dans une ombre : rien à dessiner, ni pose à calculer (personnage loin derrière la caméra).
        const std::optional<Math::Vector3f> capture = m_probes->GetCapture();
        const bool captured = capture && Math::Length(relativeCenter - *capture) < ReflectionProbes::CaptureRange + radius;
        // Reflets en rayons : un objet hors du champ (derrière la caméra, sur le côté) se voit dans un miroir. Gardé
        // dans la structure jusqu'à RayReflectionRange ; sinon il apparaissait et disparaissait en tournant la caméra.
        // Pas les animés : ils ne sont pas encore dans les rayons, et leur pose coûte.
        const bool reflected = m_rayTracing && m_rayTracedReflections && !draw.model->IsAnimated()
                            && Math::Length(relativeCenter) - radius < RayReflectionRange;
        if (!draw.inView && !captured && !reflected && !CastsAnyShadow(relativeCenter, radius)) {
            return;
        }
        draw.kept = true;
        draw.center = relativeCenter;
        draw.radius = radius;
        draw.scale = std::max({std::abs(transform.scale.x), std::abs(transform.scale.y), std::abs(transform.scale.z)});
        SelectLod(static_cast<std::size_t>(entt::to_entity(transform.entity)), Math::Length(relativeCenter) - radius, draw);
        const Math::Matrix4f world = Math::Matrix4f::Translation(Math::Vector3f(transform.position))
                                   * transform.rotation.ToMatrix()
                                   * Math::Matrix4f::Scale(transform.scale);
        // Normales : rotation x inverse de l'échelle (une échelle non uniforme penche les normales).
        // Échelle nulle (objet aplati) : un grand nombre plutôt qu'une division par zéro.
        const auto inverse = [](float scale) { return std::abs(scale) > 1.0e-12f ? 1.0f / scale : 1.0e12f; };
        const Math::Vector3f x = transform.rotation.Rotate(Math::Vector3f{inverse(transform.scale.x), 0.0f, 0.0f});
        const Math::Vector3f y = transform.rotation.Rotate(Math::Vector3f{0.0f, inverse(transform.scale.y), 0.0f});
        const Math::Vector3f z = transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, inverse(transform.scale.z)});
        // Lumière de contour : celle de l'entité ou du plus proche parent qui en a une (tout un vaisseau).
        std::array<float, 4> rim{};
        for (Entity owner = transform.entity; owner != NullEntity; owner = scene.GetParent(owner)) {
            if (const auto* component = scene.TryGet<RimLightComponent>(owner)) {
                if (component->intensity > 0.0f) {
                    const float intensity = component->intensity * m_rimScale;
                    rim = {component->color.r * intensity, component->color.g * intensity, component->color.b * intensity,
                           std::max(component->sharpness, 0.5f)};
                }
                break;
            }
        }
        // Où était l'entité à l'image précédente, vue de l'ancienne caméra : sa matrice d'alors si elle était déjà
        // là, sinon la même place dans le monde (immobile).
        const auto index = static_cast<std::size_t>(entt::to_entity(transform.entity));
        const bool moved = temporal.continuous && m_previousFrame[index] + 1 == m_preparedFrame;
        const Math::Matrix4f previous = moved ? m_previousWorld[index] : Math::Matrix4f::Translation(temporal.cameraDelta) * world;
        m_previousWorld[index] = world;
        m_previousFrame[index] = m_preparedFrame;
        // normal[0][3] : primitive « Sphère », normale exacte au pixel (Mesh.slang). normal[1][3] : premier os, posé
        // ensuite avec la pose (sur un seul fil). normal[2][3] : case du modèle dans la table des reflets en rayons
        // (bits d'un entier, GpuModelResources::rayModel).
        const float sphere = draw.model == &m_models->GetSphere() ? 1.0f : 0.0f;
        const float rayModel = std::bit_cast<float>(draw.model->resources.rayModel);
        draw.data = {world,
                     {{{x.x, x.y, x.z, sphere}, {y.x, y.y, y.z, 0.0f}, {z.x, z.y, z.z, rayModel}}},
                     rim, {}, previous,
                     {draw.tint.r, draw.tint.g, draw.tint.b, draw.tint.a},
                     {draw.emissive.r, draw.emissive.g, draw.emissive.b, draw.materialOverride ? 1.0f : 0.0f},
                     {draw.metallic, draw.roughness, 0.0f, InsideAmount(transform, draw.model->bounds)}};
        const float smallest = std::min({transform.scale.x, transform.scale.y, transform.scale.z});
        const float largest = std::max({transform.scale.x, transform.scale.y, transform.scale.z});
        draw.uniformScale = smallest > 0.0f && largest <= smallest * 1.001f;
        draw.visible = !IsInside(scene, transform.entity, hidden);
    }

    // Vagues de la mer retenue par AddPlanet (la plus proche) : réglages envoyés s'ils ont changé, plan qui suit la
    // caméra, et ce que les shaders de l'eau en lisent (FrameData::waveOrigin et suivants).
    void MeshRenderer::PrepareWaves() {
        m_wavePlanetIndex = -1;
        m_wavesSeen = false;
        m_waveFrame = {};
        m_waveFrame[0][3] = -1.0f;
        const WaveCandidate& wave = m_waveCandidate;
        if (wave.entity == NullEntity || !m_waves->SetSettings(wave.settings)) {
            m_wavePlanet = NullEntity;
            m_waveMargin = 0.0f;
            return;
        }
        if (wave.entity != m_wavePlanet) {
            m_wavePlane.Reset();
            m_wavePlanet = wave.entity;
        }
        m_wavePlane.Follow(wave.camera, wave.sea);
        if (!m_wavePlane.IsValid()) {
            return;
        }
        m_wavePlanetIndex = wave.index;
        m_wavesSeen = wave.seen;
        // Crêtes à 4 écarts types (bien plus haut que la hauteur significative), poussées sur le côté par les crêtes pointues.
        m_waveMargin = 4.0f * m_waves->GetHeightDeviation() * (1.0f + wave.settings.choppiness);
        // L'ancrage relatif à la caméra, calculé en double : quelques mètres sous elle au lieu de milliers de km.
        const Math::Vector3f origin(wave.center + wave.rotation.Rotate(m_wavePlane.GetAnchor()));
        const Math::Vector3f east(wave.rotation.Rotate(m_wavePlane.GetEast()));
        const Math::Vector3f north(wave.rotation.Rotate(m_wavePlane.GetNorth()));
        m_waveFrame[0] = ToArray(origin, static_cast<float>(wave.index));
        m_waveFrame[1] = ToArray(east, WaveDisplacementRange);
        m_waveFrame[2] = ToArray(north, WaveNormalRange);
        // Place de l'ancrage dans chaque cascade, en fraction de sa longueur : le modulo en double garde le float précis.
        std::array<float, 6> fractions{};
        for (std::uint32_t c = 0; c < Planetology::OceanCascadeCount; ++c) {
            for (std::uint32_t axis = 0; axis < 2; ++axis) {
                const double turns = m_wavePlane.GetOffset()[axis] / double{Planetology::OceanCascadeLengths[c]};
                fractions[c * 2 + axis] = static_cast<float>(turns - std::floor(turns));
            }
        }
        m_waveFrame[3] = {fractions[0], fractions[1], fractions[2], fractions[3]};
        m_waveFrame[4] = {fractions[4], fractions[5], static_cast<float>(m_waves->GetCascadeCount()), 0.0f};
    }

    // Caméra sous la mer retenue par AddPlanet (sa sphère, sans les vagues : la ligne de flottaison n'est pas encore
    // suivie) : ce que l'eau voile et absorbe (FrameData::waterUp et suivants, AirTo et fragmentOcean).
    void MeshRenderer::PrepareUnderwater(float ambient) {
        m_underwaterFrame = {};
        const WaveCandidate& sea = m_waveCandidate;
        const double depth = sea.entity == NullEntity ? 0.0 : sea.sea - Math::Length(sea.camera);
        m_underwater = depth > 0.0;
        if (!m_underwater) {
            return;
        }
        // Absorption par canal : la couleur la plus forte de la teinte s'éteint à 5 % (exp(-3)) à la distance de
        // visibilité, les autres jusqu'à trois fois plus vite (le rouge disparaît en premier dans l'eau de mer).
        const float clarity = std::max(sea.clarity, 0.5f);
        const float strongest = std::max({sea.tint.r, sea.tint.g, sea.tint.b, 1.0e-3f});
        const auto absorb = [&](float tint) { return 3.0f / clarity * (1.0f + 2.0f * (1.0f - std::clamp(tint / strongest, 0.0f, 1.0f))); };
        const Math::Vector3f up(sea.rotation.Rotate(Math::Normalize(sea.camera)));
        m_underwaterFrame[0] = ToArray(up, static_cast<float>(depth));
        m_underwaterFrame[1] = {absorb(sea.tint.r), absorb(sea.tint.g), absorb(sea.tint.b), static_cast<float>(sea.sea)};
        m_underwaterFrame[2] = {sea.color.r, sea.color.g, sea.color.b, ambient * 0.05f};
    }

    void MeshRenderer::SimulateOcean(RHI::CommandList& commands) {
        if (!HasOceanWaves()) {
            m_waves->Prepare(commands); // une fois, scène sans mer visible au départ
            return;
        }
        const double time = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
        const float seconds = m_waveTime >= 0.0 ? static_cast<float>(time - m_waveTime) : 0.0f;
        m_waveTime = time;
        m_waves->Update(commands, time, seconds);
    }

    // Tuiles de la planète à dessiner, relatives à la caméra : leur centre est calculé en double (PlanetRenderer), le
    // GPU ne voit que des sommets proches de ce centre.
    void MeshRenderer::AddPlanet(const RelativeTransform& transform, const PlanetComponent& planet, const CraterComponent* craters,
                                 const ErosionComponent* erosion, const RimLightComponent* rim,
                                 const CloudsComponent* clouds, const VegetationComponent* vegetation, const ViewCone& view,
                                 const std::filesystem::path& assetsDirectory, std::uint32_t frameIndex) {
        m_planetTiles.clear();
        m_plains.clear();
        static const Planetology::VegetationSet NoBiomes;
        const Planetology::VegetationSet& biomes = vegetation && !assetsDirectory.empty()
                                                       ? m_vegetationLibrary.Get(assetsDirectory, *vegetation) : NoBiomes;
        // Arbres sur la première planète qui en a. Le niveau des plaines vient de la forme connue de la planète : à la
        // première image (ou quand elle change), pas d'arbres avant la suivante.
        const Planetology::Terrain* known = m_planets->FindTerrain(transform.entity);
        const bool trees = vegetation && !m_vegetationComponent && known;
        // Hors du champ, les tuiles qui portent une ombre dans une carte : une montagne derrière la caméra, soleil dans le
        // dos, assombrit la vallée devant elle, seulement aux images où la carte est redessinée (les visiter à chaque
        // image doublait la préparation du rendu). Pas plus fines que deux texels de leur carte.
        const Planetology::PlanetRenderer::ViewTest castsShadow = [this](const Math::Vector3f& center, float radius) {
            for (std::size_t pass = 2; pass < TilePassCount; ++pass) {
                if (TileCastsShadow(center, radius, pass)) {
                    return true;
                }
            }
            return false;
        };
        const Planetology::PlanetRenderer::ShadowSpacing shadowSpacing = [this](double distance) {
            const std::size_t t = distance < static_cast<double>(TerrainShadowCascadeEnds[0]) ? 0 : 1;
            return static_cast<double>(TerrainShadowVertexTexels * m_terrainCascades[t].texelSize);
        };
        // Portée de la planète (réglage artistique) multipliée par la distance choisie par le joueur.
        const float rangeScale = GetVegetationDistanceScale(m_vegetationDistance);
        const auto visitStart = std::chrono::steady_clock::now();
        m_planets->Collect(transform.entity, planet, craters, erosion, transform.position, transform.rotation,
                           [&view](const Math::Vector3f& center, float radius) { return view.Contains(center, radius); },
                           m_planetTiles, trees ? &m_plains : nullptr, trees ? Planetology::VegetationRenderer::GetPlainLevel(*known) : 0u,
                           trees ? static_cast<double>(vegetation->range * rangeScale) : 0.0, &castsShadow, &shadowSpacing);
        m_prepareTimes.groundVisit += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - visitStart).count();
        bool grass = false;
        if (const Planetology::Terrain* terrain = m_planets->FindTerrain(transform.entity); trees && terrain == known) {
            m_vegetationComponent = vegetation;
            m_vegetation->SetPlanet(transform.entity, *terrain, planet, *vegetation, biomes, transform.rotation, m_plains, rangeScale);
            // L'herbe de la même planète. Sans mesh shaders, moins dense et moins loin (environ 10 fois moins de brins).
            const bool vertexPath = m_grassMesh == nullptr;
            m_grass = {.density = std::clamp(vegetation->grassDensity, 0.0f, 400.0f) * (vertexPath ? GrassVertexDensity : 1.0f),
                       .height = std::clamp(vegetation->grassHeight, 0.02f, 3.0f),
                       .width = std::clamp(vegetation->grassWidth, 0.005f, 0.3f),
                       .range = std::clamp(vegetation->grassRange, 0.0f, 300.0f) * (vertexPath ? GrassVertexRange : 1.0f),
                       .wind = std::clamp(vegetation->grassWind, 0.0f, 1.0f),
                       .flowers = std::clamp(vegetation->grassFlowers, 0.0f, 0.3f)};
            grass = m_grass.density > 0.0f && m_grass.range > 1.0f;
        }
        const Math::Matrix4f rotation = transform.rotation.ToMatrix();
        const Math::Vector3f x = transform.rotation.Rotate(Math::Vector3f{1.0f, 0.0f, 0.0f});
        const Math::Vector3f y = transform.rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f});
        const Math::Vector3f z = transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f});
        // Même sans tuile visible (regard vers le ciel), la planète entre dans m_planetData : ses nuages, leur ombre
        // et son contour en dépendent.
        // Son sol, lu par fragmentPlanet ; sans zones, roche partout.
        const float roughness = std::clamp(planet.roughness, 0.0f, 1.0f);
        // Avec les textures du sol, la teinte de chaque matière à la place de sa couleur.
        const auto material = [&](const Math::LinearColor& color, const Math::LinearColor& tint, float materialRoughness) {
            if (m_groundGroup) {
                return std::array{tint.r, tint.g, tint.b, materialRoughness};
            }
            return planet.zones ? std::array{color.r, color.g, color.b, materialRoughness}
                                : std::array{planet.color.r, planet.color.g, planet.color.b, roughness};
        };
        const std::uint32_t index = static_cast<std::uint32_t>(std::min(m_planetData.size(), MaxPlanets - 1));
        const bool added = m_planetData.size() < MaxPlanets;
        if (added) {
            m_planetData.push_back({{std::max(planet.radius, 1.0f), planet.relief, planet.snowLevel * 0.01f * planet.relief, 0.0f},
                                    material(planet.color, planet.rockTint, roughness),
                                    material(planet.grassColor, planet.grassTint, 0.95f),
                                    material(planet.sandColor, planet.sandTint, 0.9f),
                                    material(planet.snowColor, planet.snowTint, 0.55f),
                                    {planet.waterColor.r, planet.waterColor.g, planet.waterColor.b, 0.0f},
                                    material(planet.soilColor, planet.soilTint, 0.95f),
                                    {planet.temperature, planet.poleTemperature, std::clamp(planet.humidity, 0.0f, 1.0f),
                                     m_groundGroup ? 1.0f : 0.0f},
                                    {planet.seaLevel * 0.01f * planet.relief, std::max(planet.beachHeight, 0.0f), planet.zones ? 0.0f : 1.0f,
                                     std::clamp(planet.lithologyTint, 0.0f, 1.0f)}});
            // Portée de l'herbe : le sol y montre de la terre sous les brins (PlanetColor).
            m_planetData[index].shape[3] = grass ? m_grass.range : 0.0f;
            // Strates de la roche (RockStrata dans Mesh.slang) ; pas sur les planètes sans zones (lunes : régolithe).
            if (planet.zones && planet.strata > 0.0f) {
                m_planetData[index].strata = {std::min(planet.strata, 1.0f), std::max(planet.strataThickness, 0.2f),
                                              std::max(planet.strataFolds, 0.0f), 0.0f};
            }
            m_planetData[index].rocks = {planet.rockLine * 0.01f * planet.relief, Planetology::GetRockCosine(planet),
                                         std::clamp(planet.litter, 0.0f, 2.0f), std::clamp(planet.dryGround, 0.0f, 2.0f)};
            // Textures du sol à plusieurs échelles : la plus petite en puissance de 2 (de 1 à 8 m), pour que ses
            // quatre tailles (x1 à x64) divisent GroundPeriod un nombre pair de fois (pavage sans couture entre tuiles).
            const float groundScale = std::exp2(std::round(std::log2(std::clamp(planet.groundScale, 1.0f, 8.0f))));
            const float scaleDistance = std::clamp(planet.groundScaleDistance, 5.0f, 500.0f);
            m_planetData[index].ground = {groundScale, scaleDistance,
                                          std::max(planet.groundAverageDistance, 2.0f * scaleDistance),
                                          std::clamp(planet.groundMacroTint, 0.0f, 2.0f)};
            // Lumière de contour sur les corps sans air seulement : une atmosphère dessine déjà son halo vu de l'espace
            // (ciel et air du sol, diffusion multiple), un contour ajouté le doublait et brillait aussi côté nuit.
            // Effacée sous 5 % du rayon : au sol, presque tout le terrain est vu de biais et la prenait en plein.
            if (rim && rim->intensity > 0.0f && planet.atmosphere <= 0.0f) {
                const double radius = std::max(static_cast<double>(planet.radius), 1.0);
                const double rimStart = 0.05 * radius;
                const double above = Math::Length(transform.position) - radius;
                const double rimFade = std::clamp((above - rimStart) / rimStart, 0.0, 1.0);
                const float intensity = rim->intensity * m_rimScale * static_cast<float>(rimFade * rimFade * (3.0 - 2.0 * rimFade));
                if (intensity > 0.0f) {
                    m_planetData[index].rim = {rim->color.r * intensity, rim->color.g * intensity, rim->color.b * intensity,
                                               std::max(rim->sharpness, 0.5f)};
                }
            }
            // Lumière qu'elle renvoie sur les vaisseaux et les lunes (PlanetBounce dans Mesh.slang). Le soleil caché
            // derrière son sol le plus bas : jamais d'ombre de trop sur une plaine au couchant.
            const double lowest = std::max(static_cast<double>(planet.radius) - planet.relief
                                               - Planetology::GetCraterDepth(planet, craters, erosion), 1.0);
            const Math::LinearColor albedo = Planetology::GetSpaceAlbedo(planet, clouds);
            m_planetData[index].body = {static_cast<float>(transform.position.x), static_cast<float>(transform.position.y),
                                        static_cast<float>(transform.position.z), static_cast<float>(lowest)};
            m_planetData[index].light = {albedo.r, albedo.g, albedo.b,
                                         planet.atmosphere > 0.0f ? std::max(planet.atmosphereHeight, 100.0f) : 0.0f};
            m_planetData[index].shallowWater = {planet.shallowWaterColor.r, planet.shallowWaterColor.g, planet.shallowWaterColor.b,
                                                std::max(planet.shallowWaterDepth, 0.5f)};
            m_planetData[index].dry = {planet.dryClimate ? 1.0f : 0.0f, planet.frostTemperature, 0.0f, 0.0f};
            // Climat sec : pas d'arbres (GetSowSettings), donc pas de forêts sur le sol au loin non plus.
            if (vegetation && !biomes.biomes.empty() && !planet.dryClimate) {
                // Les forêts sur le sol à partir de la moitié de la portée, entières à la portée, où les arbres
                // finissent de rapetisser (voir computeCull) : elles prennent leur relais au loin. Selon les biomes ;
                // elles s'arrêtent sur les pentes trop raides pour toutes les espèces.
                float slope = 0.0f;
                for (const Planetology::VegetationSet::Species& species : biomes.species) {
                    slope = std::max(slope, species.maxSlope);
                }
                const auto count = std::min<std::size_t>(biomes.biomes.size(), Planetology::VegetationSet::MaxBiomes);
                m_planetData[index].forest = {static_cast<float>(count), 1.0f, std::cos(slope * (std::numbers::pi_v<float> / 180.0f)),
                                              std::max(0.5f * vegetation->range * rangeScale, 1.0f)};
                std::copy_n(biomes.biomes.begin(), count, m_planetData[index].biomes.begin());
            }
            if (clouds) {
                AddClouds(m_planetData[index], transform, planet, *clouds);
                const Planetology::PlanetGpu& layer = m_planetData[index];
                if (layer.clouds[3] > 0.0f) {
                    m_hasClouds = true;
                    const Math::Vector3d center{layer.clouds[0], layer.clouds[1], layer.clouds[2]};
                    const double height = Math::Length(center) - static_cast<double>(layer.clouds[3]) - layer.cloudColor[3];
                    m_cloudHeight = std::min(m_cloudHeight, static_cast<float>(height));
                }
            }
        }
        // Surface de l'océan : sur les tuiles qui descendent sous le niveau de la mer.
        const double seaRadius = Planetology::PlanetRenderer::GetSeaRadius(planet);
        const bool ocean = added && planet.ocean;
        if (ocean) {
            m_planetData[index].water[3] = static_cast<float>(seaRadius);
            // Vagues sur la mer la plus proche de la caméra (au-dessus ou au-dessous de sa surface).
            const Math::Vector3d camera = transform.rotation.Conjugate().Rotate(-transform.position);
            const double height = std::abs(Math::Length(camera) - seaRadius);
            if (m_waveCandidate.entity == NullEntity || height < m_waveCandidate.height) {
                m_waveCandidate = {.entity = transform.entity, .height = height, .camera = camera, .center = transform.position,
                                   .rotation = transform.rotation, .sea = seaRadius, .index = static_cast<int>(index),
                                   .settings = {.windSpeed = std::clamp(planet.waveWind, 0.5f, 40.0f),
                                                .windDirection = planet.waveDirection,
                                                .fetch = std::clamp(planet.waveFetch, 1.0f, 2000.0f) * 1000.0f,
                                                .spread = std::clamp(planet.waveSpread, 0.2f, 4.0f),
                                                .choppiness = std::clamp(planet.waveChoppiness, 0.0f, 2.0f),
                                                .seed = std::bit_cast<std::uint32_t>(planet.seed)},
                                   .clarity = planet.waterClarity, .tint = planet.waterTint, .color = planet.waterColor};
            }
        }
        // Ce que les vagues soulèvent au-dessus de la mer : celles de l'image d'avant (une seule mer en a).
        const float waveMargin = transform.entity == m_wavePlanet ? m_waveMargin : 0.0f;
        // Une tuile de mer dans le champ, à moins de WaveNormalRange : seule portée où les shaders lisent les vagues
        // simulées (le déplacement s'arrête avant, à WaveDisplacementRange).
        bool seaSeen = false;
        for (const Planetology::PlanetRenderer::Tile& tile : m_planetTiles) {
            const Math::Vector3f center(tile.center);
            // Centre de la tuile dans le repère de la planète : où fragmentPlanet lit l'altitude et le bruit.
            const Math::Vector3f local(tile.local);
            // Le même modulo GroundPeriod, calculé en double : les textures du sol restent nettes et sans couture
            // d'une tuile à l'autre, même à des centaines de kilomètres du centre.
            const auto wrap = [](double value) { return static_cast<float>(value - GroundPeriod * std::floor(value / GroundPeriod)); };
            // Eau : mêmes données (vertexOcean pose la tuile sur la sphère de la mer) ; sa sphère englobante grandit de ce
            // que l'eau dépasse du fond.
            // Champ, cascades et ordre de près à loin : par la sphère englobante, pas par le point de référence.
            const Math::Vector3f sphere(tile.sphere);
            // Lacs : tile.lake, la plus haute surface d'un lac au-dessus d'un sommet (vertexOcean les pose aussi).
            const bool sea = ocean && tile.lowest < seaRadius;
            const bool lake = added && tile.lake > 0.0f;
            const float above = std::max(sea ? static_cast<float>(seaRadius - tile.lowest) + waveMargin : 0.0f, lake ? tile.lake : 0.0f);
            const bool water = (sea || lake) && view.Contains(sphere, tile.radius + above);
            seaSeen = seaSeen || (sea && water && !tile.shadowOnly && Math::Length(sphere) - tile.radius - above < WaveNormalRange);
            // Herbe : sur les tuiles à sa portée jusqu'à GrassMaxTileEdge, glissement vers leur parente compris (le pied
            // des brins le suit, ReadGrassPosition) ; un quart de tuile avec les mesh shaders (taskGrass ne garde que ses
            // carrés), la tuile entière seulement par les sommets. Une tuile plus grossière encore à portée (ses filles
            // pas encore calculées) n'en a pas : des kilomètres carrés de brins.
            const float distance = Math::Length(sphere) - tile.radius;
            const bool whole = tile.indexCount == 4 * Planetology::TileQuarterIndices;
            const bool grassTile = grass && !tile.shadowOnly && (whole || m_grassMesh) && tile.edge <= GrassMaxTileEdge
                                && distance < m_grass.range;
            m_tileDraws.push_back({tile.tile, static_cast<std::uint32_t>(m_tileData.size()), sphere, tile.radius, tile.edge,
                                   distance, water, tile.firstIndex, tile.indexCount, tile.shadowOnly, grassTile});
            m_tileData.push_back({Math::Matrix4f::Translation(center) * rotation,
                                  // normal[1].w : écart entre deux sommets (m), le niveau des textures des vagues
                                  // qu'ils peuvent suivre sans crénelage (vertexOcean).
                                  {{{x.x, x.y, x.z, tile.morphStart},
                                    {y.x, y.y, y.z, static_cast<float>(tile.edge) / static_cast<float>(Planetology::TileQuads)},
                                    {z.x, z.y, z.z, tile.morphScale}}},
                                  {local.x, local.y, local.z, std::bit_cast<float>(index)},
                                  {wrap(tile.local.x), wrap(tile.local.y), wrap(tile.local.z),
                                   // Altitude du centre en double : un float à des milliers de km du centre ne garde
                                   // que 0,5 m, trop peu pour des strates de 1 m (StrataCoordinate).
                                   static_cast<float>(Math::Length(tile.local) - static_cast<double>(planet.radius))},
                                  // tint.x : profondeur des jupes, que l'eau remonte au bord (vertexOcean).
                                  TileBoxColumns(tile.tile), {tile.skirt, 0.0f, 0.0f, 0.0f}, {}, {}});
        }
        // Mer retenue pour les vagues : celle-ci, si une autre plus proche ne la remplace pas ensuite.
        if (ocean && m_waveCandidate.entity == transform.entity) {
            m_waveCandidate.seen = seaSeen;
        }
        // Eau des rivières : un ruban autour de la caméra, posé comme une tuile (point de référence relatif à la
        // caméra calculé en double, sans glissement).
        if (added && m_riverData == NoRiverData) {
            const Math::Vector3d camera = transform.rotation.Conjugate().Rotate(-transform.position);
            m_rivers->Update(frameIndex, m_planets->FindTerrain(transform.entity), camera, ocean ? seaRadius : 0.0);
            if (m_rivers->GetIndexCount(frameIndex) > 0) {
                const Math::Vector3d origin = m_rivers->GetOrigin(frameIndex);
                const Math::Vector3f center(transform.position + transform.rotation.Rotate(origin));
                const Math::Vector3f local(origin);
                m_riverData = static_cast<std::uint32_t>(m_tileData.size());
                m_tileData.push_back({Math::Matrix4f::Translation(center) * rotation,
                                      // normal[0].w, normal[2].w : pas de glissement (PlanetMorph nul) ; normal[1].w :
                                      // l'écart des sommets du ruban, pour les vaguelettes.
                                      {{{x.x, x.y, x.z, 1.0e30f}, {y.x, y.y, y.z, 4.0f}, {z.x, z.y, z.z, 0.0f}}},
                                      {local.x, local.y, local.z, std::bit_cast<float>(index)},
                                      {},
                                      TileBoxColumns(NoTileCase, Planetology::FloatTileBox), {}, {}, {}});
            }
        }
    }

    // Lumière de l'entité, si sa portée touche le champ de la caméra. Un spot éclaire vers le -z de l'entité.
    // Arbres de la planète retenue par AddPlanet : leurs modèles et une entité neutre (lue par MeshColor), puis les
    // plaines à semer et à trier par le GPU.
    void MeshRenderer::PrepareVegetation(const Camera& camera, float aspect, const std::filesystem::path& assetsDirectory,
                                         std::uint32_t frameIndex) {
        // Les trois modèles de chaque espèce des biomes de la planète.
        m_treeModels.clear();
        if (m_vegetationComponent && !assetsDirectory.empty()) {
            for (const Planetology::VegetationSet::Species& species : m_vegetationLibrary.Get(assetsDirectory, *m_vegetationComponent).species) {
                Planetology::VegetationRenderer::Models models;
                models.near = m_models->Find(assetsDirectory, species.models.model);
                models.middle = m_models->Find(assetsDirectory, species.models.lodModel);
                models.far = m_models->Find(assetsDirectory, species.models.farModel);
                // Modèles animés (os) : pas lus par vertexTree.
                for (const GpuModel* model : {models.near, models.middle, models.far}) {
                    if (model && model->IsAnimated()) {
                        models = {};
                    }
                }
                // Imposteur, tiré du modèle détaillé : capturé à sa première demande. Une plante n'en a pas (computeCull
                // ne la garde pas au loin).
                models.impostor = models.near && !species.plant ? m_impostors->Find(*models.near) : 0u;
                models.litter = species.litter.empty() ? nullptr : m_models->Find(assetsDirectory, species.litter);
                m_treeModels.push_back(models);
            }
        }
        m_impostors->EndFrame(frameIndex);
        // Ombres des forêts au loin : du dernier dixième de la dernière cascade proche (où elle s'efface) à la portée.
        m_forestShadows = false;
        if (m_vegetationComponent && !m_treeModels.empty()) {
            const float rangeScale = GetVegetationDistanceScale(m_vegetationDistance);
            m_forestStart = 0.9f * ShadowCascadeEnds[ShadowCascadeCount - 1];
            m_forestEnd = m_vegetationComponent->range * rangeScale;
            if (m_forestEnd > m_forestStart) {
                // Deux cartes centrées sur la caméra, choisies par la distance (comme le relief) : elles ne dépendent
                // pas du regard, l'ombre d'un endroit ne change plus en tournant la tête. Une seule jusqu'à 5 km
                // donnait des texels de 3 m, où l'ombre d'un conifère se perdait ; la première, 1 km, en a de 0,5 m.
                m_forestSplit = std::min(ForestShadowSplit, m_forestEnd);
                const auto resolution = m_forestShadowMap->GetExtent().height;
                const std::array<float, ForestShadowSlices> radii{m_forestSplit, m_forestEnd};
                for (std::size_t s = 0; s < ForestShadowSlices; ++s) {
                    m_forestCascades[s] = ComputeShadowAround(camera, m_shadowReceivers.GetToSun(), radii[s], resolution,
                                                              ForestShadowCasterDistance);
                }
                m_forestShadows = true;
            }
        }
        const float tanY = std::tan(0.5f * camera.verticalFov);
        m_vegetation->EndFrame(frameIndex, {camera.GetForward(), camera.GetRight(), camera.GetUp(), tanY * aspect, tanY}, m_cascades, m_shadowReceivers, m_treeModels);
        // surface.zw : éclairage du feuillage (ShadeFoliage), du composant.
        const VegetationComponent leaves = m_vegetationComponent ? *m_vegetationComponent : VegetationComponent{};
        m_treeDraw = static_cast<std::uint32_t>(m_drawData.size());
        m_drawData.push_back({Math::Matrix4f::Identity(), {{{1.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f, 0.0f}}},
                              {}, {}, Math::Matrix4f::Identity(), {1.0f, 1.0f, 1.0f, 1.0f}, {},
                              {1.0f, 1.0f, std::clamp(leaves.leafWrap, 0.0f, 1.0f), std::clamp(leaves.leafTransmission, 0.0f, 1.0f)}});
    }

    void MeshRenderer::AddLight(const Camera& camera, float aspect, const RelativeTransform& transform, const LightComponent& light) {
        const Math::Vector3f position(transform.position);
        if (light.range <= 0.0f || light.lumens <= 0.0f || !InView(camera, aspect, position, light.range)) {
            return;
        }
        // Très loin pour sa portée, elle n'éclaire que quelques pixels : ignorée (plafonniers d'une station vue de
        // l'espace).
        constexpr float FarRanges = 30.0f;
        if (Math::Length(position) > FarRanges * light.range) {
            return;
        }
        // Intensité : l'éclairement à 1 m (shaders/Mesh.slang le divise par le carré de la distance).
        const float intensity = Photometry::FromLumens(light.lumens);
        const Math::Vector3f color{light.color.r * intensity, light.color.g * intensity, light.color.b * intensity};
        LightData data{ToArray(position, light.range), ToArray(color, light.type == LightType::Spot ? 1.0f : 0.0f), {}, {}};
        if (light.type == LightType::Spot) {
            constexpr float RadiansPerDegree = std::numbers::pi_v<float> / 180.0f;
            const float half = 0.5f * std::clamp(light.angle, 1.0f, 179.0f) * RadiansPerDegree;
            const float outer = std::cos(half);
            const float inner = std::cos(half * (1.0f - std::clamp(light.softness, 0.0f, 1.0f)));
            data.direction = ToArray(Math::Normalize(transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f})), outer);
            data.spot = {1.0f / std::max(inner - outer, 1.0e-4f), 0.0f, 0.0f, 0.0f};
        }
        m_lights.push_back({data, Math::Length(position)});
    }

    // Réacteur : sa flamme (ThrusterRenderer) et la lueur qu'elle jette, une lumière ponctuelle au premier quart de
    // la flamme, d'autant plus forte et plus loin que la poussée est grande. Sur un vaisseau, la poussée de ses
    // moteurs ; sans vaisseau, ou dans l'éditeur jeu arrêté (SetThrusterPreview), toujours à fond.
    void MeshRenderer::AddThruster(const Scene& scene, const Camera& camera, float aspect, const RelativeTransform& transform,
                                   const ThrusterComponent& thruster) {
        float throttle = 1.0f;
        if (const Entity ship = scene.GetShip(transform.entity); ship != NullEntity && !m_thrusterPreview) {
            throttle = std::clamp(scene.Get<ShipComponent>(ship).throttle, 0.0f, 1.0f);
        }
        const float idle = std::clamp(thruster.idle, 0.0f, 1.0f);
        const float shown = idle + (1.0f - idle) * throttle;
        if (shown <= 0.0f) {
            return;
        }
        m_thrusters.push_back({transform, &thruster, shown});
        if (thruster.lightLumens <= 0.0f) {
            return;
        }
        const Math::Vector3f box = ThrusterRenderer::GetBox(thruster, shown);
        RelativeTransform glow = transform;
        glow.position += Math::Vector3d(transform.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 0.25f * box.z * transform.scale.z}));
        const LightComponent light{.type = LightType::Point,
                                   .color = thruster.color,
                                   .lumens = thruster.lightLumens * shown,
                                   .range = 2.0f * std::max(box.x, box.y) + 2.0f * box.z};
        AddLight(camera, aspect, glow, light);
    }

    bool MeshRenderer::IsTransparent(const MeshDraw& draw, const GpuMaterial& material) {
        return material.blend || draw.tint.a < 1.0f;
    }

    // Pose d'un modèle animé, d'après les animations pondérées de son AnimatorComponent ; sans lui, la pose de repos.
    // Les animations venues des fichiers du graphe sont celles que la simulation a lues (rien n'est lu ici).
    void MeshRenderer::Pose(const GpuModel& model, const Scene& scene, Entity entity) {
        const auto* animator = scene.TryGet<AnimatorComponent>(entity);
        const auto* component = scene.TryGet<ModelComponent>(entity);
        const AnimationSet* set = m_animations && animator && component ? m_animations->FindAnimationSet(component->model, animator->graph)
                                                                        : nullptr;
        Animator::Pose(m_poseEvaluator, model.skeleton, set, animator);
    }

    void MeshRenderer::PoseModels(const Scene& scene) {
        m_posedBodies.clear();
        m_bodyNodes.clear();
        const auto keepJoints = [&](EntityDraw& draw) {
            draw.firstJoint = static_cast<std::uint32_t>(m_jointMatrices.size());
            const std::span<const Math::Matrix4f> joints = m_poseEvaluator.GetJointMatrices();
            m_jointMatrices.insert(m_jointMatrices.end(), joints.begin(), joints.end());
        };
        const auto follows = [](const EntityDraw& draw) { return draw.poseModel && !draw.poseModel->skeleton.nodes.empty(); };
        // Corps d'abord : une pose chacun, gardée pour les vêtements qui la suivent.
        for (EntityDraw& draw : m_entityDraws) {
            if (draw.kept && !draw.model->skeleton.joints.empty() && !follows(draw)) {
                Pose(*draw.model, scene, draw.transform->entity);
                keepJoints(draw);
                KeepBodyPose(*draw.model, draw.transform->entity);
                draw.clothed = HideCoveredJoints(scene, *draw.model, draw.transform->entity, draw.firstJoint);
            }
        }
        for (EntityDraw& draw : m_entityDraws) {
            if (draw.kept && !draw.model->skeleton.joints.empty() && follows(draw)) {
                const std::span<const Math::Matrix4f> body = BodyPose(*draw.poseModel, scene, draw.poseEntity);
                m_poseEvaluator.Follow(draw.model->skeleton, MatchedNodes(*draw.model, *draw.poseModel), body);
                keepJoints(draw);
            }
        }
    }

    bool MeshRenderer::HideCoveredJoints(const Scene& scene, const GpuModel& body, Entity entity, std::uint32_t firstJoint) {
        // Zones couvertes : celles des vêtements visibles parmi les enfants (peu d'enfants sur un personnage).
        std::uint32_t covered = 0;
        for (Entity child = scene.GetRegistry().get<HierarchyComponent>(entity).firstChild; child != NullEntity;
             child = scene.GetRegistry().get<HierarchyComponent>(child).nextSibling) {
            const auto* garment = scene.TryGet<ModelComponent>(child);
            if (garment && garment->followParent && garment->visible && !garment->covers.empty()) {
                covered |= BodyZones::Parse(garment->covers);
            }
        }
        if (covered == 0) {
            return false;
        }
        const std::vector<std::int8_t>& zones = JointZones(body);
        bool hidden = false;
        for (std::size_t j = 0; j < zones.size(); ++j) {
            if (zones[j] >= 0 && (covered >> zones[j]) & 1u) {
                m_jointMatrices[firstJoint + j].columns[0][3] = 1.0f; // lu par Skin (Mesh.slang)
                hidden = true;
            }
        }
        return hidden;
    }

    const std::vector<std::int8_t>& MeshRenderer::JointZones(const GpuModel& body) {
        auto found = std::ranges::find(m_jointZones, &body, &JointZoneList::model);
        if (found == m_jointZones.end()) {
            found = m_jointZones.insert(m_jointZones.end(), JointZoneList{.model = &body, .time = {}, .zones = {}});
        }
        const ModelSkeleton& skeleton = body.skeleton;
        if (found->zones.size() != skeleton.joints.size() || found->time != body.writeTime) {
            found->zones.resize(skeleton.joints.size());
            for (std::size_t j = 0; j < skeleton.joints.size(); ++j) {
                const std::uint32_t node = skeleton.joints[j].node;
                found->zones[j] = static_cast<std::int8_t>(node < skeleton.nodes.size() ? BodyZones::OfBone(skeleton.nodes[node].name) : -1);
            }
            found->time = body.writeTime;
        }
        return found->zones;
    }

    void MeshRenderer::KeepBodyPose(const GpuModel& body, Entity entity) {
        const std::span<const Math::Matrix4f> nodes = m_poseEvaluator.GetNodeMatrices();
        m_posedBodies.push_back({entity, &body, static_cast<std::uint32_t>(m_bodyNodes.size()), static_cast<std::uint32_t>(nodes.size())});
        m_bodyNodes.insert(m_bodyNodes.end(), nodes.begin(), nodes.end());
    }

    std::span<const Math::Matrix4f> MeshRenderer::BodyPose(const GpuModel& body, const Scene& scene, Entity entity) {
        const auto found = std::ranges::find_if(m_posedBodies, [&](const PosedBody& posed) { return posed.entity == entity && posed.model == &body; });
        if (found == m_posedBodies.end()) {
            Pose(body, scene, entity);
            KeepBodyPose(body, entity);
            return std::span(m_bodyNodes).subspan(m_posedBodies.back().firstNode, m_posedBodies.back().nodeCount);
        }
        return std::span(m_bodyNodes).subspan(found->firstNode, found->nodeCount);
    }

    const std::vector<NodeMatch>& MeshRenderer::MatchedNodes(const GpuModel& garment, const GpuModel& body) {
        auto found = std::ranges::find_if(m_nodeMatches, [&](const NodeMatches& m) { return m.garment == &garment && m.body == &body; });
        if (found == m_nodeMatches.end()) {
            found = m_nodeMatches.insert(m_nodeMatches.end(), NodeMatches{.garment = &garment, .body = &body, .matches = {}});
        }
        if (found->matches.size() != garment.skeleton.nodes.size() || found->garmentTime != garment.writeTime || found->bodyTime != body.writeTime) {
            found->matches = MatchNodes(garment.skeleton, body.skeleton);
            found->garmentTime = garment.writeTime;
            found->bodyTime = body.writeTime;
        }
        return found->matches;
    }

    // Envoie au GPU les matrices des os (par colonnes comme jointColumns dans shaders/Mesh.slang), celles des entités
    // et les données de l'image (caméra, cascades). Si un buffer ne peut grandir (mémoire épuisée), rien n'est dessiné
    // plutôt que lu hors du buffer.
    void MeshRenderer::Upload(const Camera& camera, float aspect, const SkyLighting& sky, const TemporalView& temporal,
                              std::uint32_t frameIndex) {
        static_assert(sizeof(Math::Matrix4f) == 64 && sizeof(DrawData) == 256 && sizeof(LightData) == 64);
        const std::uint64_t jointBytes = m_jointMatrices.size() * sizeof(Math::Matrix4f);
        // Celles des tuiles des planètes après celles des entités.
        const std::uint64_t drawBytes = m_drawData.size() * sizeof(DrawData);
        const std::uint64_t tileBytes = m_tileData.size() * sizeof(DrawData);
        if (!GrowBuffer(m_jointBuffers[frameIndex], frameIndex, JointSlot, jointBytes)
            || !GrowBuffer(m_drawBuffers[frameIndex], frameIndex, DrawSlot, drawBytes + tileBytes)) {
            ClearDraws();
            return;
        }
        if (jointBytes > 0) {
            m_jointBuffers[frameIndex]->Write(m_jointMatrices.data(), jointBytes);
        }
        if (drawBytes > 0) {
            m_drawBuffers[frameIndex]->Write(m_drawData.data(), drawBytes);
        }
        if (tileBytes > 0) {
            m_drawBuffers[frameIndex]->Write(m_tileData.data(), tileBytes, drawBytes);
        }
        // Trop de lumières : les plus proches de la caméra.
        if (m_lights.size() > MaxLights) {
            std::ranges::nth_element(m_lights, m_lights.begin() + MaxLights, {}, &PreparedLight::distance);
            m_lights.resize(MaxLights);
        }
        m_lightData.clear();
        for (const PreparedLight& light : m_lights) {
            m_lightData.push_back(light.data);
        }
        const std::uint64_t lightBytes = m_lightData.size() * sizeof(LightData);
        if (!GrowBuffer(m_lightBuffers[frameIndex], frameIndex, LightSlot, lightBytes)) {
            m_lightData.clear(); // pas de place : aucune lumière plutôt qu'une lecture hors du buffer
        } else if (lightBytes > 0) {
            m_lightBuffers[frameIndex]->Write(m_lightData.data(), lightBytes);
        }

        FrameData frame{};
        const Math::Matrix4f viewProjection = camera.GetProjectionMatrix(aspect) * camera.GetViewMatrix();
        frame.viewProjection = Jittered(viewProjection, temporal.jitter);
        frame.previousViewProjection = temporal.continuous ? temporal.previousViewProjection : viewProjection;
        frame.cameraDelta = ToArray(temporal.continuous ? temporal.cameraDelta : Math::Vector3f{});
        for (std::size_t c = 0; c < ShadowCascadeCount; ++c) {
            frame.cascades[c] = m_cascades[c].lightViewProjection;
            frame.cascadeEnds[c] = ShadowCascadeEnds[c];
            frame.cascadeTexels[c] = m_cascades[c].texelSize;
            frame.cascadeDepthRanges[c] = m_cascades[c].depthRange;
        }
        for (std::size_t t = 0; t < TerrainShadowCascadeCount; ++t) {
            frame.cascades[ShadowCascadeCount + t] = m_terrainCascades[t].lightViewProjection;
            frame.terrainCascades[t] = TerrainShadowCascadeEnds[t];
            frame.terrainCascades[2 + t] = m_terrainCascades[t].texelSize;
            frame.terrainDepthRanges[t] = m_terrainCascades[t].depthRange;
        }
        for (std::size_t s = 0; s < ForestShadowSlices; ++s) {
            frame.cascades[ForestCascade + s] = m_forestCascades[s].lightViewProjection;
            frame.forestTexels[s] = m_forestCascades[s].texelSize;
        }
        frame.forestCascade = {m_forestStart, m_forestSplit, m_forestEnd, m_forestShadows ? 1.0f : 0.0f};
        // w : secondes écoulées (vagues des océans), repartent de 0 toutes les heures pour garder leur précision.
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
        PrepareUnderwater(sky.ambient);
        PrepareWaves();
        frame.waves = m_waveFrame;
        frame.underwater = m_underwaterFrame;
        frame.cameraForward = ToArray(camera.GetForward(), static_cast<float>(std::fmod(seconds, 3600.0)));
        // w : tangente du rayon apparent du soleil, la pénombre d'une ombre par mètre entre l'obstacle et le sol.
        frame.toSun = ToArray(sky.toSun, std::tan(sky.sunRadius));
        frame.sunColor = ToArray(sky.sunColor);
        // Reflets : un niveau de mip par rugosité, du miroir (0) au plus rugueux (le dernier niveau, rugosité 1).
        const float roughestMip = static_cast<float>(sky.environmentMips > 0 ? sky.environmentMips - 1 : 0);
        frame.environment = {sky.ambient, temporal.historyExposure, roughestMip, sky.preExposure};
        const float tanY = std::tan(0.5f * camera.verticalFov);
        frame.cameraRight = ToArray(camera.GetRight() * (tanY * aspect), temporal.jitter.x);
        frame.cameraUp = ToArray(camera.GetUp() * tanY, temporal.jitter.y);
        m_rayShadowView = {frame.cameraRight, frame.cameraUp, ToArray(camera.GetForward(), camera.nearPlane), frame.toSun,
                           temporal.noiseFrame, GetModelDetailPixels(m_modelDetail)};
        // Trop de volumes intérieurs : les plus proches de la caméra (ceux qu'on voit de près).
        if (m_interiors.size() > MaxInteriors) {
            std::ranges::nth_element(m_interiors, m_interiors.begin() + MaxInteriors, {}, &PreparedInterior::distance);
            m_interiors.resize(MaxInteriors);
        }
        for (std::size_t i = 0; i < m_interiors.size(); ++i) {
            const RelativeTransform& transform = m_interiors[i].transform;
            const InteriorComponent& interior = *m_interiors[i].interior;
            const Math::Vector3f center(transform.position);
            InteriorData& data = frame.interiors[i];
            const std::array axes{Math::Vector3f{1.0f, 0.0f, 0.0f}, Math::Vector3f{0.0f, 1.0f, 0.0f}, Math::Vector3f{0.0f, 0.0f, 1.0f}};
            for (std::size_t a = 0; a < 3; ++a) {
                const Math::Vector3f axis = transform.rotation.Rotate(axes[a]);
                data.axes[a] = ToArray(axis, -Math::Dot(axis, center));
            }
            data.halfSize = {0.5f * std::max(interior.size.x, 0.0f) * std::abs(transform.scale.x),
                             0.5f * std::max(interior.size.y, 0.0f) * std::abs(transform.scale.y),
                             0.5f * std::max(interior.size.z, 0.0f) * std::abs(transform.scale.z), std::max(interior.fade, 1.0e-3f)};
            const float luminance = Photometry::FromNits(std::max(interior.luminance, 0.0f));
            data.ambient = {interior.ambient.r * luminance, interior.ambient.g * luminance, interior.ambient.b * luminance, 0.0f};
        }
        // Sondes de reflets prêtes, dans leur ordre ; les emplacements restants gardent le ciel (jamais lus).
        std::array<const RHI::Texture*, ReflectionProbes::MaxProbes> probeTextures{};
        probeTextures.fill(sky.environment);
        const std::span<const ReflectionProbes::Ready> ready = m_probes->GetReady();
        for (std::size_t i = 0; i < ready.size(); ++i) {
            const RelativeTransform& transform = ready[i].probe->transform;
            const ReflectionProbeComponent& probe = *ready[i].probe->component;
            const Math::Vector3f offset{probe.boxOffset.x * transform.scale.x, probe.boxOffset.y * transform.scale.y,
                                        probe.boxOffset.z * transform.scale.z};
            const Math::Vector3f center = Math::Vector3f(transform.position) + transform.rotation.Rotate(offset);
            ProbeData& data = frame.probes[i];
            const std::array axes{Math::Vector3f{1.0f, 0.0f, 0.0f}, Math::Vector3f{0.0f, 1.0f, 0.0f}, Math::Vector3f{0.0f, 0.0f, 1.0f}};
            for (std::size_t a = 0; a < 3; ++a) {
                const Math::Vector3f axis = transform.rotation.Rotate(axes[a]);
                data.axes[a] = ToArray(axis, -Math::Dot(axis, center));
            }
            data.halfSize = {0.5f * std::max(probe.size.x, 0.0f) * std::abs(transform.scale.x),
                             0.5f * std::max(probe.size.y, 0.0f) * std::abs(transform.scale.y),
                             0.5f * std::max(probe.size.z, 0.0f) * std::abs(transform.scale.z), std::max(probe.fade, 1.0e-3f)};
            data.origin = ToArray(ready[i].origin, std::max(probe.intensity, 0.0f));
            probeTextures[i] = &m_probes->GetReflections(ready[i].slot); // le shader lit la sonde i dans probeMap(i)
        }
        frame.probeOptions = {static_cast<std::uint32_t>(ready.size()), 0u, 0u, 0u};
        for (std::uint32_t i = 0; i < ReflectionProbes::MaxProbes; ++i) {
            if (probeTextures[i] && probeTextures[i] != m_boundProbes[frameIndex][i]) {
                m_frameGroups[frameIndex]->SetTexture(FirstProbeSlot + i, *probeTextures[i], *sky.environmentSampler);
                m_boundProbes[frameIndex][i] = probeTextures[i];
            }
        }
        // Capture à cette image : les six faces vues du point de la sonde (comme CubeFaceDirection dans
        // shaders/CubeMap.slang : le pixel (u, v) de la face f regarde avant + u x droite + v x bas), reverse-Z infini.
        if (const std::optional<Math::Vector3f> capture = m_probes->GetCapture()) {
            struct Face
            {
                Math::Vector3f forward, right, down;
            };
            const std::array<Face, 6> faces{{
                {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, -1.0f, 0.0f}},
                {{-1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, -1.0f, 0.0f}},
                {{0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
                {{0.0f, -1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},
                {{0.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}},
                {{0.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}},
            }};
            for (std::size_t f = 0; f < faces.size(); ++f) {
                // Lignes : x = droite.d, y = bas.d, z = near, w = avant.d, avec d = p - centre.
                const Face& face = faces[f];
                Math::Matrix4f& m = frame.probeFaces[f];
                m = {};
                const std::array rows{face.right, face.down, Math::Vector3f{}, face.forward};
                for (std::size_t r = 0; r < 4; ++r) {
                    if (r == 2) {
                        m.columns[3][2] = ProbeNearPlane;
                        continue;
                    }
                    m.columns[0][r] = rows[r].x;
                    m.columns[1][r] = rows[r].y;
                    m.columns[2][r] = rows[r].z;
                    m.columns[3][r] = -Math::Dot(rows[r], *capture);
                }
            }
            frame.probeEye = ToArray(*capture);
        }
        // Structure de la scène : liée quand elle change (refaite plus grande). Toujours une liée dès qu'elle existe : les
        // shaders *Rays la déclarent, même quand shadowOptions.z les en détourne.
        if (m_rayTracing) {
            const RHI::AccelerationStructure* structure = m_rayTracing->GetTopLevel(frameIndex);
            if (structure && structure != m_boundStructure[frameIndex]) {
                m_frameGroups[frameIndex]->SetAccelerationStructure(SceneStructureSlot, *structure);
                m_boundStructure[frameIndex] = structure;
            }
        }
        frame.shadowOptions = {m_showShadowCascades ? 1u : 0u, m_shadowTaps, m_rayShadowsActive ? 1u : 0u,
                               m_rayReflectionsActive ? 1u : 0u};
        const std::uint64_t groundVertices = m_rayGround ? m_rayGround->GetVertexAddress() : 0;
        const std::uint64_t groundIndices = m_rayGround && m_planets->GetIndices() ? m_planets->GetIndices()->GetDeviceAddress() : 0;
        frame.rayGround = {static_cast<std::uint32_t>(groundVertices), static_cast<std::uint32_t>(groundVertices >> 32),
                           static_cast<std::uint32_t>(groundIndices), static_cast<std::uint32_t>(groundIndices >> 32)};
        frame.lightCount = {static_cast<std::uint32_t>(m_lightData.size()), static_cast<std::uint32_t>(m_interiors.size()),
                            static_cast<std::uint32_t>(m_planetData.size()), temporal.noiseFrame};
        std::ranges::copy(m_ground.GetMaxAngles(), frame.groundRotations.begin());
        // Part de chaque échelle des textures du sol où elle passe en fondu à la suivante (deux lectures) : moitié
        // en configuration recommandée, un quart sans mesh shaders (repli GTX 1060), transitions plus courtes.
        frame.groundRotations[11] = m_device.HasMeshShaders() ? 0.5f : 0.25f;
        std::ranges::copy(m_planetData, frame.planets.begin());
        frame.atmosphere = sky.atmosphere;
        if (m_planetMesh || m_modelMesh.opaque) {
            // Paquets cachés (sol, modèles) : testés dans la pyramide de l'image précédente quand les entités le sont aussi ;
            // sans elle, un buffer quelconque reste lié (jamais lu, pyramidSize.w à 0).
            const OcclusionCulling::SourcePyramid pyramid = m_occlusion->GetSourcePyramid();
            const bool tested = m_occlusionActive && pyramid.buffer;
            if (tested) {
                frame.pyramidSize = {pyramid.size.width, pyramid.size.height, pyramid.levels, 1u};
                frame.pyramidOffsets = pyramid.offsets;
            }
            const RHI::Buffer* bound = tested ? pyramid.buffer : m_frameBuffers[frameIndex].get();
            if (m_boundPyramid[frameIndex] != bound) {
                m_boundPyramid[frameIndex] = bound;
                m_frameGroups[frameIndex]->SetBuffer(PyramidSlot, *bound);
            }
        }
        m_frameBuffers[frameIndex]->Write(&frame, sizeof(frame));
    }

    // Les cascades proches à chaque image ; les lointaines (FirstAlternateCascade et suivantes) une image sur deux, à
    // tour de rôle : l'ombre au-delà de 20 m suit à 30 images/s, sans perte de finesse, pour la moitié de leur coût
    // (les arbres surtout). Refaites tout de suite si le soleil a tourné ou si la caméra a sauté (téléportation,
    // changement de scène) : la carte gardée ne couvrirait plus la vue.
    void MeshRenderer::ChooseShadowCascades(const Camera& camera, const Math::Vector3f& toSun) {
        constexpr std::size_t FirstAlternateCascade = 2;
        // Écart toléré entre la carte gardée et celle de l'image, en part de son rayon : le bord de la tranche, que
        // la sphère serre au plus près, peut en sortir d'autant (il lit alors la cascade suivante, SunVisibility).
        constexpr float KeptCascadeShift = 0.02f;
        m_keepShadows = false;
        for (std::size_t c = 0; c < ShadowCascadeCount; ++c) {
            DrawnCascade& drawn = m_drawnCascades[c];
            // Gardée seulement si elle couvre encore presque la même tranche : la carte est placée devant le regard,
            // tourner la caméra la déplace autant que d'avancer. Avant, seul le déplacement comptait : en tournant,
            // une image sur deux, le bord de la vue sortait de la carte gardée (et ses obstacles avaient été choisis
            // pour l'ancien regard), d'où des ombres qui apparaissaient et disparaissaient selon la direction.
            const Math::Vector3d moved = Math::Delta(drawn.eye, camera.position);
            const ShadowCascade kept = drawn.valid ? MoveShadowCascade(drawn.cascade, Math::Vector3f(moved)) : ShadowCascade{};
            const bool keep = c >= FirstAlternateCascade && drawn.valid && drawn.toSun == toSun
                           && kept.radius == m_cascades[c].radius
                           && Math::Length(kept.center - m_cascades[c].center) < KeptCascadeShift * kept.radius
                           && m_preparedFrame % 2 != c % 2;
            m_drawCascade[c] = !keep;
            if (keep) {
                m_cascades[c] = kept;
                m_keepShadows = true;
            } else {
                drawn = {true, m_cascades[c], camera.position, toSun};
            }
        }
    }

    // Le relief au loin change peu d'une image à l'autre : sa carte est gardée (recalée sur la caméra) tant que la
    // caméra reste dans la marge du carré dessiné (ComputeTerrainShadowCascades : 10 %) et que le soleil n'a pas tourné de plus d'un quart de texel au bout des obstacles. Les deux cascades sont refaites à tour de rôle
    // toutes les m_terrainRefreshFrames images, seulement si des tuiles sont arrivées ou affinées entre-temps.
    void MeshRenderer::ChooseTerrainCascades(const Camera& camera, float aspect, const Math::Vector3f& toSun) {
        const auto fresh = ComputeTerrainShadowCascades(camera, aspect, toSun, m_terrainShadowResolution);
        // Redessin obligé (carte qui ne couvre plus la vue, soleil tourné) ou souhaité (rafraîchi à intervalle, pour les
        // tuiles arrivées ou affinées). Tourner la caméra ne demande rien : la carte ne dépend pas du regard. Les souhaités passent un à la fois, et seulement les images sans redessin obligé : redessiner
        // les deux cartes la même image coûtait plus d'1 ms d'un coup (3 à 4 ms attendues sur une GTX 1060).
        std::array<bool, TerrainShadowCascadeCount> must{};
        std::array<bool, TerrainShadowCascadeCount> want{};
        std::array<ShadowCascade, TerrainShadowCascadeCount> moved{};
        for (std::size_t t = 0; t < TerrainShadowCascadeCount; ++t) {
            const DrawnCascade& drawn = m_drawnTerrain[t];
            if (!drawn.valid || drawn.cascade.radius != fresh[t].radius) {
                must[t] = true;
                continue;
            }
            moved[t] = MoveShadowCascade(drawn.cascade, Math::Vector3f(Math::Delta(drawn.eye, camera.position)));
            const float sunTurn = Math::Length(Math::Cross(drawn.toSun, toSun));
            must[t] = Math::Length(moved[t].center - fresh[t].center) >= 0.05f * fresh[t].radius
                   || sunTurn >= 0.25f * fresh[t].texelSize / TerrainShadowCasterDistance;
            const std::uint64_t phase = m_preparedFrame + t * (m_terrainRefreshFrames / 2);
            want[t] = phase % m_terrainRefreshFrames == 0 && drawn.computedTiles != m_computedTiles;
        }
        bool busy = std::ranges::any_of(must, [](bool m) { return m; });
        m_keepTerrainShadows = false;
        for (std::size_t i = 0; i < TerrainShadowCascadeCount; ++i) {
            // Priorité alternée d'une image à l'autre : en rotation continue, les deux cartes suivent à tour de rôle.
            const std::size_t t = (i + m_preparedFrame) % TerrainShadowCascadeCount;
            bool draw = must[t];
            if (!draw && want[t] && !busy) {
                draw = true;
                busy = true;
            }
            m_drawTerrain[t] = draw;
            if (draw) {
                m_terrainCascades[t] = fresh[t];
                m_drawnTerrain[t] = {true, fresh[t], camera.position, toSun, m_computedTiles};
            } else {
                m_terrainCascades[t] = moved[t];
                m_keepTerrainShadows = true;
            }
        }
    }

    bool MeshRenderer::TerrainShadowsPending() const {
        return std::ranges::any_of(m_drawTerrain, [](bool draw) { return draw; });
    }

    // L'entité peut faire de l'ombre dans la cascade : sa sphère touche le volume vu par la carte (le carré couvert,
    // de casterDistance devant la tranche jusqu'à son arrière).
    bool MeshRenderer::InCascade(const Math::Vector3f& center, float radius, std::size_t cascade) const {
        return InShadowVolume(m_cascades[cascade], center, radius);
    }

    bool MeshRenderer::InShadowVolume(const ShadowCascade& c, const Math::Vector3f& center, float radius, float beyond) {
        const auto& m = c.lightViewProjection.columns;
        const Math::Vector3f p = center;
        const float x = m[0][0] * p.x + m[1][0] * p.y + m[2][0] * p.z + m[3][0];
        const float y = m[0][1] * p.x + m[1][1] * p.y + m[2][1] * p.z + m[3][1];
        const float z = m[0][2] * p.x + m[1][2] * p.y + m[2][2] * p.z + m[3][2];
        const float side = radius / c.radius;
        const float depth = radius / c.depthRange;
        return std::abs(x) <= 1.0f + side && std::abs(y) <= 1.0f + side && z >= -depth - beyond / c.depthRange
            && z <= 1.0f + depth;
    }

    // L'entité fait une ombre visible dans la cascade : dans son volume (prolongé jusqu'à ShadowFlattenDistance vers le
    // soleil, ces obstacles aplatis devant tout), son ombre peut tomber dans la tranche vue, et pas plus petite que
    // quelques texels (au loin, un objet de quelques centimètres ne ferait qu'un point flou de la carte : il n'y est
    // pas dessiné). Avant, un obstacle à plus de ShadowCasterDistance du centre de la carte, placée devant le regard,
    // n'y était pas : l'ombre d'une tour à 350 m apparaissait ou disparaissait selon la direction de la caméra.
    bool MeshRenderer::CastsShadow(const Math::Vector3f& center, float radius, std::size_t cascade) const {
        constexpr float MinTexels = 1.5f; // rayon, en texels de la carte
        return radius >= MinTexels * m_cascades[cascade].texelSize
            && InShadowVolume(m_cascades[cascade], center, radius, ShadowFlattenDistance - ShadowDepthDistance)
            && m_shadowReceivers.Reaches(center, radius, ShadowFlattenDistance, cascade);
    }

    bool MeshRenderer::TileCastsShadow(const Math::Vector3f& center, float radius, std::size_t pass, bool drawnOnly) const {
        if (pass < FirstTerrainShadowPass) {
            const std::size_t c = pass - 2;
            return (m_drawCascade[c] || !drawnOnly) && InCascade(center, radius, c)
                && m_shadowReceivers.Reaches(center, radius, ShadowCasterDistance, c);
        }
        const std::size_t t = pass - FirstTerrainShadowPass;
        if ((!m_drawTerrain[t] && drawnOnly) || !InShadowVolume(m_terrainCascades[t], center, radius)) {
            return false;
        }
        // Sans regarder le champ : l'ombre (segment de la tuile jusqu'à TerrainShadowCasterDistance à l'opposé du
        // soleil) passe dans la sphère que couvre la carte autour de la caméra. La carte ne dépend pas du regard et
        // n'est pas redessinée quand la caméra tourne.
        const Math::Vector3f away = m_shadowReceivers.GetToSun() * -1.0f;
        const float along = std::clamp(-Math::Dot(center, away), 0.0f, TerrainShadowCasterDistance);
        const float reach = m_terrainCascades[t].radius + radius;
        return Math::Dot(center + away * along, center + away * along) <= reach * reach;
    }

    const MeshRenderer::ClusterDraw* MeshRenderer::FindCluster(const MeshDraw& draw, const ModelPrimitive& primitive) const {
        return draw.model->clusters.empty() ? nullptr : &m_clusters[draw.firstCluster + primitive.cluster];
    }

    bool MeshRenderer::CastsAnyShadow(const Math::Vector3f& center, float radius) const {
        for (std::size_t c = 0; c < ShadowCascadeCount; ++c) {
            if (CastsShadow(center, radius, c)) {
                return true;
            }
        }
        return false;
    }

    MeshRenderer::PlanetTileStats MeshRenderer::GetPlanetTileStats() const {
        PlanetTileStats stats{.drawn = 0,
                              .stored = m_planets->GetStoredTileCount(),
                              .pending = m_planets->GetPendingTileCount(),
                              .computed = m_planets->GetScheduledTileCount(),
                              .groundLoading = m_groundGroup == nullptr && m_ground.IsLoading(),
                              .meshThreads = m_planetMesh ? m_planetMeshThreads : 0u,
                              .terrainShadowTiles = m_terrainShadowTiles,
                              .terrainShadowTriangles = m_terrainShadowTriangles,
                              .shadowTiles = m_shadowTiles,
                              .shadowTriangles = m_shadowTriangles};
        for (const TileDraw& draw : m_tileDraws) {
            stats.drawn += draw.shadowOnly ? 0u : 1u;
            stats.ocean += draw.ocean ? 1u : 0u;
        }
        return stats;
    }

    void MeshRenderer::ClearDraws() {
        m_draws.clear();
        m_clusters.clear();
        m_tileDraws.clear();
        m_tilePasses = {};
        m_grassBatches = {};
        m_modelPasses = {};
        m_meshBatches.clear();
    }

    // Commandes indirectes des tuiles de chaque passe, groupées par page (un appel par page), de près à loin dans
    // chacune (le sol proche cache le lointain avant qu'il soit éclairé). false si le buffer ne peut grandir.
    bool MeshRenderer::BuildTileCommands(std::uint32_t frameIndex) {
        m_tileCommands.clear();
        m_tileBatches.clear();
        m_tilePasses = {};
        m_grassBatches = {};
        m_terrainShadowTiles = {};
        m_terrainShadowTriangles = {};
        m_shadowTiles = {};
        m_shadowTriangles = {};
        const RHI::Buffer* indices = m_planets->GetIndices();
        if (m_tileDraws.empty() || !indices) {
            return true;
        }
        // De près à loin par bandes de distance (chacune deux fois plus loin que la précédente), puis par page : un
        // appel par page et par bande. Trié par page d'abord, une tuile proche d'une autre page passait après des
        // tuiles lointaines, et le GPU éclairait pour rien les pixels qu'elle cache ensuite.
        const auto band = [](float distance) { return distance <= 16.0f ? 0 : std::ilogb(distance * (1.0f / 16.0f)) + 1; };
        std::ranges::sort(m_tileDraws, [&band](const TileDraw& a, const TileDraw& b) {
            const int bandA = band(a.distance);
            const int bandB = band(b.distance);
            const std::uint32_t pageA = Planetology::PlanetTileCompute::GetPage(a.tile);
            const std::uint32_t pageB = Planetology::PlanetTileCompute::GetPage(b.tile);
            return bandA != bandB ? bandA < bandB : pageA != pageB ? pageA < pageB : a.distance < b.distance;
        });
        const std::uint32_t firstData = static_cast<std::uint32_t>(m_drawData.size());
        std::array<std::size_t, TilePassCount + 1> passStarts{};
        for (std::size_t pass = 0; pass < TilePassCount; ++pass) {
            passStarts[pass] = m_tileBatches.size();
            for (const TileDraw& draw : m_tileDraws) {
                const bool drawn = pass == GroundPass ? !draw.shadowOnly
                                 : pass == OceanPass  ? draw.ocean
                                                      : TileCastsShadow(draw.center, draw.radius, pass);
                if (!drawn) {
                    continue;
                }
                const std::uint32_t page = Planetology::PlanetTileCompute::GetPage(draw.tile);
                if (m_tileBatches.size() == passStarts[pass] || m_tileBatches.back().page != page) {
                    m_tileBatches.push_back({page, static_cast<std::uint32_t>(m_tileCommands.size()), 0});
                }
                ++m_tileBatches.back().count;
                std::uint32_t firstIndex = draw.firstIndex;
                std::uint32_t indexCount = draw.indexCount;
                const bool terrainPass = pass >= FirstTerrainShadowPass;
                if (terrainPass || (pass >= 2 && m_lightShadowGround)) {
                    // Cartes d'ombre : un texel y couvre souvent plusieurs sommets (21 m dans celle des 40 km, 20 cm
                    // dans la cascade proche de 200 m), la tuile y est dessinée avec un sommet sur 2 à 16 tant que
                    // l'écart reste sous TerrainShadowVertexTexels (NearShadowVertexTexels) : les tuiles fines près de
                    // la caméra n'y coûtent presque rien. Par le côté et pas par le rayon : celui-ci compte la hauteur
                    // du relief, et les tuiles de montagne restaient dessinées trop finement.
                    const float spacing = draw.edge / static_cast<float>(Planetology::TileQuads);
                    const float reach = terrainPass ? TerrainShadowVertexTexels * m_terrainCascades[pass - FirstTerrainShadowPass].texelSize
                                                    : NearShadowVertexTexels * m_cascades[pass - 2].texelSize;
                    std::uint32_t step = 1;
                    while (step < Planetology::TileQuads / 2 && spacing * static_cast<float>(2 * step) <= reach) {
                        step *= 2;
                    }
                    if (step > 1) {
                        const std::uint32_t quarter = draw.firstIndex / Planetology::TileQuarterIndices;
                        const std::uint32_t count = Planetology::TileQuarterIndexCount(step);
                        const bool whole = draw.indexCount == 4 * Planetology::TileQuarterIndices;
                        firstIndex = Planetology::PlanetRenderer::GetFirstIndex(step) + (whole ? 0u : quarter * count);
                        indexCount = whole ? 4 * count : count;
                    }
                }
                if (terrainPass) {
                    ++m_terrainShadowTiles[pass - FirstTerrainShadowPass];
                    m_terrainShadowTriangles[pass - FirstTerrainShadowPass] += indexCount / 3;
                } else if (pass >= 2) {
                    ++m_shadowTiles[pass - 2];
                    m_shadowTriangles[pass - 2] += indexCount / 3;
                }
                m_tileCommands.push_back({indexCount, 1, firstIndex, static_cast<std::int32_t>(Planetology::PlanetTileCompute::GetFirstVertex(draw.tile)),
                                          firstData + draw.data});
            }
        }
        passStarts[TilePassCount] = m_tileBatches.size();
        // Herbe : une commande par tuile où elle pousse, par page comme les autres (même ordre de près à loin). Chemin
        // des sommets : autant de groupes de brins que la tuile en garde à son point le plus proche (GrassKeep dans
        // shaders/Grass.slang) ; les mesh shaders comptent eux-mêmes, paquet par paquet.
        const std::size_t grassStart = m_tileBatches.size();
        for (const TileDraw& draw : m_tileDraws) {
            if (!draw.grass) {
                continue;
            }
            const float distance = std::max(draw.distance, 1.0e-3f);
            const float keep = std::min(std::pow(GrassFullDistance / distance, 1.5f), 1.0f)
                             * std::clamp((m_grass.range - distance) / (GrassFadeShare * m_grass.range), 0.0f, 1.0f);
            const float blades = std::ceil(draw.edge * draw.edge * m_grass.density) * std::min(keep * 1.25f, 1.0f); // GrassKept
            const auto clusters = std::min(static_cast<std::uint32_t>(std::ceil(blades / GrassClusterBlades)), (1u << GrassInstanceShift) - 1u);
            if (clusters == 0) {
                continue;
            }
            const std::uint32_t page = Planetology::PlanetTileCompute::GetPage(draw.tile);
            if (m_tileBatches.size() == grassStart || m_tileBatches.back().page != page) {
                m_tileBatches.push_back({page, static_cast<std::uint32_t>(m_tileCommands.size()), 0});
            }
            ++m_tileBatches.back().count;
            const std::uint32_t tileInPage = Planetology::PlanetTileCompute::GetFirstVertex(draw.tile) / Planetology::TileVertexCount;
            // Mesh shaders : firstIndex dit le quart dessiné (1 à 4, 0 : la tuile entière), lu par taskGrass ; les sommets
            // lisent les indices des brins depuis 0.
            const std::uint32_t quarter = m_grassMesh && draw.indexCount != 4 * Planetology::TileQuarterIndices
                                        ? draw.firstIndex / Planetology::TileQuarterIndices + 1u : 0u;
            m_tileCommands.push_back({GrassClusterIndices, clusters, quarter, static_cast<std::int32_t>(tileInPage << GrassVertexShift),
                                      (firstData + draw.data) << GrassInstanceShift});
        }

        std::unique_ptr<RHI::Buffer>& buffer = m_indirectBuffers[frameIndex];
        const std::uint64_t bytes = m_tileCommands.size() * sizeof(RHI::DrawIndexedCommand);
        if (!buffer || buffer->GetSize() < bytes) {
            // Storage : les mesh shaders du sol lisent les mêmes commandes (taskPlanet).
            auto grown = m_device.CreateBuffer({std::max(std::bit_ceil(bytes), MinIndirectBufferSize),
                                                RHI::BufferUsage::Indirect | RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            if (!grown) {
                Log::Error("{}", grown.error());
                return false;
            }
            buffer = std::move(*grown);
            m_frameGroups[frameIndex]->SetBuffer(TileCommandSlot, *buffer);
        }
        buffer->Write(m_tileCommands.data(), bytes);
        // Groupe de chaque page lue par les mesh shaders ou l'herbe (ses buffers ne changent jamais).
        if (m_planetMesh || m_tileBatches.size() > grassStart) {
            const Planetology::PlanetTileCompute& tiles = m_planets->GetTiles();
            for (const TileBatch& batch : m_tileBatches) {
                if (batch.page >= m_tileMeshGroups.size()) {
                    m_tileMeshGroups.resize(batch.page + 1);
                }
                std::unique_ptr<RHI::BindGroup>& group = m_tileMeshGroups[batch.page];
                if (!group) {
                    group = m_device.CreateBindGroup(*m_tileMeshLayout);
                    if (!group) {
                        Log::Error("Sol des planètes : groupe de la page {} impossible", batch.page);
                        return false;
                    }
                    group->SetBuffer(0, tiles.GetVertices(batch.page));
                    group->SetBuffer(1, tiles.GetBoxes()); // non lue (ReadTileBox passe par le groupe de l'image)
                    group->SetBuffer(2, tiles.GetMeshlets(batch.page));
                }
            }
        }
        for (std::size_t pass = 0; pass < TilePassCount; ++pass) {
            m_tilePasses[pass] = std::span(m_tileBatches).subspan(passStarts[pass], passStarts[pass + 1] - passStarts[pass]);
        }
        m_grassBatches = std::span(m_tileBatches).subspan(grassStart);
        return true;
    }

    void MeshRenderer::AddClouds(Planetology::PlanetGpu& data, const RelativeTransform& transform, const PlanetComponent& planet,
                                 const CloudsComponent& clouds) const {
        const float coverage = std::clamp(clouds.coverage, 0.0f, 1.0f);
        const float opacity = std::clamp(clouds.opacity, 0.0f, 1.0f);
        if (coverage <= 0.0f || opacity <= 0.0f) {
            return;
        }
        const double radius = std::max(planet.radius, 1.0f) + std::max(clouds.altitude, 0.0f);
        // Dérive : l'angle parcouru depuis le lancement, en double (les secondes grandissent sans fin) et ramené à un
        // tour pour le float. Vers l'est : autour de +y, dans le sens direct vu du pôle nord.
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - m_start).count();
        const double drift = std::fmod(seconds * static_cast<double>(clouds.speed) / radius, 2.0 * std::numbers::pi);
        data.clouds = {static_cast<float>(transform.position.x), static_cast<float>(transform.position.y),
                       static_cast<float>(transform.position.z), static_cast<float>(radius)};
        data.cloudRotation = {transform.rotation.x, transform.rotation.y, transform.rotation.z, transform.rotation.w};
        data.cloudShape = {coverage, opacity, 1.0f / std::max(clouds.size, 100.0f), static_cast<float>(drift)};
        data.cloudColor = {clouds.color.r, clouds.color.g, clouds.color.b, std::max(clouds.thickness, 10.0f)};
    }

    void MeshRenderer::BindPipeline(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex,
                                    const RHI::Pipeline& pipeline) const {
        if (&pipeline != state.pipeline) {
            // Autre pipeline : ses groupes sont reliés, sans compter sur la compatibilité des layouts.
            state.pipeline = &pipeline;
            state.group = nullptr;
            state.frameBound = false;
            commands.BindPipeline(pipeline);
        }
        if (!state.frameBound) {
            state.frameBound = true;
            commands.SetBindGroup(1, *m_frameGroups[frameIndex]);
            commands.SetBindGroup(2, m_models->GetSceneGroup());
        }
    }

    // Range les entités de m_batchEntries en commandes (même pipeline, même modèle, même primitive), puis les commandes
    // en appels (même pipeline, même page de géométrie). Avec nearestFirst, les appels passent dans l'ordre de leur
    // entité la plus proche, et dans chacun les commandes et leurs entités de près à loin : ce qu'elles cachent échoue
    // au test de profondeur avant d'être éclairé (coque d'un vaisseau autour de la caméra d'abord). Avec occlusion,
    // les entités sont envoyées au test du GPU (OcclusionCulling) et leurs commandes partent vides : le GPU y ajoute
    // les visibles, dans un ordre quelconque.
    void MeshRenderer::AddBatches(bool nearestFirst, bool occlusion) {
        const auto pageOf = [](const BatchEntry& entry) { return entry.model->resources.page; };
        std::ranges::sort(m_batchEntries, [&pageOf](const BatchEntry& a, const BatchEntry& b) {
            if (a.pipeline != b.pipeline) {
                return std::less<>{}(a.pipeline, b.pipeline);
            }
            if (pageOf(a) != pageOf(b)) {
                return pageOf(a) < pageOf(b);
            }
            if (a.model != b.model) {
                return std::less<>{}(a.model, b.model);
            }
            return a.primitive != b.primitive ? std::less<>{}(a.primitive, b.primitive) : a.distance < b.distance;
        });
        m_batchGroups.clear();
        m_batchBuckets.clear();
        for (std::uint32_t i = 0; i < m_batchEntries.size(); ++i) {
            const BatchEntry& entry = m_batchEntries[i];
            const BatchEntry* previous = m_batchGroups.empty() ? nullptr : &m_batchEntries[m_batchGroups.back().first];
            if (!previous || previous->pipeline != entry.pipeline || previous->model != entry.model || previous->primitive != entry.primitive) {
                if (!previous || previous->pipeline != entry.pipeline || pageOf(*previous) != pageOf(entry)) {
                    m_batchBuckets.push_back({static_cast<std::uint32_t>(m_batchGroups.size()), 0, entry.distance});
                }
                m_batchGroups.push_back({i, 0, entry.distance});
                ++m_batchBuckets.back().count;
            }
            ++m_batchGroups.back().count;
        }
        if (nearestFirst) {
            std::ranges::sort(m_batchBuckets, {}, &BatchBucket::distance);
            for (const BatchBucket& bucket : m_batchBuckets) {
                const auto groups = std::span(m_batchGroups).subspan(bucket.first, bucket.count);
                std::ranges::sort(groups, {}, &BatchGroup::distance);
            }
        }
        for (const BatchBucket& bucket : m_batchBuckets) {
            for (std::uint32_t g = bucket.first; g < bucket.first + bucket.count; ++g) {
                const BatchGroup& group = m_batchGroups[g];
                const BatchEntry& first = m_batchEntries[group.first];
                const std::uint32_t material = first.model->materials[first.primitive->material].index;
                for (std::uint32_t i = group.first; i < group.first + group.count; ++i) {
                    m_instances.push_back({m_batchEntries[i].draw, material});
                    if (occlusion) {
                        AddOcclusionItem(m_batchEntries[i], material);
                    }
                }
                AddCommand(first, group.count);
                if (occlusion) {
                    m_modelCommands.back().instanceCount = 0;
                }
                AddToBatch(*first.pipeline, pageOf(first), g != bucket.first);
            }
        }
        m_batchEntries.clear();
    }

    // Sphère de la primitive (son bloc, ou tout le modèle) dans le repère du modèle, rayon dans le monde.
    std::array<float, 4> MeshRenderer::OcclusionSphere(const MeshDraw& draw, const ModelPrimitive& primitive) const {
        const ClusterDraw* cluster = FindCluster(draw, primitive);
        const Math::Box3f& box = cluster ? draw.model->clusters[primitive.cluster] : draw.model->bounds;
        // Un modèle animé peut sortir de sa boîte de repos : même marge que pour le champ.
        const float radius = cluster ? cluster->radius : draw.model->IsAnimated() ? 1.5f * draw.radius : draw.radius;
        const Math::Vector3f center = box.GetCenter();
        return {center.x, center.y, center.z, radius};
    }

    // L'entité, dans la commande qui va suivre (AddCommand), à tester par le GPU.
    void MeshRenderer::AddOcclusionItem(const BatchEntry& entry, std::uint32_t material) {
        m_occlusion->GetItems().push_back({entry.sphere, static_cast<std::uint32_t>(m_modelCommands.size()), entry.draw, material});
    }

    // Une commande pour les `count` dernières entités de m_instances.
    void MeshRenderer::AddCommand(const BatchEntry& entry, std::uint32_t count) {
        const ModelPrimitive& primitive = *entry.primitive;
        m_modelCommands.push_back({primitive.indexCount, count, primitive.firstIndex,
                                   static_cast<std::int32_t>(entry.model->resources.firstVertex),
                                   static_cast<std::uint32_t>(m_instances.size()) - count});
    }

    // La dernière commande rejoint le dernier appel (merge, même pipeline et même page), ou en commence un.
    void MeshRenderer::AddToBatch(const RHI::Pipeline& pipeline, std::uint32_t page, bool merge) {
        const auto command = static_cast<std::uint32_t>(m_modelCommands.size()) - 1;
        if (merge && !m_modelBatches.empty() && m_modelBatches.back().pipeline == &pipeline && m_modelBatches.back().page == page) {
            ++m_modelBatches.back().count;
        } else {
            m_modelBatches.push_back({&pipeline, page, command, 1});
        }
    }

    // Lots de chaque passe des modèles, leurs entités (m_instances) et leurs commandes, envoyés au GPU. false si un
    // buffer ne peut grandir.
    bool MeshRenderer::BuildModelBatches(std::uint32_t frameIndex) {
        m_instances.clear();
        m_modelCommands.clear();
        m_modelBatches.clear();
        m_modelPasses = {};
        std::array<std::size_t, ModelPassCount + 1> passStarts{};

        passStarts[OpaqueModelPass] = m_modelBatches.size();
        for (const std::uint32_t d : m_opaque) {
            const MeshDraw& draw = m_draws[d];
            const Pipelines& pipelines = GetPipelines(draw);
            const bool fading = draw.fade != 0.0f || draw.clothed; // peau cachée : jetée au pixel, comme un fondu
            for (const ModelPrimitive& primitive : draw.model->GetPrimitives(draw.lod)) {
                const GpuMaterial& material = draw.model->materials[primitive.material];
                if (IsTransparent(draw, material) || primitive.indexCount == 0) {
                    continue;
                }
                float distance = draw.distance - draw.radius;
                if (const ClusterDraw* cluster = FindCluster(draw, primitive)) {
                    if (!cluster->inView) {
                        continue;
                    }
                    distance = Math::Length(cluster->center) - cluster->radius;
                }
                // Modèle fixe découpé en paquets : en mesh shaders, le GPU écarte ce qu'il ne verra pas paquet par
                // paquet (le test des entités cachées est alors fait par paquet, dans la tâche).
                if (primitive.meshletCount > 0 && m_modelMesh.opaque && GetModelMeshGroup(draw.model->resources.page)) {
                    m_meshEntries.push_back({&ModelMeshPipeline(material, fading), draw.model->resources.page, distance, d, material.index,
                                             primitive.firstMeshlet, primitive.meshletCount, draw.uniformScale});
                    continue;
                }
                m_batchEntries.push_back({&OpaquePipeline(pipelines, material, fading), draw.model, &primitive, d, distance,
                                          OcclusionSphere(draw, primitive)});
            }
        }
        AddBatches(true, m_occlusionActive);

        // Transparents : dans leur ordre (de loin à près), une commande par entité. Double face : les faces arrière
        // (le fond de l'objet) d'abord, puis les faces avant par-dessus ; exact pour une forme convexe (bulle de
        // verrière, cube).
        passStarts[TransparentModelPass] = m_modelBatches.size();
        // Deux transparents qui se suivent avec le même pipeline et la même page partent dans le même appel : le GPU
        // garde l'ordre des commandes d'un appel.
        for (const TransparentDraw& item : m_transparent) {
            const MeshDraw& draw = m_draws[item.draw];
            const Pipelines& pipelines = GetPipelines(draw);
            const ModelPrimitive& primitive = draw.model->GetPrimitives(draw.lod)[item.primitive];
            const GpuMaterial& material = draw.model->materials[primitive.material];
            const std::uint32_t page = draw.model->resources.page;
            const bool first = m_modelBatches.size() == passStarts[TransparentModelPass];
            // Une entité par commande : le test du GPU ne change pas leur ordre.
            const auto add = [&](const RHI::Pipeline& pipeline, bool merge) {
                const BatchEntry entry{&pipeline, draw.model, &primitive, item.draw, 0.0f, OcclusionSphere(draw, primitive)};
                m_instances.push_back({item.draw, material.index});
                if (m_occlusionActive) {
                    AddOcclusionItem(entry, material.index);
                }
                AddCommand(entry, 1);
                if (m_occlusionActive) {
                    m_modelCommands.back().instanceCount = 0;
                }
                AddToBatch(pipeline, page, merge);
            };
            if (material.doubleSided) {
                add(material.glass ? *pipelines.glassBack : *pipelines.transparentBack, !first);
            }
            add(material.glass ? *pipelines.glass : *pipelines.transparent, !first || material.doubleSided);
        }

        // Ombres : toutes les entités qui en font une dans la cascade, même hors champ ou cachées (le personnage vu
        // de l'intérieur). Les transparents laissent passer la lumière (ni ombre colorée ni ombre partielle). Le
        // matériau n'y sert pas (sauf seuil d'alpha) : les primitives d'ombre réunissent ceux d'un même bloc
        // (PrepareModel), le plus souvent un seul appel par modèle.
        for (std::uint32_t c = 0; c < ShadowCascadeCount; ++c) {
            passStarts[2 + c] = m_modelBatches.size();
            for (std::uint32_t d = 0; d < m_draws.size(); ++d) {
                const MeshDraw& draw = m_draws[d];
                // Le niveau qui part d'un fondu n'a pas d'ombre : celle du niveau qui arrive suffit.
                if (draw.fade < 0.0f || !CastsShadow(draw.center, draw.radius, c)) {
                    continue;
                }
                const Pipelines& pipelines = GetPipelines(draw);
                for (const ModelPrimitive& primitive : draw.model->GetShadowPrimitives(ShadowLod(draw, c))) {
                    const GpuMaterial& material = draw.model->materials[primitive.material];
                    if (IsTransparent(draw, material) || primitive.indexCount == 0) {
                        continue;
                    }
                    // Opaque et dans la structure du ray tracing : son ombre vient des rayons. Seuil d'alpha : pas
                    // opaque pour les rayons (RAY_FLAG_CULL_NON_OPAQUE), il reste ici.
                    if (m_rayShadowsActive && draw.traced && material.alphaCutoff <= 0.0f) {
                        continue;
                    }
                    if (const ClusterDraw* cluster = FindCluster(draw, primitive);
                        cluster && !CastsShadow(cluster->center, cluster->radius, c)) {
                        continue;
                    }
                    m_batchEntries.push_back({&ShadowPipeline(pipelines, material), draw.model, &primitive, d, draw.distance});
                }
            }
            AddBatches(false, false); // le test ne vaut que pour la vue de la caméra
        }
        // Capture d'une sonde de reflets : les opaques autour d'elle, entiers (ni blocs écartés ni test des cachés, qui
        // valent pour la caméra), au niveau de détail vu de la sonde (ProbeLod) et sans fondu : la capture reste
        // jusqu'à la suivante, alors que celui de la caméra change en approchant. Les transparents n'y sont pas.
        passStarts[ProbeModelPass] = m_modelBatches.size();
        if (const std::optional<Math::Vector3f> capture = m_probes->GetCapture()) {
            for (std::uint32_t d = 0; d < m_draws.size(); ++d) {
                const MeshDraw& draw = m_draws[d];
                if (!draw.visible || draw.fade < 0.0f
                    || Math::Length(draw.center - *capture) >= ReflectionProbes::CaptureRange + draw.radius) {
                    continue;
                }
                const Pipelines& pipelines = GetPipelines(draw);
                for (const ModelPrimitive& primitive : draw.model->GetPrimitives(ProbeLod(draw, *capture))) {
                    const GpuMaterial& material = draw.model->materials[primitive.material];
                    if (!IsTransparent(draw, material) && primitive.indexCount > 0) {
                        m_batchEntries.push_back({material.doubleSided ? pipelines.probeDoubleSided.get() : pipelines.probe.get(),
                                                  draw.model, &primitive, d, draw.distance});
                    }
                }
            }
            AddBatches(false, false);
        }
        passStarts[ModelPassCount] = m_modelBatches.size();
        if (!BuildMeshTasks(frameIndex)) {
            return false;
        }

        const std::uint64_t instanceBytes = m_instances.size() * sizeof(Instance);
        const std::uint64_t commandBytes = m_modelCommands.size() * sizeof(RHI::DrawIndexedCommand);
        if (!GrowBuffer(m_instanceBuffers[frameIndex], frameIndex, InstanceSlot, instanceBytes)) {
            return false;
        }
        std::unique_ptr<RHI::Buffer>& commands = m_modelCommandBuffers[frameIndex];
        if (!commands || commands->GetSize() < commandBytes) {
            // Storage : le test des entités cachées (OcclusionCulling) y écrit le nombre d'entités visibles.
            auto grown = m_device.CreateBuffer({std::max(std::bit_ceil(commandBytes), MinModelCommandBufferSize),
                                                RHI::BufferUsage::Indirect | RHI::BufferUsage::Storage, RHI::MemoryType::Upload});
            if (!grown) {
                Log::Error("{}", grown.error());
                return false;
            }
            commands = std::move(*grown);
        }
        if (m_occlusionActive && !m_occlusion->Upload(frameIndex, *m_drawBuffers[frameIndex], *commands, *m_instanceBuffers[frameIndex])) {
            // Pas de test : les entités retournent dans leurs commandes, où elles sont déjà rangées.
            for (const OcclusionCulling::Item& item : m_occlusion->GetItems()) {
                ++m_modelCommands[item.command].instanceCount;
            }
        }
        if (instanceBytes > 0) {
            m_instanceBuffers[frameIndex]->Write(m_instances.data(), instanceBytes);
            commands->Write(m_modelCommands.data(), commandBytes);
        }
        for (std::size_t pass = 0; pass < ModelPassCount; ++pass) {
            m_modelPasses[pass] = std::span(m_modelBatches).subspan(passStarts[pass], passStarts[pass + 1] - passStarts[pass]);
        }
        return true;
    }

    // Groupe 3 des mesh shaders des modèles pour cette page de géométrie, fait à sa première utilisation ; nullptr si la
    // page n'a pas de paquets (modèles animés) ou s'il y a trop de pages.
    const RHI::BindGroup* MeshRenderer::GetModelMeshGroup(std::uint32_t page) {
        if (page >= MaxModelMeshPages) {
            return nullptr;
        }
        if (page >= m_modelMeshGroups.size()) {
            m_modelMeshGroups.resize(page + 1);
        }
        std::unique_ptr<RHI::BindGroup>& group = m_modelMeshGroups[page];
        if (!group) {
            const GeometryPage& geometry = m_models->GetPage(page);
            if (!geometry.meshlets) {
                return nullptr;
            }
            group = m_device.CreateBindGroup(*m_modelMeshLayout);
            if (!group) {
                return nullptr;
            }
            group->SetBuffer(0, *geometry.vertices);
            group->SetBuffer(1, *geometry.meshlets);
            group->SetBuffer(2, *geometry.meshletData);
        }
        return group.get();
    }

    // Tâches des mesh shaders de l'image (m_meshEntries), rangées par pipeline et par page (un appel chacun), de près à
    // loin dans chacun, et envoyées au GPU. false si le buffer ne peut grandir.
    bool MeshRenderer::BuildMeshTasks(std::uint32_t frameIndex) {
        m_meshTasks.clear();
        m_meshBatches.clear();
        m_meshletsSent[frameIndex] = 0;
        if (m_meshEntries.empty()) {
            return true;
        }
        std::ranges::sort(m_meshEntries, [](const MeshEntry& a, const MeshEntry& b) {
            if (a.pipeline != b.pipeline) {
                return std::less<>{}(a.pipeline, b.pipeline);
            }
            return a.page != b.page ? a.page < b.page : a.distance < b.distance;
        });
        for (const MeshEntry& entry : m_meshEntries) {
            const MeshBatch* last = m_meshBatches.empty() ? nullptr : &m_meshBatches.back();
            if (!last || last->pipeline != entry.pipeline || last->page != entry.page || last->count >= MaxMeshTaskGroups) {
                m_meshBatches.push_back({entry.pipeline, entry.page, static_cast<std::uint32_t>(m_meshTasks.size()), 0});
            }
            for (std::uint32_t first = 0; first < entry.meshletCount; first += MeshTaskMeshlets) {
                const std::uint32_t count = std::min(MeshTaskMeshlets, entry.meshletCount - first);
                m_meshTasks.push_back({entry.draw, entry.material, entry.firstMeshlet + first, count | (entry.backFaces ? 0x100u : 0u)});
                ++m_meshBatches.back().count;
            }
            m_meshletsSent[frameIndex] += entry.meshletCount;
        }
        m_meshEntries.clear();
        const std::uint64_t bytes = m_meshTasks.size() * sizeof(MeshTask);
        if (!GrowBuffer(m_meshTaskBuffers[frameIndex], frameIndex, MeshTaskSlot, bytes)) {
            m_meshBatches.clear();
            return false;
        }
        m_meshTaskBuffers[frameIndex]->Write(m_meshTasks.data(), bytes);
        return true;
    }

    // Paquets dessinés par l'image frameIndex précédente (finie : BeginFrame l'a attendue), comparés à ceux envoyés.
    void MeshRenderer::ReadMeshletStats(std::uint32_t frameIndex) {
        if (!m_meshletStatBuffers[frameIndex]) {
            return;
        }
        std::uint32_t total = 0;
        m_meshletStatBuffers[frameIndex]->Read(&total, sizeof(total));
        // Première lecture : le contenu de départ du buffer n'est pas connu, il sert seulement de point de départ.
        const std::uint32_t drawn = m_meshletStatKnown[frameIndex] ? total - m_meshletStatRead[frameIndex] : 0u;
        m_meshletStatRead[frameIndex] = total;
        m_meshletStatKnown[frameIndex] = true;
        m_meshletStats = {m_meshletsSent[frameIndex], drawn, m_modelMesh.opaque != nullptr};
    }

    // Les modèles fixes opaques en mesh shaders : un DrawMeshTasks par lot, une tâche par groupe de 32 paquets.
    void MeshRenderer::DrawModelMeshes(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex) const {
        for (const MeshBatch& batch : m_meshBatches) {
            BindPipeline(commands, state, frameIndex, *batch.pipeline);
            if (state.group != &m_models->GetWhiteGroup()) {
                state.group = &m_models->GetWhiteGroup();
                commands.SetBindGroup(0, *state.group);
            }
            const DrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, 0u, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f,
                                    0u, batch.first, {}};
            commands.PushConstants(&params, sizeof(params));
            commands.SetBindGroup(3, *m_modelMeshGroups[batch.page]);
            commands.DrawMeshTasks(batch.count);
        }
    }

    // Les lots d'une passe des modèles : un appel indirect chacun, les changements d'état seulement quand il le faut.
    // Matériaux lus dans la table (groupe 2) : rien à relier d'un modèle ou d'un matériau à l'autre.
    void MeshRenderer::DrawBatches(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex, std::size_t pass,
                                   std::uint32_t cascade) const {
        if (cascade == ~0u) {
            cascade = pass >= 2 ? static_cast<std::uint32_t>(pass - 2) : 0u;
        }
        for (const ModelBatch& batch : m_modelPasses[pass]) {
            if (batch.page != state.page) {
                state.page = batch.page;
                const GeometryPage& page = m_models->GetPage(batch.page);
                const std::array<const RHI::Buffer*, 2> vertexBuffers{page.vertices.get(), page.skin.get()};
                commands.BindVertexBuffers(0, std::span(vertexBuffers).first(page.skin ? 2 : 1));
                commands.BindIndexBuffer(*page.indices);
            }
            BindPipeline(commands, state, frameIndex, *batch.pipeline);
            if (state.group != &m_models->GetWhiteGroup()) {
                state.group = &m_models->GetWhiteGroup();
                commands.SetBindGroup(0, *state.group);
            }
            const DrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, cascade, 0.0f,
                                    pass == TransparentModelPass ? 1u : 0u, 1.0f, 1.0f, 0.0f, 0.0f, 0u, 0u, {}};
            commands.PushConstants(&params, sizeof(params));
            commands.DrawIndexedIndirect(*m_modelCommandBuffers[frameIndex], batch.first * sizeof(RHI::DrawIndexedCommand), batch.count);
        }
    }

    // Les tuiles d'une passe : un appel indirect par page. Le sol et l'eau se teintent et se règlent eux-mêmes
    // (PlanetData) : les paramètres sont les mêmes pour toutes.
    void MeshRenderer::DrawTiles(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex, std::size_t pass,
                                 const RHI::Pipeline& pipeline) const {
        if (m_tilePasses[pass].empty()) {
            return;
        }
        BindPipeline(commands, state, frameIndex, pipeline);
        const RHI::BindGroup* group = m_groundGroup ? m_groundGroup : &m_models->GetWhiteGroup();
        if (group != state.group) {
            state.group = group;
            commands.SetBindGroup(0, *group);
        }
        const std::uint32_t cascade = pass >= 2 ? static_cast<std::uint32_t>(pass - 2) : 0u;
        const DrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, cascade, 0.0f, pass == OceanPass ? 1u : 0u,
                                0.0f, 1.0f, 0.0f, 0.0f, 0u, 0u, {}};
        if (&pipeline == m_planetMesh.get() || &pipeline == m_planetMeshGeometry.get()) {
            // Mesh shaders : une tâche par commande du lot, qui lit la commande elle-même (params.draw : la première).
            DrawParams meshParams = params;
            for (const TileBatch& batch : m_tilePasses[pass]) {
                meshParams.draw = batch.first;
                commands.PushConstants(&meshParams, sizeof(meshParams));
                commands.SetBindGroup(3, *m_tileMeshGroups[batch.page]);
                commands.DrawMeshTasks(batch.count);
            }
            return;
        }
        commands.PushConstants(&params, sizeof(params));
        const Planetology::PlanetTileCompute& tiles = m_planets->GetTiles();
        commands.BindIndexBuffer(*m_planets->GetIndices());
        for (const TileBatch& batch : m_tilePasses[pass]) {
            const std::array<const RHI::Buffer*, 1> vertexBuffers{&tiles.GetVertices(batch.page)};
            commands.BindVertexBuffers(0, vertexBuffers);
            commands.DrawIndexedIndirect(*m_indirectBuffers[frameIndex], batch.first * sizeof(RHI::DrawIndexedCommand), batch.count);
        }
        state.page = BindState::NoPage; // les sommets liés ne sont plus ceux d'une page de modèles
    }

    // Les arbres d'une liste : un appel indirect par primitive de son modèle, le nombre d'arbres écrit par le GPU.
    void MeshRenderer::DrawTrees(RHI::CommandList& commands, BindState& state, std::uint32_t frameIndex,
                                 Planetology::VegetationRenderer::List list, std::uint32_t cascade, bool depthOnly) const {
        const bool shadow = list >= Planetology::VegetationRenderer::Shadow;
        for (const Planetology::VegetationRenderer::Draw& draw : m_vegetation->GetDraws(list)) {
            const GpuModel& model = *draw.model;
            if (draw.impostor != 0) {
                if (depthOnly) {
                    continue; // pas de pré-passe : deux triangles par arbre, peu de pixels recouverts
                }
                BindPipeline(commands, state, frameIndex, *m_impostor);
                if (state.group != &m_models->GetWhiteGroup()) {
                    state.group = &m_models->GetWhiteGroup();
                    commands.SetBindGroup(0, *state.group);
                }
                state.page = BindState::NoPage; // indices du carré liés à la place de ceux d'une page
                commands.BindIndexBuffer(*m_impostorIndices);
                // color : sphère du modèle détaillé, celle de la capture ; emissive : bande de fondu (ImpostorFade) ;
                // material : atlas de couleur.
                const Math::Vector3f center = model.bounds.GetCenter();
                const std::array<float, 2> fade = list == Planetology::VegetationRenderer::Far ? m_vegetation->GetImpostorFade()
                                                                                                : std::array{0.0f, 0.0f};
                const DrawParams params{{center.x, center.y, center.z, Math::Length(model.bounds.GetSize() * 0.5f)},
                                        {fade[0], fade[1], 0.0f, 0.0f}, cascade, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f,
                                        draw.impostor, m_treeDraw, {}};
                commands.PushConstants(&params, sizeof(params));
                commands.DrawIndexedIndirect(m_vegetation->GetCommands(frameIndex), draw.command * sizeof(RHI::DrawIndexedCommand), 1);
                continue;
            }
            const GpuMaterial& material = model.materials[model.primitives[draw.primitive].material];
            if (model.resources.page != state.page) {
                state.page = model.resources.page;
                const GeometryPage& page = m_models->GetPage(model.resources.page);
                const std::array<const RHI::Buffer*, 1> vertexBuffers{page.vertices.get()};
                commands.BindVertexBuffers(0, vertexBuffers);
                commands.BindIndexBuffer(*page.indices);
            }
            const bool masked = material.alphaCutoff > 0.0f;
            if (depthOnly && !masked) {
                continue; // pré-passe : le seuil d'alpha seul (l'écorce, opaque, ne jette rien)
            }
            const RHI::Pipeline& pipeline = shadow      ? ShadowPipeline(m_tree, material)
                                          : depthOnly   ? *(material.doubleSided ? m_tree.depthMaskedDoubleSided : m_tree.depthMasked)
                                                        : OpaquePipeline(m_tree, material);
            BindPipeline(commands, state, frameIndex, pipeline);
            if (state.group != &m_models->GetWhiteGroup()) {
                state.group = &m_models->GetWhiteGroup();
                commands.SetBindGroup(0, *state.group);
            }
            const DrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, cascade, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f,
                                    material.index, m_treeDraw, {}};
            commands.PushConstants(&params, sizeof(params));
            commands.DrawIndexedIndirect(m_vegetation->GetCommands(frameIndex), draw.command * sizeof(RHI::DrawIndexedCommand), 1);
        }
    }

    // Les Grid² vues du modèle détaillé, en une passe : un appel indirect par primitive, une instance par vue
    // (vertexImpostorBake la place dans sa case). Puis les niveaux de mip, qui finissent lus par les shaders.
    void MeshRenderer::BakeImpostor(RHI::CommandList& commands, std::uint32_t frameIndex) {
        const std::optional<TreeImpostors::Capture> capture = m_impostors->GetCapture(frameIndex);
        if (!capture) {
            return;
        }
        const GpuModel& model = *capture->model;
        const std::array<RHI::TextureUse, 3> targets{RHI::TextureUse{capture->color, RHI::TextureAccess::ColorTarget, true},
                                                     RHI::TextureUse{capture->normal, RHI::TextureAccess::ColorTarget, true},
                                                     RHI::TextureUse{capture->depth, RHI::TextureAccess::DepthTarget, true}};
        commands.UseTextures(targets);
        commands.BeginRenderPass({.clearColor = {0.0f, 0.0f, 0.0f, 0.0f}, .depth = capture->depth, .clearDepth = 0.0f,
                                  .colorTarget = capture->color, .extraColorTargets = {capture->normal}});
        constexpr auto size = static_cast<float>(TreeImpostors::Size);
        commands.SetViewport({0.0f, 0.0f, size, size});
        commands.SetScissor({0, 0, TreeImpostors::Size, TreeImpostors::Size});
        BindState state;
        BindPipeline(commands, state, frameIndex, *m_impostorBake);
        commands.SetBindGroup(0, m_models->GetWhiteGroup());
        const GeometryPage& page = m_models->GetPage(model.resources.page);
        const std::array<const RHI::Buffer*, 1> vertexBuffers{page.vertices.get()};
        commands.BindVertexBuffers(0, vertexBuffers);
        commands.BindIndexBuffer(*page.indices);
        const Math::Vector3f center = model.bounds.GetCenter();
        const float radius = Math::Length(model.bounds.GetSize() * 0.5f);
        for (std::uint32_t p = 0; p < capture->primitiveCount; ++p) {
            const GpuMaterial& material = model.materials[model.primitives[p].material];
            const DrawParams params{{center.x, center.y, center.z, radius}, {0.0f, 0.0f, 0.0f, 0.0f}, 0u, 0.0f, 0u, 1.0f, 1.0f,
                                    0.0f, 0.0f, material.index, 0u, {}};
            commands.PushConstants(&params, sizeof(params));
            commands.DrawIndexedIndirect(*capture->commands, p * sizeof(RHI::DrawIndexedCommand), 1);
        }
        commands.EndRenderPass();
        commands.GenerateMipmaps(*capture->color);
        commands.GenerateMipmaps(*capture->normal);
        m_impostors->Captured();
    }

    // Les six faces de la sonde à capturer, chacune sur le ciel tel que les surfaces le reflètent, puis son préfiltrage
    // (ReflectionProbes::FinishCapture).
    void MeshRenderer::CaptureProbe(RHI::CommandList& commands, std::uint32_t frameIndex) {
        if (!ProbeCapturePending()) {
            return;
        }
        const RHI::Texture& cube = m_probes->GetCaptureCube();
        const RHI::Texture& depth = m_probes->GetCaptureDepth();
        const std::array<RHI::TextureUse, 2> targets{RHI::TextureUse{&cube, RHI::TextureAccess::ColorTarget, true},
                                                     RHI::TextureUse{&depth, RHI::TextureAccess::DepthTarget, true}};
        commands.UseTextures(targets);
        constexpr auto size = static_cast<float>(ReflectionProbes::Size);
        for (std::uint32_t face = 0; face < 6; ++face) {
            commands.BeginRenderPass({.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}, .depth = &depth, .clearDepth = 0.0f,
                                      .colorTarget = &cube, .colorLayer = face});
            commands.SetViewport({0.0f, 0.0f, size, size});
            commands.SetScissor({0, 0, ReflectionProbes::Size, ReflectionProbes::Size});
            BindState state;
            BindPipeline(commands, state, frameIndex, *m_probeSky);
            state.group = &m_models->GetWhiteGroup();
            commands.SetBindGroup(0, *state.group);
            const DrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, face, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f,
                                    0u, 0u, {}};
            commands.PushConstants(&params, sizeof(params));
            commands.Draw(3, 0);
            DrawBatches(commands, state, frameIndex, ProbeModelPass, face);
            commands.EndRenderPass();
        }
        m_probes->FinishCapture(commands, frameIndex);
    }

    void MeshRenderer::ComputeTiles(RHI::CommandList& commands, std::uint32_t frameIndex) {
        m_planets->Compute(commands, frameIndex);
    }

    void MeshRenderer::SowTrees(RHI::CommandList& commands, std::uint32_t frameIndex) {
        m_vegetation->Sow(commands, frameIndex);
    }

    void MeshRenderer::CullTrees(RHI::CommandList& commands, std::uint32_t frameIndex) {
        m_vegetation->Cull(commands, frameIndex);
    }

    void MeshRenderer::CullHidden(RHI::CommandList& commands, std::uint32_t frameIndex) {
        m_occlusion->Record(commands, frameIndex);
    }

    void MeshRenderer::MorphModels(RHI::CommandList& commands, std::uint32_t frameIndex) {
        m_morphs->Record(commands, frameIndex);
    }

    void MeshRenderer::BuildDepthPyramid(RHI::CommandList& commands, std::uint32_t frameIndex, const RHI::Texture& depth,
                                         RHI::Extent size) {
        m_occlusion->BuildPyramid(commands, frameIndex, depth, size);
    }

    RHI::RenderPassDesc MeshRenderer::GetShadowPassDesc() const {
        // Une cascade gardée (ChooseShadowCascades) : la carte n'est pas effacée, seulement les cascades redessinées.
        return {.clearColor = {}, .depth = m_shadowMap.get(), .clearDepth = 1.0f, .color = false, .loadDepth = m_keepShadows};
    }

    void MeshRenderer::DrawShadowCascade(RHI::CommandList& commands, std::uint32_t frameIndex, std::uint32_t c) const {
        BindState state;
        // Cascade c : colonne c % 2, ligne c / 2 de la carte.
        const std::int32_t x = static_cast<std::int32_t>((c % 2) * ShadowCascadeResolution);
        const std::int32_t y = static_cast<std::int32_t>((c / 2) * ShadowCascadeResolution);
        constexpr auto size = static_cast<float>(ShadowCascadeResolution);
        commands.SetViewport({static_cast<float>(x), static_cast<float>(y), size, size});
        commands.SetScissor({x, y, ShadowCascadeResolution, ShadowCascadeResolution});
        if (m_keepShadows) {
            commands.ClearDepth({x, y, ShadowCascadeResolution, ShadowCascadeResolution}, 1.0f);
        }
        DrawBatches(commands, state, frameIndex, 2 + c);
        DrawTiles(commands, state, frameIndex, 2 + c, *m_planet.shadowDoubleSided); // jupes des tuiles comprises
        DrawTrees(commands, state, frameIndex, static_cast<Planetology::VegetationRenderer::List>(Planetology::VegetationRenderer::Shadow + c), c);
    }

    void MeshRenderer::DrawTerrainShadows(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        commands.BeginRenderPass({.clearColor = {}, .depth = m_terrainShadowMap.get(), .clearDepth = 1.0f, .color = false,
                                  .loadDepth = m_keepTerrainShadows});
        BindState state;
        const std::uint32_t size = m_terrainShadowResolution;
        for (std::uint32_t t = 0; t < TerrainShadowCascadeCount; ++t) {
            if (!m_drawTerrain[t]) {
                continue;
            }
            // Cascade t : colonne t de la carte.
            const std::int32_t x = static_cast<std::int32_t>(t * size);
            commands.SetViewport({static_cast<float>(x), 0.0f, static_cast<float>(size), static_cast<float>(size)});
            commands.SetScissor({x, 0, size, size});
            if (m_keepTerrainShadows) {
                commands.ClearDepth({x, 0, size, size}, 1.0f);
            }
            DrawTiles(commands, state, frameIndex, FirstTerrainShadowPass + t, *m_planet.shadowDoubleSided);
        }
        commands.EndRenderPass();
    }

    // Les arbres au-delà des cascades proches, en imposteurs vus du soleil : ceux du champ (listes Middle et Far) et
    // ceux hors du champ dont l'ombre y tombe (liste ForestShadow) ; sans eux, l'ombre apparaissait en tournant.
    void MeshRenderer::DrawForestShadows(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        commands.BeginRenderPass({.clearColor = {}, .depth = m_forestShadowMap.get(), .clearDepth = 1.0f, .color = false});
        const std::uint32_t size = m_forestShadowMap->GetExtent().height;
        BindState state;
        using Planetology::VegetationRenderer;
        // Les arbres de toute la portée dans chaque tranche (la carte écarte ceux hors de sa sphère).
        const std::uint32_t slices = m_forestSplit < m_forestEnd ? ForestShadowSlices : 1;
        for (std::uint32_t slice = 0; slice < slices; ++slice) {
            commands.SetViewport({static_cast<float>(slice * size), 0.0f, static_cast<float>(size), static_cast<float>(size)});
            commands.SetScissor({static_cast<std::int32_t>(slice * size), 0, size, size});
            const std::uint32_t cascade = ForestCascade + slice;
            for (const VegetationRenderer::List list :
                 {VegetationRenderer::Middle, VegetationRenderer::Far, VegetationRenderer::ForestShadow}) {
                if (list == VegetationRenderer::Middle && slice != 0) {
                    continue; // à moins de 300 m : jamais lus dans la seconde carte, et coûteux (vrais modèles)
                }
                for (const VegetationRenderer::Draw& draw : m_vegetation->GetDraws(list)) {
                    const GpuModel& model = *draw.model;
                    const RHI::Buffer& indirect = m_vegetation->GetCommands(frameIndex);
                    if (draw.impostor != 0) {
                        BindPipeline(commands, state, frameIndex, *m_impostorShadow);
                        if (state.group != &m_models->GetWhiteGroup()) {
                            state.group = &m_models->GetWhiteGroup();
                            commands.SetBindGroup(0, *state.group);
                        }
                        state.page = BindState::NoPage;
                        commands.BindIndexBuffer(*m_impostorIndices);
                        const Math::Vector3f center = model.bounds.GetCenter();
                        const DrawParams params{{center.x, center.y, center.z, Math::Length(model.bounds.GetSize() * 0.5f)},
                                                {0.0f, 0.0f, 0.0f, 0.0f}, cascade, 0.0f, 0u, 1.0f, 1.0f, 0.0f, 0.0f,
                                                draw.impostor, m_treeDraw, {}};
                        commands.PushConstants(&params, sizeof(params));
                        commands.DrawIndexedIndirect(indirect, draw.command * sizeof(RHI::DrawIndexedCommand), 1);
                        continue;
                    }
                    const GpuMaterial& material = model.materials[model.primitives[draw.primitive].material];
                    if (model.resources.page != state.page) {
                        state.page = model.resources.page;
                        const GeometryPage& page = m_models->GetPage(model.resources.page);
                        const std::array<const RHI::Buffer*, 1> vertexBuffers{page.vertices.get()};
                        commands.BindVertexBuffers(0, vertexBuffers);
                        commands.BindIndexBuffer(*page.indices);
                    }
                    BindPipeline(commands, state, frameIndex, ShadowPipeline(m_tree, material));
                    if (state.group != &m_models->GetWhiteGroup()) {
                        state.group = &m_models->GetWhiteGroup();
                        commands.SetBindGroup(0, *state.group);
                    }
                    const DrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, cascade, 0.0f, 0u, 1.0f, 1.0f,
                                            0.0f, 0.0f, material.index, m_treeDraw, {}};
                    commands.PushConstants(&params, sizeof(params));
                    commands.DrawIndexedIndirect(indirect, draw.command * sizeof(RHI::DrawIndexedCommand), 1);
                }
            }
        }
        commands.EndRenderPass();
    }

    void MeshRenderer::DrawOpaque(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        BindState state;
        DrawModelMeshes(commands, state, frameIndex);
        DrawBatches(commands, state, frameIndex, OpaqueModelPass);
    }

    void MeshRenderer::DrawVegetation(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        BindState state;
        using Planetology::VegetationRenderer;
        constexpr std::array lists{VegetationRenderer::Near, VegetationRenderer::Middle, VegetationRenderer::Far};
        // Profondeur du feuillage d'abord (voir vertexTreeDepth), puis l'éclairage, qui ne garde que la feuille visible.
        for (const VegetationRenderer::List list : lists) {
            DrawTrees(commands, state, frameIndex, list, 0, true);
        }
        for (const VegetationRenderer::List list : lists) {
            DrawTrees(commands, state, frameIndex, list, 0);
        }
    }

    void MeshRenderer::DrawGround(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        BindState state;
        // Mesh shaders quand le GPU les a (pipelines créés), sinon les sommets.
        const RHI::Pipeline& pipeline = m_planetMesh ? (m_groundGeometryOnly ? *m_planetMeshGeometry : *m_planetMesh)
                                                     : (m_groundGeometryOnly ? *m_planet.geometryOnly : *m_planet.opaque);
        DrawTiles(commands, state, frameIndex, GroundPass, pipeline);
    }

    // Herbe : par page, une tâche par tuile (mesh shaders) ou un appel indirect pour toutes ses tuiles (sommets) ; les
    // réglages dans les constantes (voir shaders/Grass.slang). Le sol neutre ou ses textures au groupe 0 : la couleur
    // des brins est la moyenne de l'image de l'herbe.
    void MeshRenderer::DrawGrass(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        if (m_grassBatches.empty()) {
            return;
        }
        BindState state;
        // « Sol et herbe sans pixels » : pixel presque vide, pour séparer le coût des brins de celui de leur éclairage.
        const RHI::Pipeline& pipeline = m_grassMesh ? (m_groundGeometryOnly ? *m_grassMeshGeometry : *m_grassMesh)
                                                    : (m_groundGeometryOnly ? *m_grassVertexGeometry : *m_grassVertex);
        BindPipeline(commands, state, frameIndex, pipeline);
        commands.SetBindGroup(0, m_groundGroup ? *m_groundGroup : m_models->GetWhiteGroup());
        DrawParams params{{m_grass.density, m_grass.height, m_grass.range, m_grass.width}, {m_grass.wind, m_grass.flowers, 0.0f, 0.0f},
                          0u, 0.0f, 0u, 0.0f, 1.0f, 0.0f, 0.0f, 0u, 0u, {}};
        if (m_grassMesh) {
            for (const TileBatch& batch : m_grassBatches) {
                params.draw = batch.first;
                commands.PushConstants(&params, sizeof(params));
                commands.SetBindGroup(3, *m_tileMeshGroups[batch.page]);
                commands.DrawMeshTasks(batch.count);
            }
            return;
        }
        commands.PushConstants(&params, sizeof(params));
        commands.BindIndexBuffer(*m_grassIndices);
        for (const TileBatch& batch : m_grassBatches) {
            commands.SetBindGroup(3, *m_tileMeshGroups[batch.page]);
            commands.DrawIndexedIndirect(*m_indirectBuffers[frameIndex], batch.first * sizeof(RHI::DrawIndexedCommand), batch.count);
        }
    }

    std::uint32_t MeshRenderer::GetGrassTileCount() const {
        std::uint32_t count = 0;
        for (const TileBatch& batch : m_grassBatches) {
            count += batch.count;
        }
        return count;
    }

    void MeshRenderer::DrawOcean(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        BindState state;
        const RHI::Pipeline& pipeline = m_underwater ? *m_ocean.transparentBack : *m_ocean.transparent;
        DrawTiles(commands, state, frameIndex, OceanPass, pipeline);
        // Eau des rivières : le même programme, ses propres sommets, un appel (après les tuiles : leur eau est derrière
        // ou ailleurs).
        if (m_riverData != NoRiverData) {
            BindPipeline(commands, state, frameIndex, pipeline);
            const RHI::BindGroup* group = m_groundGroup ? m_groundGroup : &m_models->GetWhiteGroup();
            if (group != state.group) {
                state.group = group;
                commands.SetBindGroup(0, *group);
            }
            const DrawParams params{{1.0f, 1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}, 0u, 0.0f, 1u, 0.0f, 1.0f, 0.0f, 0.0f, 0u, 0u, {}};
            commands.PushConstants(&params, sizeof(params));
            m_rivers->Bind(commands, frameIndex);
            commands.DrawIndexed(m_rivers->GetIndexCount(frameIndex), 0, static_cast<std::uint32_t>(m_drawData.size()) + m_riverData);
        }
    }

    std::array<const RHI::BindGroupLayout*, 3> MeshRenderer::GetSceneLayouts() const {
        return {&m_models->GetGroundLayout(), m_frameLayout.get(), &m_models->GetSceneLayout()};
    }

    void MeshRenderer::BindScene(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        // Les textures du sol quand elles sont prêtes : le sol touché par un rayon de reflet les lit (même forme de
        // groupe que le blanc).
        commands.SetBindGroup(0, m_groundGroup ? *m_groundGroup : m_models->GetWhiteGroup());
        commands.SetBindGroup(1, *m_frameGroups[frameIndex]);
        commands.SetBindGroup(2, m_models->GetSceneGroup());
    }

    void MeshRenderer::DrawTransparent(RHI::CommandList& commands, std::uint32_t frameIndex) const {
        BindState state;
        DrawBatches(commands, state, frameIndex, TransparentModelPass);
    }
}
