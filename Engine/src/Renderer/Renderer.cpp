#include "Flux/Renderer/Renderer.hpp"

#include "Flux/Core/JobSystem.hpp"
#include "Flux/Core/Log.hpp"
#include "Flux/Graphics/Camera.hpp"
#include "Flux/Platform/Window.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Renderer/EnvironmentRenderer.hpp"
#include "Renderer/ExposureRenderer.hpp"
#include "Renderer/AmbientOcclusionRenderer.hpp"
#include "Renderer/ContactShadowRenderer.hpp"
#include "Renderer/GpuIdleTracker.hpp"
#include "Renderer/LightingRenderer.hpp"
#include "Renderer/DecalRenderer.hpp"
#include "Renderer/LawnTestRenderer.hpp"
#include "Renderer/LitterRenderer.hpp"
#include "Renderer/MeshRenderer.hpp"
#include "Renderer/OverlayRenderer.hpp"
#include "Planetology/CloudRenderer.hpp"
#include "Planetology/PlanetTileCompute.hpp"
#include "Renderer/PostRenderer.hpp"
#include "Renderer/RayReflectionRenderer.hpp"
#include "Renderer/RayShadowRenderer.hpp"
#include "Flux/Renderer/RHI/RHI.hpp"
#include "Renderer/RenderGraph.hpp"
#include "Renderer/SkyRenderer.hpp"
#include "Renderer/TemporalView.hpp"
#include "Renderer/ToneCurve.hpp"
#include "Renderer/ThrusterRenderer.hpp"
#include "Renderer/TracerRenderer.hpp"
#include "Renderer/WorldScreenRenderer.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace Flux {
    namespace {
        // Profondeur 32 bits flottante : obligatoire pour que le reverse-Z tienne l'échelle galaxie.
        constexpr RHI::Format DepthFormat = RHI::Format::D32Float;

        // Décalages d'un sous-pixel de l'anticrénelage : 8 points de la suite de Halton (bases 2 et 3), bien répartis
        // dans le pixel, puis on recommence. Plus de points lisseraient un peu mieux les bords presque droits, au prix
        // d'un scintillement plus lent à disparaître.
        constexpr std::uint32_t JitterPhases = 8;
        // Durée d'une image annoncée à FSR quand il n'y a pas d'image précédente (ms).
        constexpr float DefaultFrameMilliseconds = 1000.0f / 60.0f;
        // Au-delà (m) d'une image à l'autre, la caméra a sauté (changement de scène, téléportation) : rien à reprendre.
        // En vol à 100 km/s, elle avance de 2 km par image : la reprojection suit encore.
        constexpr double MaxTemporalJump = 1.0e5;

        float Halton(std::uint32_t index, std::uint32_t base) {
            float result = 0.0f;
            float fraction = 1.0f;
            for (; index > 0; index /= base) {
                fraction /= static_cast<float>(base);
                result += fraction * static_cast<float>(index % base);
            }
            return result;
        }

        // Inverse de la vue et de la projection (reverse-Z infini) de Camera, sans inversion générale : la vue est une
        // rotation (sa transposée), la projection s'inverse terme à terme.
        Math::Matrix4f InverseViewProjection(const Camera& camera, float aspect) {
            const float f = 1.0f / std::tan(0.5f * camera.verticalFov);
            Math::Matrix4f inverseProjection;
            inverseProjection.columns[0] = {aspect / f, 0.0f, 0.0f, 0.0f};
            inverseProjection.columns[1] = {0.0f, -1.0f / f, 0.0f, 0.0f};
            inverseProjection.columns[2] = {0.0f, 0.0f, 0.0f, 1.0f / camera.nearPlane};
            inverseProjection.columns[3] = {0.0f, 0.0f, -1.0f, 0.0f};
            const Math::Vector3f right = camera.GetRight();
            const Math::Vector3f up = camera.GetUp();
            const Math::Vector3f forward = camera.GetForward();
            Math::Matrix4f inverseView;
            inverseView.columns[0] = {right.x, right.y, right.z, 0.0f};
            inverseView.columns[1] = {up.x, up.y, up.z, 0.0f};
            inverseView.columns[2] = {-forward.x, -forward.y, -forward.z, 0.0f};
            inverseView.columns[3] = {0.0f, 0.0f, 0.0f, 1.0f};
            return inverseView * inverseProjection;
        }

        // Constantes de la grille au sol (plan y = 0 du monde, secteur 0) vue de la caméra.
        PostRenderer::GridParams MakeGridParams(const Camera& camera, float aspect, const Math::Matrix4f& viewProjection) {
            // Le motif se répète tous les 100 m : la caméra modulo 1000 m garde la précision des float loin de l'origine.
            const Math::Vector3d position = Math::Delta(Math::WorldPosition{}, camera.position);
            const auto pattern = [](double value) { return static_cast<float>(std::fmod(value, 1000.0)); };
            // Les axes ne se voient que près de l'origine : au-delà, leur position peut perdre en précision.
            const auto axis = [](double value) { return static_cast<float>(std::clamp(value, -1.0e7, 1.0e7)); };
            const float height = static_cast<float>(position.y);
            const std::array<std::array<float, 4>, 4>& c = viewProjection.columns;
            PostRenderer::GridParams params{};
            params.inverseViewProjection = InverseViewProjection(camera, aspect);
            params.depthRow = {c[0][2], c[1][2], c[2][2], c[3][2]};
            params.wRow = {c[0][3], c[1][3], c[2][3], c[3][3]};
            params.camera = {pattern(position.x), height, pattern(position.z), 0.0f};
            // Plus la caméra est haute, plus loin la grille reste visible.
            params.axes = {axis(position.x), std::max(150.0f, 40.0f * std::abs(height)), axis(position.z), 0.0f};
            return params;
        }

        using Clock = std::chrono::steady_clock;
        double Milliseconds(Clock::duration duration) {
            return std::chrono::duration<double, std::milli>(duration).count();
        }
    }

    // Une vue de rendu : une scène vue par une caméra, avec tout ce qui ne vaut que pour elle. Ses renderers (ciel,
    // objets, nuages, éclairage…), ses textures de travail, son graphe et ses historiques (anticrénelage ou FSR,
    // exposition, nuages) : deux vues n'écrivent jamais dans les mêmes. Son image : la carte d'ombres, puis la scène
    // (opaques, fond du ciel et soleil, océan, nuages, transparents, flammes) dans une image HDR à la taille de rendu
    // (sa zone, ou moins quand FSR l'agrandit), son anticrénelage ou FSR, son bloom, et la passe principale vers la
    // fenêtre : la scène avec la courbe de tons dans sa zone (PostRenderer), puis l'interface (OverlayRenderer) sur
    // toute la fenêtre. Le périphérique, l'interface et le rythme des images sont à Renderer::Impl, commun aux vues.
    // Aucune API graphique ici : tout passe par le RHI.
    // Coût d'une vue de plus : ses renderers et leur mémoire vidéo (le cache des modèles compris, pour l'instant).
    namespace {
    struct RenderView {
        RHI::Device* device = nullptr;      // à Renderer::Impl, qui le détruit après les vues
        OverlayRenderer* overlay = nullptr; // de même ; l'interface est dessinée par la vue principale
        std::unique_ptr<SkyRenderer> sky;
        std::unique_ptr<EnvironmentRenderer> environment;
        std::unique_ptr<ExposureRenderer> exposure;
        std::unique_ptr<MeshRenderer> meshes;
        std::unique_ptr<ThrusterRenderer> thrusters;
        std::unique_ptr<TracerRenderer> tracers;
        std::span<const Projectile> projectiles; // tableaux de l'appelant (Renderer::SetProjectiles)
        std::span<const Impact> impacts;
        std::span<const DebugLine> debugLines; // de même (Renderer::SetDebugLines)
        std::unique_ptr<PostRenderer> post;
        std::unique_ptr<Planetology::CloudRenderer> clouds;
        std::unique_ptr<LightingRenderer> lighting;    // modèles opaques, après la passe « G-buffer »
        std::unique_ptr<LitterRenderer> litter;        // litière au pied des arbres, sur le G-buffer
        std::unique_ptr<LawnTestRenderer> lawnTest;    // herbe instanciée (essai)
        std::unique_ptr<DecalRenderer> decals;         // décalcomanies, sur le G-buffer
        std::unique_ptr<RayShadowRenderer> rayShadows; // nul sans ray tracing
        std::unique_ptr<RayReflectionRenderer> rayReflections; // de même
        std::unique_ptr<AmbientOcclusionRenderer> ambientOcclusion; // GTAO, entre le G-buffer et l'éclairage
        std::unique_ptr<ContactShadowRenderer> contactShadows;      // de même, sans ombres en rayons
        // Après meshes (ses modèles) : détruit avant lui ; l'interface (sa police) est détruite après les vues.
        std::unique_ptr<WorldScreenRenderer> worldScreens;
        // FSR : créé pour la taille de la vue quand un mode FSR est choisi, libéré en Natif (sa mémoire vidéo).
        std::unique_ptr<RHI::Upscaler> upscaler;
        RHI::Extent upscalerExtent;
        bool upscalerFailed = false; // DLL absente ou GPU refusé : Natif jusqu'à la fermeture, dit une fois
        // Réglages de la vue : Renderer les donne à toutes les vues (une vue d'aperçu pourra garder les siens).
        std::filesystem::path assetsDirectory;
        Math::LinearColor clearColor{0.02f, 0.02f, 0.05f, 1.0f};
        float bloom = Renderer::DefaultBloom; // 0 : sans bloom
        bool temporalAA = true;
        Upscaling upscaling = DefaultUpscaling;
        float sharpness = DefaultSharpness;
        TextureDetail textureDetail;
        RHI::Extent renderExtent; // de la dernière image
        Clock::time_point previousFrame;
        JobSystem* jobs = nullptr; // Renderer::SetJobSystem
        bool workersActive = true; // fils pris à cette image (Renderer::Impl::ChooseWorkers)
        // Anticrénelage : numéro de l'image (décalage, bruits) et caméra de l'image précédente.
        std::uint32_t temporalFrame = 0;
        bool hasPrevious = false;
        float previousPreExposure = 1.0f; // de la dernière image où la scène a été dessinée (historiques)
        Math::Matrix4f previousViewProjection;
        Math::WorldPosition previousPosition;
        Math::Vector2f sceneViewportMin; // en pixels ; vide : toute la fenêtre
        Math::Vector2f sceneViewportMax;
        bool sceneVisible = true; // false : seule l'interface est dessinée (éditeur d'interface, menu opaque)
        bool sceneShown = true;   // SetSceneVisible
        bool sceneCovered = false; // SetSceneCovered
        bool grid = false;        // grille au sol de l'éditeur
        // Vue de plus (Renderer::CreateView) : dessinée dans `output`, que l'interface de la vue principale montre
        // (outputId), et seulement aux images où elle est demandée (Renderer::DrawView : requestScene).
        bool offscreen = false;
        std::unique_ptr<RHI::Texture> output;
        RHI::Extent outputExtent;
        UI::TextureId outputId = UI::FontTexture;
        bool outputDrawn = false; // l'image a été dessinée au moins une fois (sinon son contenu est indéfini)
        // Renderer::ReadViewImage : copie de l'image demandée à la prochaine image dessinée, relue par le CPU quand
        // le GPU a fini cette image (son numéro revient), puis gardée pour TakeViewImage.
        bool readRequested = false;
        struct PendingRead
        {
            std::unique_ptr<RHI::Buffer> buffer;
            std::uint32_t frameIndex = 0;
            RHI::Extent extent;
        };
        std::optional<PendingRead> pendingRead;
        std::optional<ImageData> readImage;
        const Scene* requestScene = nullptr;
        const Camera* requestCamera = nullptr;
        // Mesures de la vue ; celles de l'image entière (attentes, présentation) vont dans celles de la vue principale.
        RenderTimings timings;
        // L'image décrite une fois (BuildGraph), jouée à chaque image avec l'état de l'image ci-dessous.
        RenderGraph graph;
        struct FrameState
        {
            std::uint32_t index = 0;
            std::uint32_t serial = 0; // presentedFrame de cette image
            RHI::Rect scene3d;
            RHI::Extent view; // taille calculée : celle de scene3d, plus une marge en FSR (PrepareView)
            RHI::Extent render; // taille de rendu
            float exposure = 1.0f;
            // Multiplie la lumière écrite dans l'image de la scène (Radiance dans shaders/Mesh.slang) : l'exposition
            // elle-même, la scène arrive déjà exposée (gris moyen vers 0,18), loin du plafond des 16 bits. Composite
            // n'applique plus que exposure / preExposure.
            float preExposure = 1.0f;
            bool autoExposure = false; // mesure de la lumière à cette image (ExposureRenderer)
            bool cameraInAir = false;  // dans l'atmosphère d'une planète : son ciel compte dans la mesure de la lumière
            TemporalView temporal;
            Math::Matrix4f reprojection = Math::Matrix4f::Identity();
            PostRenderer::GridParams gridParams{};
            std::uint32_t cloudCopy = 0; // exemplaire de l'historique des nuages écrit à cette image
            std::uint32_t reflectionCopy = 0; // de même pour l'historique des reflets en rayons
            bool fsr = false;           // FSR agrandit cette image (sinon anticrénelage, ou rien)
            RHI::UpscaleInputs upscale; // ses paramètres, textures remplies par sa passe
            AmbientOcclusionRenderer::Settings occlusion; // réglages du ciel de la scène
            ContactShadowRenderer::Settings contact;
        };
        FrameState frame;
        // Textures de travail du graphe.
        struct Targets
        {
            RenderGraph::ResourceId sceneColor = 0;
            RenderGraph::ResourceId motion = 0;
            RenderGraph::ResourceId fullMotion = 0;
            RenderGraph::ResourceId reactive = 0;
            RenderGraph::ResourceId sceneDepth = 0;
            RenderGraph::ResourceId history = 0;
            RenderGraph::ResourceId windowDepth = 0;
            RenderGraph::ResourceId cloudLight = 0;
            RenderGraph::ResourceId cloudDistances = 0;
            RenderGraph::ResourceId cloudHistory = 0;
            // G-buffer des modèles opaques (LightingRenderer::BaseFormat et suivants).
            RenderGraph::ResourceId gbufferBase = 0;
            RenderGraph::ResourceId gbufferNormals = 0;
            RenderGraph::ResourceId gbufferSurface = 0;
            RenderGraph::ResourceId decalNormals = 0; // copies lues par les décalcomanies (DecalRenderer)
            RenderGraph::ResourceId decalKind = 0;
            // Occlusion ambiante, brute puis lissée (AmbientOcclusionRenderer::WorkFormat).
            RenderGraph::ResourceId occlusionRaw = 0;
            RenderGraph::ResourceId occlusion = 0;
            RenderGraph::ResourceId contactShadows = 0; // ContactShadowRenderer::MaskFormat
            // Ray tracing seulement (sinon 0) : lumière du soleil à part, puis rayons et lissages (RayShadowRenderer).
            RenderGraph::ResourceId sceneSun = 0;
            RenderGraph::ResourceId rays = 0;
            RenderGraph::ResourceId rayRows = 0;
            RenderGraph::ResourceId rayMask = 0;
            // Reflets en rayons (RayReflectionRenderer::WorkFormat) : rayon et poids écrits par l'éclairage, lissé,
            // historique.
            RenderGraph::ResourceId reflectionRays = 0;
            RenderGraph::ResourceId reflectionWeight = 0;
            RenderGraph::ResourceId reflectionFiltered = 0;
            RenderGraph::ResourceId reflectionHistory = 0;
        };
        Targets targets;


        // Textures de la vue 3D et de rendu à leur taille ; recréées, PostRenderer et
        // CloudRenderer refont leurs groupes.
        std::expected<void, std::string> ResizeViewTargets(RHI::Extent view, RHI::Extent render) {
            auto viewResized = graph.ResizeTextures(*device, RenderGraph::TextureSize::View, view);
            if (!viewResized) {
                return std::unexpected(viewResized.error());
            }
            auto renderResized = graph.ResizeTextures(*device, RenderGraph::TextureSize::Render, render);
            if (!renderResized) {
                return std::unexpected(renderResized.error());
            }
            if (!*viewResized && !*renderResized) {
                return {};
            }
            exposure->Bind(*graph.GetTexture(targets.sceneColor), graph.GetTexture(targets.sceneDepth));
            lighting->Bind({.depth = graph.GetTexture(targets.sceneDepth), .base = graph.GetTexture(targets.gbufferBase),
                            .normals = graph.GetTexture(targets.gbufferNormals),
                            .surface = graph.GetTexture(targets.gbufferSurface),
                            .color = graph.GetTexture(targets.sceneColor),
                            .sun = rayShadows ? graph.GetTexture(targets.sceneSun) : nullptr,
                            .ambientOcclusion = graph.GetTexture(targets.occlusion),
                            .contactShadows = graph.GetTexture(targets.contactShadows),
                            .reflectionRays = rayShadows ? graph.GetTexture(targets.reflectionRays) : nullptr,
                            .reflectionWeight = rayShadows ? graph.GetTexture(targets.reflectionWeight) : nullptr,
                            .motion = graph.GetTexture(targets.motion)});
            litter->Bind({.depth = graph.GetTexture(targets.sceneDepth), .normals = graph.GetTexture(targets.gbufferNormals),
                          .surface = graph.GetTexture(targets.gbufferSurface)});
            decals->Bind({.depth = graph.GetTexture(targets.sceneDepth), .base = graph.GetTexture(targets.gbufferBase),
                          .normals = graph.GetTexture(targets.gbufferNormals),
                          .normalsCopy = graph.GetTexture(targets.decalNormals), .kindCopy = graph.GetTexture(targets.decalKind)});
            ambientOcclusion->Bind({.depth = graph.GetTexture(targets.sceneDepth), .base = graph.GetTexture(targets.gbufferBase),
                                    .normals = graph.GetTexture(targets.gbufferNormals),
                                    .raw = graph.GetTexture(targets.occlusionRaw), .filtered = graph.GetTexture(targets.occlusion)});
            contactShadows->Bind({.depth = graph.GetTexture(targets.sceneDepth), .base = graph.GetTexture(targets.gbufferBase),
                                  .normals = graph.GetTexture(targets.gbufferNormals),
                                  .mask = graph.GetTexture(targets.contactShadows)});
            if (rayShadows) {
                rayShadows->Bind({.depth = graph.GetTexture(targets.sceneDepth), .sun = graph.GetTexture(targets.sceneSun),
                                  .rays = graph.GetTexture(targets.rays), .rows = graph.GetTexture(targets.rayRows),
                                  .mask = graph.GetTexture(targets.rayMask)});
                rayReflections->Bind({.depth = graph.GetTexture(targets.sceneDepth),
                                      .normals = graph.GetTexture(targets.gbufferNormals),
                                      .motion = graph.GetTexture(targets.motion),
                                      .rays = graph.GetTexture(targets.reflectionRays),
                                      .weight = graph.GetTexture(targets.reflectionWeight),
                                      .filtered = graph.GetTexture(targets.reflectionFiltered),
                                      .history = {graph.GetCopy(targets.reflectionHistory, 0), graph.GetCopy(targets.reflectionHistory, 1)},
                                      .color = graph.GetTexture(targets.sceneColor)});
            }
            clouds->Bind({.sceneDepth = graph.GetTexture(targets.sceneDepth),
                          .light = graph.GetTexture(targets.cloudLight),
                          .distances = graph.GetTexture(targets.cloudDistances),
                          .history = {graph.GetCopy(targets.cloudHistory, 0), graph.GetCopy(targets.cloudHistory, 1)}});
            return post->Bind({.scene = graph.GetTexture(targets.sceneColor),
                               .depth = graph.GetTexture(targets.sceneDepth),
                               .motion = graph.GetTexture(targets.motion),
                               .fullMotion = graph.GetTexture(targets.fullMotion),
                               .history = {graph.GetCopy(targets.history, 0), graph.GetCopy(targets.history, 1)}});
        }

        // FSR prêt pour une vue de `view` si un mode FSR est choisi (créé, ou recréé quand la vue change de taille),
        // libéré sinon. false : Natif à cette image.
        bool PrepareUpscaler(RHI::Extent view) {
            const bool wanted = IsFsr(upscaling) && !upscalerFailed;
            if (upscaler && (!wanted || upscalerExtent != view)) {
                device->WaitIdle(); // les images en vol s'en servent peut-être encore
                upscaler.reset();
            }
            if (!wanted || upscaler) {
                return wanted;
            }
            auto created = device->CreateUpscaler(view);
            if (!created) {
                Log::Warning("FSR indisponible ({}) : rendu en Natif", created.error());
                upscalerFailed = true;
                return false;
            }
            upscaler = std::move(*created);
            upscalerExtent = view;
            return true;
        }

        // Rectangle de la scène (en pixels entiers), borné à la fenêtre : la vue 3D de l'éditeur, ou toute la fenêtre.
        RHI::Rect SceneRect() const {
            if (offscreen) {
                return {0, 0, outputExtent.width, outputExtent.height};
            }
            const RHI::Extent extent = device->GetSwapchainExtent();
            const auto clampTo = [](float value, std::uint32_t limit) {
                return static_cast<std::int32_t>(std::clamp(std::round(value), 0.0f, static_cast<float>(limit)));
            };
            const std::int32_t x0 = clampTo(sceneViewportMin.x, extent.width);
            const std::int32_t y0 = clampTo(sceneViewportMin.y, extent.height);
            const std::int32_t x1 = clampTo(sceneViewportMax.x, extent.width);
            const std::int32_t y1 = clampTo(sceneViewportMax.y, extent.height);
            if (x1 - x0 < 1 || y1 - y0 < 1) {
                return {0, 0, extent.width, extent.height};
            }
            return {x0, y0, static_cast<std::uint32_t>(x1 - x0), static_cast<std::uint32_t>(y1 - y0)};
        }

        // Prépare les renderers pour la caméra (envois au GPU, calculs de l'image). Avant Record, à chaque image.
        bool Prepare(const Scene& scene, const Camera& sceneCamera, Entity hidden, std::uint32_t frameIndex) {
            PrepareView();
            // Angle élargi de la marge de FSR : la scène visible garde exactement son cadrage, donc le clic et les
            // repères de l'interface, calculés sans cette marge, tombent toujours juste.
            Camera camera = sceneCamera;
            camera.verticalFov = WidenFov(camera.verticalFov, frame.scene3d.height, frame.view.height);
            const float aspect = static_cast<float>(frame.view.width) / static_cast<float>(frame.view.height);
            const Math::Matrix4f viewProjection = camera.GetProjectionMatrix(aspect) * camera.GetViewMatrix();
            PrepareTemporal(camera, aspect, viewProjection);
            frame.exposure = 1.0f;
            frame.preExposure = 1.0f;
            frame.autoExposure = false;
            if (sceneVisible) {
                if (!PrepareScene(scene, camera, aspect, hidden, frameIndex)) {
                    return false;
                }
                CollectStats();
                if (grid) {
                    frame.gridParams = MakeGridParams(camera, aspect, viewProjection);
                }
            }
            frame.index = frameIndex;
            frame.upscale.nearPlane = camera.nearPlane;
            frame.upscale.verticalFov = camera.verticalFov;
            return true;
        }

        // Enregistre les commandes de l'image (le graphe). serial : numéro de l'image présentée (tramage).
        void Record(RHI::CommandList& commands, std::uint32_t serial, GpuStamps stamps, JobSystem* workers) {
            frame.serial = serial;
            graph.Execute(commands, stamps, workers);
            timings.recordLists = graph.GetListCount();
            timings.asyncPasses = graph.GetAsyncPassCount();
        }

        // Heures du GPU relues pour l'image qu'il vient de finir.
        void ReadGpuTimings() {
            timings.gpu = graph.ReadTimings(device->GetTimestamps());
            timings.gpuFrame = graph.ReadFrameMilliseconds(device->GetTimestamps());
        }
        // Ombres de contact calculées à cette image : réglées, et pas d'ombres en rayons (elles voient déjà ces contacts).
        bool ContactShadowsActive() const {
            const bool rays = rayShadows && meshes->AreRayShadowsActive() && meshes->GetSceneStructure(frame.index);
            return sceneVisible && contactShadows->IsActive() && !rays;
        }

        // Zone de la scène dans la fenêtre, FSR et taille de rendu de l'image.
        void PrepareView() {
            frame.scene3d = SceneRect();
            RHI::Extent view{frame.scene3d.width, frame.scene3d.height};
            // Vue multiple de FsrViewAlignment ; ce qui dépasse, réparti autour de la scène, est coupé par le cadrage de
            // l'image finale.
            if (IsFsr(upscaling) && !upscalerFailed) {
                view = {AlignFsrView(view.width), AlignFsrView(view.height)};
            }
            frame.view = view;
            frame.fsr = sceneVisible && PrepareUpscaler(view);
            // Comme FSR la calcule : la vue divisée par le rapport du mode, arrondie en dessous.
            const float scale = frame.fsr ? GetRenderScale(upscaling) : 1.0f;
            frame.render = {std::max(1u, static_cast<std::uint32_t>(static_cast<float>(view.width) * scale)),
                            std::max(1u, static_cast<std::uint32_t>(static_cast<float>(view.height) * scale))};
            renderExtent = frame.render;
            const Clock::time_point now = Clock::now();
            frame.upscale.renderSize = frame.render;
            frame.upscale.sharpness = sharpness;
            frame.upscale.frameMilliseconds = previousFrame == Clock::time_point{}
                                                  ? DefaultFrameMilliseconds
                                                  : static_cast<float>(Milliseconds(now - previousFrame));
            previousFrame = now;
        }

        // Anticrénelage et FSR : décalage de l'image d'une fraction de pixel, et reprojection vers l'image précédente.
        void PrepareTemporal(const Camera& camera, float aspect, const Math::Matrix4f& viewProjection) {
            TemporalView& temporal = frame.temporal;
            temporal = {};
            if (frame.fsr) {
                temporal.mipScale = GetMipScale(upscaling, textureDetail.color);
                temporal.reliefMipScale = GetMipScale(upscaling, textureDetail.relief);
            }
            frame.reprojection = Math::Matrix4f::Identity();
            if (sceneVisible) {
                const Math::Vector3d moved = Math::Delta(previousPosition, camera.position);
                temporal.continuous = hasPrevious && Math::Length(moved) < MaxTemporalJump;
                temporal.history = (temporalAA || frame.fsr) && temporal.continuous;
                if (temporal.continuous) {
                    temporal.previousViewProjection = previousViewProjection;
                    temporal.cameraDelta = Math::Vector3f(moved);
                    // Un pixel et sa profondeur -> relatif à la caméra -> relatif à l'ancienne -> son clip d'alors.
                    frame.reprojection = previousViewProjection * Math::Matrix4f::Translation(temporal.cameraDelta)
                                       * InverseViewProjection(camera, aspect);
                }
                if (temporalAA || frame.fsr) {
                    ++temporalFrame;
                    // FSR veut plus de décalages quand l'image est plus réduite (8 fois le rapport au carré).
                    const std::uint32_t phases = frame.fsr ? upscaler->GetJitterPhaseCount(frame.render.width) : JitterPhases;
                    const std::uint32_t phase = temporalFrame % phases + 1; // Halton(0) vaut 0 : sauté
                    // En pixels de rendu, x vers la droite, y vers le bas (comme les uv et le clip space de Vulkan).
                    const float jitterX = Halton(phase, 2) - 0.5f;
                    const float jitterY = Halton(phase, 3) - 0.5f;
                    temporal.jitter = {2.0f * jitterX / static_cast<float>(frame.render.width),
                                       2.0f * jitterY / static_cast<float>(frame.render.height)};
                    temporal.noiseFrame = temporalFrame;
                    frame.upscale.jitterX = jitterX;
                    frame.upscale.jitterY = jitterY;
                }
            }
            frame.upscale.reset = !temporal.continuous;
            hasPrevious = sceneVisible;
            previousViewProjection = viewProjection;
            previousPosition = camera.position;
        }

        // Ciel, objets, nuages, flammes et traçantes préparés pour la caméra (envois au GPU, calculs de l'image).
        bool PrepareScene(const Scene& scene, const Camera& camera, float aspect, Entity hidden, std::uint32_t frameIndex) {
            if (auto resized = ResizeViewTargets(frame.view, frame.render); !resized) {
                Log::Error("{}", resized.error());
                return false;
            }
            const TemporalView& temporal = frame.temporal;
            if (!temporalAA && !frame.fsr) {
                post->SkipTemporal();
            }
            const float renderHeight = static_cast<float>(frame.render.height);
            const Clock::time_point skyStart = Clock::now();
            // L'exposition d'abord : toute la lumière de la scène en est multipliée (pré-exposition).
            const Exposure::Settings exposureSettings = SkyRenderer::GetExposureSettings(scene, camera);
            frame.autoExposure = exposureSettings.automatic;
            frame.exposure = exposure->Update(exposureSettings, frame.upscale.frameMilliseconds * 0.001f, !temporal.continuous,
                                              frameIndex);
            frame.preExposure = frame.exposure;
            frame.temporal.historyExposure = frame.preExposure / previousPreExposure;
            previousPreExposure = frame.preExposure;
            frame.upscale.preExposure = frame.preExposure;
            timings.exposure = frame.exposure;
            timings.sceneLuminance = exposure->GetLuminance();
            sky->SetJobSystem(jobs);
            SkyLighting skyLighting = sky->Prepare(scene, camera, aspect, renderHeight, assetsDirectory, frame.preExposure, frameIndex);
            frame.occlusion = {.radius = skyLighting.occlusionRadius, .intensity = skyLighting.occlusionIntensity,
                               .falloff = skyLighting.occlusionFalloff};
            frame.contact = {.length = skyLighting.contactShadowLength, .thickness = skyLighting.contactShadowThickness};
            frame.cameraInAir = skyLighting.atmosphere.scale[1] > 0.0f;
            environment->Prepare(skyLighting.environmentSource, frameIndex);
            skyLighting.environment = &environment->GetReflections();
            skyLighting.irradiance = &environment->GetIrradiance();
            skyLighting.environmentSampler = &environment->GetSampler();
            skyLighting.environmentMips = environment->GetReflectionMips();
            timings.prepareSky = Milliseconds(Clock::now() - skyStart);
            JobSystem* workers = workersActive ? jobs : nullptr;
            // Les traçantes ne lisent que leurs projectiles : préparées sur un autre fil pendant les objets.
            JobCounter tracersDone;
            const auto prepareTracers = [this, &camera, aspect, renderHeight, frameIndex] {
                tracers->Prepare(projectiles, impacts, debugLines, camera, aspect, renderHeight, frame.temporal.jitter, frame.preExposure,
                                 frameIndex);
            };
            if (workers) {
                workers->Run(tracersDone, prepareTracers);
            }
            meshes->SetJobSystem(workers);
            meshes->SetBurstJobSystem(jobs); // les tuiles de planète, même sans les fils (V-Sync : jusqu'à 21 ms sur un fil)
            // Niveaux de détail comptés en pixels de l'image affichée : FSR y reconstruit les détails, la taille de
            // rendu (1,7 fois plus petite en « Équilibré ») simplifiait les modèles trop près.
            meshes->SetViewHeight(static_cast<float>(frame.view.height));
            meshes->Prepare(scene, camera, aspect, hidden, skyLighting, temporal, assetsDirectory, frameIndex);
            sky->SetUnderwater(frameIndex, meshes->GetOcean().GetUnderwaterFrame());
            // Après les entités : elles disent quels écrans sont dans le champ.
            if (!worldScreens->Upload(frameIndex)) {
                return false;
            }
            const MeshRenderer::PrepareTimes& parts = meshes->GetPrepareTimes();
            timings.prepareEntities = parts.entities;
            timings.prepareGround = parts.ground;
            timings.prepareGroundVisit = parts.groundVisit;
            timings.prepareGroundTiles = parts.groundTiles;
            timings.prepareTrees = parts.trees;
            timings.prepareUploads = parts.uploads;
            if (!meshes->HasClouds() || !temporal.continuous) {
                clouds->ResetHistory(); // les passes des nuages sautées, ou la caméra a sauté
            }
            if (rayReflections && (!meshes->AreRayReflectionsActive() || !temporal.continuous)) {
                rayReflections->ResetHistory(); // de même pour les reflets en rayons
            }
            clouds->SetCameraHeight(meshes->GetCloudHeight());
            thrusters->Prepare(meshes->GetThrusters(), camera, aspect, temporal.jitter, temporal.noiseFrame, frame.preExposure);
            lawnTest->Prepare(frameIndex);
            decals->Prepare(meshes->GetDecals(), camera, assetsDirectory, frameIndex);
            if (workers) {
                workers->Wait(tracersDone);
            } else {
                prepareTracers();
            }
            return true;
        }

        // Compteurs des renderers recopiés pour le panneau Moteur.
        void CollectStats() {
            const OcclusionCulling::Stats occlusion = meshes->GetOcclusionStats();
            timings.occlusionTested = occlusion.tested;
            timings.occlusionHidden = occlusion.hidden;
            const MeshRenderer::MeshletStats meshlets = meshes->GetMeshletStats();
            timings.modelMeshlets = meshlets.sent;
            timings.modelMeshletsDrawn = meshlets.drawn;
            timings.modelMeshShaders = meshlets.meshShaders;
            const RayTracingScene::Stats rays = meshes->GetRayTracingStats();
            timings.rayTracing = meshes->HasRayTracing();
            timings.rayInstances = rays.instances;
            timings.rayModels = rays.models;
            timings.rayModelsBuilt = rays.built;
            timings.rayModelsWaiting = rays.waiting;
            timings.rayModelBytes = rays.modelBytes;
            timings.raySceneBytes = rays.sceneBytes;
            const MeshRenderer::PlanetTileStats tiles = meshes->GetPlanetTileStats();
            timings.planetTiles = tiles.drawn;
            timings.planetOceanTiles = tiles.ocean;
            timings.planetStoredTiles = tiles.stored;
            timings.planetPendingTiles = tiles.pending;
            timings.planetComputedTiles = tiles.computed;
            timings.groundMeshThreads = tiles.meshThreads;
            timings.grassTiles = meshes->GetGrassTileCount();
            timings.grassMeshShaders = meshes->IsGrassMeshPath();
            timings.lawnPatches = lawnTest->GetStats().patches;
            timings.lawnTriangles = lawnTest->GetStats().triangles;
            timings.terrainShadowTiles = tiles.terrainShadowTiles;
            timings.terrainShadowTriangles = tiles.terrainShadowTriangles;
            timings.shadowTiles = tiles.shadowTiles;
            timings.shadowTriangles = tiles.shadowTriangles;
            timings.groundTexturesLoading = tiles.groundLoading;
            timings.modelsLoading = static_cast<std::uint32_t>(meshes->GetModels().GetLoadingCount());
            timings.planetTileCapacity = Planetology::PlanetTileCompute::MaxPages * Planetology::PlanetTileCompute::TilesPerPage;
            using Planetology::VegetationRenderer;
            const VegetationRenderer::Stats vegetation = meshes->GetTrees().GetVegetation().GetStats();
            timings.trees = {vegetation.trees[VegetationRenderer::Near], vegetation.trees[VegetationRenderer::Middle],
                             vegetation.trees[VegetationRenderer::Far]};
            timings.shadowTrees = 0;
            for (std::uint32_t c = 0; c < ShadowCascadeCount; ++c) {
                timings.shadowTrees += vegetation.trees[VegetationRenderer::Shadow + c];
            }
            timings.treePlains = vegetation.plains;
            timings.pendingTreePlains = vegetation.pending;
            timings.aheadTreePlains = vegetation.ahead;
            timings.sownTreePlains = vegetation.sown;
            timings.hiddenTrees = vegetation.hidden;
        }
        // L'image, dans l'ordre : calculs du GPU (tuiles, arbres, objets cachés), textures du ciel, carte d'ombres,
        // scène HDR, pyramide de profondeur, anticrénelage, bloom, puis l'image de la fenêtre (scène avec la courbe de
        // tons, grille, interface). Sans scène (éditeur d'interface), seule l'interface.
        std::expected<void, std::string> BuildGraph() {
            using Lifetime = RenderGraph::Lifetime;
            const auto cpu = graph.AddResource("données envoyées par le CPU", Lifetime::External);
            // Gardées d'une image à l'autre : tuiles calculées une fois, ciel et tables de l'air recalculés quand ils
            // changent, cascades lointaines des ombres redessinées une image sur deux, pyramide et historique de
            // l'image précédente.
            const auto tiles = graph.AddResource("tuiles de planète", Lifetime::Previous);
            const auto pyramid = graph.AddResource("pyramide de profondeur", Lifetime::Previous);
            const auto culled = graph.AddResource("arbres et objets retenus");
            const auto impostors = graph.AddResource("imposteurs des arbres"); // atlas de TreeImpostors
            // Textures du ciel et des ombres, à leurs renderers : le graphe pose leurs barrières, seulement avec une scène.
            const auto texture = [this](const char* name, Lifetime lifetime, auto source) {
                return graph.AddTexture(name, lifetime, [this, source]() -> const RHI::Texture* {
                    return sceneVisible ? source() : nullptr;
                });
            };
            const auto skyBackground = texture("fond du ciel", Lifetime::Previous, [this] { return &sky->GetBackground(); });
            const auto skyRayleigh = texture("ciel : Rayleigh", Lifetime::Previous, [this] { return &sky->GetSkyRayleigh(); });
            const auto skyMie = texture("ciel : Mie", Lifetime::Previous, [this] { return &sky->GetSkyMie(); });
            const auto airRayleigh = texture("air : Rayleigh", Lifetime::Previous, [this] { return &sky->GetAirRayleigh(); });
            const auto airMie = texture("air : Mie", Lifetime::Previous, [this] { return &sky->GetAirMie(); });
            const auto reflections = texture("reflets du ciel", Lifetime::Previous, [this] { return &environment->GetReflections(); });
            const auto irradiance = texture("lumière du ciel", Lifetime::Previous, [this] { return &environment->GetIrradiance(); });
            const auto shadowMap = texture("carte d'ombres", Lifetime::Previous, [this] { return &meshes->GetShadowMap(); });
            const auto terrainShadowMap = texture("ombres du relief", Lifetime::Previous, [this] { return &meshes->GetTerrainShadowMap(); });
            const auto forestShadowMap = texture("ombres des forêts", Lifetime::Previous, [this] { return &meshes->GetTrees().GetForestShadowMap(); });
            // Textures de travail, créées par le graphe à la taille de la vue 3D. Profondeur lisible : l'anticrénelage
            // y retrouve où était chaque point. L'historique a deux exemplaires : l'anticrénelage lit l'un, écrit l'autre.
            using TextureSize = RenderGraph::TextureSize;
            // La scène à la taille de rendu ; l'historique, résultat de l'anticrénelage ou de FSR, à celle de la vue.
            // Image de la scène et lumière du soleil à part aussi écrites en compute (passe « éclairage »).
            targets.sceneColor = graph.CreateTexture("image de la scène", Lifetime::Frame,
                                                     {PostRenderer::SceneFormat, TextureSize::Render, true, true});
            targets.motion = graph.CreateTexture("mouvement", Lifetime::Frame, {PostRenderer::MotionFormat, TextureSize::Render});
            targets.fullMotion = graph.CreateTexture("mouvement complet", Lifetime::Frame, {PostRenderer::MotionFormat, TextureSize::Render});
            targets.reactive = graph.CreateTexture("masque réactif", Lifetime::Frame, {PostRenderer::ReactiveFormat, TextureSize::Render});
            targets.sceneDepth = graph.CreateTexture("profondeur de la scène", Lifetime::Frame, {DepthFormat, TextureSize::Render});
            targets.history = graph.CreateTexture("historique de l'anticrénelage", Lifetime::Previous,
                                                  {PostRenderer::SceneFormat, TextureSize::View, true, true});
            // Vue de plus : à la taille de son image (la vue), pas de la fenêtre.
            targets.windowDepth = graph.CreateTexture("profondeur de la fenêtre", Lifetime::Frame,
                                                      {DepthFormat, offscreen ? TextureSize::View : TextureSize::Window, false});
            // Nuages : ce qu'en voit cette image, puis mêlé à l'historique. À la taille de rendu, la marche n'en remplissant
            // que la moitié sous les nuages (CloudRenderer::GetMarchExtent).
            targets.cloudLight = graph.CreateTexture("nuages", Lifetime::Frame,
                                                     {Planetology::CloudRenderer::LightFormat, TextureSize::Render});
            targets.cloudDistances = graph.CreateTexture("distances des nuages", Lifetime::Frame,
                                                         {Planetology::CloudRenderer::DistanceFormat, TextureSize::Render});
            targets.cloudHistory = graph.CreateTexture("historique des nuages", Lifetime::Previous,
                                                       {Planetology::CloudRenderer::LightFormat, TextureSize::Render});
            // G-buffer des modèles opaques, lu par la passe « éclairage ».
            targets.gbufferBase = graph.CreateTexture("G-buffer : couleur", Lifetime::Frame,
                                                      {LightingRenderer::BaseFormat, TextureSize::Render});
            targets.gbufferNormals = graph.CreateTexture("G-buffer : normales", Lifetime::Frame,
                                                         {LightingRenderer::NormalFormat, TextureSize::Render});
            targets.gbufferSurface = graph.CreateTexture("G-buffer : matière", Lifetime::Frame,
                                                         {LightingRenderer::SurfaceFormat, TextureSize::Render});
            targets.decalNormals = graph.CreateTexture("décalcomanies : normales copiées", Lifetime::Frame,
                                                       {LightingRenderer::NormalFormat, TextureSize::Render});
            targets.decalKind = graph.CreateTexture("décalcomanies : matière copiée", Lifetime::Frame,
                                                    {DecalRenderer::KindFormat, TextureSize::Render});
            // Occlusion ambiante à la taille de rendu ; en Moyenne, seul le quart en haut à gauche sert (pas de
            // textures à refaire quand la qualité change).
            constexpr RenderGraph::TextureDesc occlusionDesc{AmbientOcclusionRenderer::WorkFormat, TextureSize::Render, true, true};
            targets.occlusionRaw = graph.CreateTexture("occlusion ambiante brute", Lifetime::Frame, occlusionDesc);
            targets.occlusion = graph.CreateTexture("occlusion ambiante", Lifetime::Frame, occlusionDesc);
            targets.contactShadows = graph.CreateTexture("ombres de contact", Lifetime::Frame,
                                                         {ContactShadowRenderer::MaskFormat, TextureSize::Render, true, true});
            if (rayShadows) {
                targets.sceneSun = graph.CreateTexture("lumière du soleil", Lifetime::Frame,
                                                       {MeshRenderer::SunFormat, TextureSize::Render, true, true});
                constexpr RenderGraph::TextureDesc work{RayShadowRenderer::WorkFormat, TextureSize::Render, true, true};
                targets.rays = graph.CreateTexture("rayons du soleil", Lifetime::Frame, work);
                targets.rayRows = graph.CreateTexture("ombres en rayons : lignes", Lifetime::Frame, work);
                targets.rayMask = graph.CreateTexture("ombres en rayons", Lifetime::Frame, work);
                constexpr RenderGraph::TextureDesc reflection{RayReflectionRenderer::WorkFormat, TextureSize::Render, true, true};
                targets.reflectionRays = graph.CreateTexture("reflets en rayons", Lifetime::Frame, reflection);
                targets.reflectionWeight = graph.CreateTexture("poids des reflets en rayons", Lifetime::Frame, reflection);
                targets.reflectionFiltered = graph.CreateTexture("reflets en rayons lissés", Lifetime::Frame, reflection);
                targets.reflectionHistory = graph.CreateTexture("historique des reflets en rayons", Lifetime::Previous,
                                                                {RayReflectionRenderer::HistoryFormat, TextureSize::Render, true, true});
            }
            const auto sceneColor = targets.sceneColor;
            const auto motion = targets.motion;
            const auto fullMotion = targets.fullMotion;
            const auto reactive = targets.reactive;
            const auto sceneDepth = targets.sceneDepth;
            const auto history = targets.history;
            const auto windowDepth = targets.windowDepth;
            // Niveaux du bloom : internes à PostRenderer::DrawBloom, qui laisse son résultat lisible.
            const auto bloomTextures = graph.AddResource("bloom");
            const auto windowImage = graph.AddResource("image de la fenêtre"); // préparée par sa passe (RHI)
            const auto lightMeasure = graph.AddResource("mesure de la lumière"); // relue par le CPU (ExposureRenderer)
            const auto scene = [this] { return sceneVisible; };

            graph.AddPass("calculs")
                .When(scene)
                .Reads(cpu)
                .Reads(pyramid)
                .Writes(tiles)
                .Writes(culled)
                .Step("tuiles de planète", [this](RHI::CommandList& commands) { meshes->ComputeTiles(commands, frame.index); })
                .Step("semis des arbres", [this](RHI::CommandList& commands) { meshes->GetTrees().Sow(commands, frame.index); })
                .Step("tri des arbres", [this](RHI::CommandList& commands) { meshes->GetTrees().Cull(commands, frame.index); })
                .Step("objets cachés", [this](RHI::CommandList& commands) { meshes->CullHidden(commands, frame.index); })
                .Step("formes des personnages", [this](RHI::CommandList& commands) { meshes->MorphModels(commands, frame.index); })
                .Step("pelouse (essai) : tri", [this](RHI::CommandList& commands) { lawnTest->Compute(commands, frame.index); },
                      [this] { return lawnTest->IsActive(); })
                .Step("vagues de l'océan", [this](RHI::CommandList& commands) { meshes->GetOcean().Simulate(commands); },
                      [this] { return meshes->GetOcean().NeedsStep(); })
                .Step("carte météo des nuages", [this](RHI::CommandList& commands) { meshes->GetWeather().Compute(commands); },
                      [this] { return meshes->GetWeather().NeedsCompute(); });
            // Structures du ray tracing : celles des modèles qui viennent d'apparaître, puis celle de la scène, refaite à
            // chaque image. Avant les passes qui y lanceront des rayons.
            const auto rayScene = graph.AddResource("scène du ray tracing");
            graph.AddPass("ray tracing")
                .When([this] { return sceneVisible && meshes->HasRayTracing(); })
                .Async() // la file de calcul les construit pendant les ombres et le G-buffer
                .Reads(cpu)
                .Reads(tiles) // sol copié dans les rayons (RayGround)
                .Writes(rayScene)
                .Step("structures des modèles", [this](RHI::CommandList& commands) { meshes->BuildRayTracingModels(commands, frame.index); })
                .Step("structure de la scène", [this](RHI::CommandList& commands) { meshes->BuildRayTracingScene(commands, frame.index); });
            graph.AddPass("tables de l'air")
                .When([this] { return sceneVisible && sky->TablesPending(); })
                .Reads(cpu)
                .Writes(skyRayleigh)
                .Writes(skyMie)
                .Writes(airRayleigh)
                .Writes(airMie)
                .Step("tables de l'air", [this](RHI::CommandList& commands) { sky->BakeTables(commands, frame.index); });
            graph.AddPass("nébuleuse")
                .When([this] { return sceneVisible && sky->BackgroundPending(); })
                .Reads(cpu)
                .Writes(skyBackground)
                .Step("nébuleuse", [this](RHI::CommandList& commands) { sky->BakeBackground(commands, frame.index); });
            // Après la nébuleuse : l'environnement est tiré du fond qu'elle vient de calculer.
            graph.AddPass("environnement")
                .When([this] { return sceneVisible && environment->Pending(); })
                .Reads(cpu)
                .Reads(skyBackground)
                .Writes(reflections)
                .Writes(irradiance)
                .Step("environnement", [this](RHI::CommandList& commands) { environment->Bake(commands, frame.index); });
            // Une espèce d'arbre photographiée sous toutes ses vues, à sa première apparition (une par image au plus).
            graph.AddPass("imposteurs des arbres")
                .When([this] { return sceneVisible && meshes->GetTrees().ImpostorPending(frame.index); })
                .Reads(cpu)
                .Writes(impostors)
                .Step("imposteurs des arbres", [this](RHI::CommandList& commands) { meshes->BakeImpostor(commands, frame.index); });
            // Interfaces des écrans de la scène dans leurs textures, avant les passes qui lisent les matériaux (sonde,
            // G-buffer, transparents) ; leurs textures, hors du graphe, changent d'usage dans l'étape.
            const auto worldScreenTextures = graph.AddResource("écrans de la scène");
            graph.AddPass("écrans de la scène")
                .When([this] { return sceneVisible && worldScreens->HasPending(); })
                .Reads(cpu)
                .Writes(worldScreenTextures)
                .Step("écrans de la scène", [this](RHI::CommandList& commands) {
                    worldScreens->Draw(commands, *overlay, frame.index);
                });
            graph.AddPass("ombres")
                .When(scene)
                .Reads(cpu)
                .Reads(tiles)
                .Reads(culled)
                .Writes(shadowMap)
                .BeginParallel([this] { return meshes->GetShadowPassDesc(); })
                .Step("ombres 1", [this](RHI::CommandList& commands) { meshes->DrawShadowCascade(commands, frame.index, 0); },
                      [this] { return meshes->IsCascadeDrawn(0); })
                .Step("ombres 2", [this](RHI::CommandList& commands) { meshes->DrawShadowCascade(commands, frame.index, 1); },
                      [this] { return meshes->IsCascadeDrawn(1); })
                .Step("ombres 3", [this](RHI::CommandList& commands) { meshes->DrawShadowCascade(commands, frame.index, 2); },
                      [this] { return meshes->IsCascadeDrawn(2); })
                .Step("ombres 4", [this](RHI::CommandList& commands) { meshes->DrawShadowCascade(commands, frame.index, 3); },
                      [this] { return meshes->IsCascadeDrawn(3); });
            // Relief au loin : seulement les images où une de ses cascades est refaite (MeshRenderer::ChooseTerrainCascades).
            graph.AddPass("ombres du relief")
                .When([this] { return sceneVisible && meshes->TerrainShadowsPending(); })
                .Reads(cpu)
                .Reads(tiles)
                .Writes(terrainShadowMap)
                .Step("ombres du relief", [this](RHI::CommandList& commands) { meshes->DrawTerrainShadows(commands, frame.index); });
            // Forêts au loin : les arbres retenus à cette image (tri des arbres), imposteurs pris.
            graph.AddPass("ombres des forêts")
                .When([this] { return sceneVisible && meshes->GetTrees().ForestShadowsPending(); })
                .Reads(cpu)
                .Reads(culled)
                .Reads(impostors)
                .Writes(forestShadowMap)
                .Step("ombres des forêts", [this](RHI::CommandList& commands) { meshes->DrawForestShadows(commands, frame.index); });
            // Une sonde de reflets photographiée, quand elle doit l'être : après les ombres et l'environnement qui
            // l'éclairent, avant la scène qui la lit (ses textures, hors du graphe, changent d'usage dans l'étape).
            const auto probes = graph.AddResource("sondes de reflets");
            graph.AddPass("sonde de reflets")
                .When([this] { return sceneVisible && meshes->ProbeCapturePending(); })
                .Reads(cpu)
                .Reads(rayScene)
                .Reads(shadowMap)
                .Reads(terrainShadowMap)
                .Reads(forestShadowMap)
                .Reads(airRayleigh)
                .Reads(airMie)
                .Reads(reflections)
                .Reads(irradiance)
                .Writes(probes)
                .Step("sonde de reflets", [this](RHI::CommandList& commands) { meshes->CaptureProbe(commands, frame.index); });
            const auto renderViewport = [this](RHI::CommandList& commands) {
                commands.SetViewport({0.0f, 0.0f, static_cast<float>(frame.render.width), static_cast<float>(frame.render.height)});
                commands.SetScissor({0, 0, frame.render.width, frame.render.height});
            };
            // Modèles opaques, arbres, herbe et sol des planètes : leur surface dans le G-buffer, leur lumière propre
            // (émissif, contour) dans l'image de la scène, effacée ici à la couleur du fond. La lumière du soleil à part
            // (ray tracing) est effacée, la passe « éclairage » l'écrit. Étapes enregistrées en même temps, chacune dans
            // sa liste (arbres et sol sont les plus longs).
            const auto gbufferBase = targets.gbufferBase;
            const auto gbufferNormals = targets.gbufferNormals;
            const auto gbufferSurface = targets.gbufferSurface;
            auto gbufferPass = graph.AddPass("G-buffer");
            if (rayShadows) {
                gbufferPass.Writes(targets.sceneSun);
            }
            gbufferPass
                .When(scene)
                .Reads(cpu)
                .Reads(worldScreenTextures)
                .Reads(culled)
                .Reads(tiles)
                .Reads(impostors)
                .Writes(sceneColor)
                .Writes(motion)
                .Writes(sceneDepth)
                .Writes(gbufferBase)
                .Writes(gbufferNormals)
                .Writes(gbufferSurface)
                .BeginParallel(
                    [this] {
                        // Fond sans ciel : la couleur choisie doit ressortir telle quelle de la courbe de tons.
                        // Profondeur et mouvement gardés pour l'anticrénelage.
                        return RHI::RenderPassDesc{.clearColor = ToneCurve::InverseToneMap(clearColor, frame.exposure / frame.preExposure),
                                                   .depth = graph.GetTexture(targets.sceneDepth), .clearDepth = 0.0f,
                                                   .colorTarget = graph.GetTexture(targets.sceneColor),
                                                   .extraColorTargets = {graph.GetTexture(targets.motion), graph.GetTexture(targets.gbufferBase),
                                                                         graph.GetTexture(targets.gbufferNormals),
                                                                         graph.GetTexture(targets.gbufferSurface),
                                                                         rayShadows ? graph.GetTexture(targets.sceneSun) : nullptr},
                                                   .keepDepth = true};
                    },
                    renderViewport)
                .Step("objets", [this](RHI::CommandList& commands) { meshes->DrawOpaque(commands, frame.index); })
                .Step("arbres", [this](RHI::CommandList& commands) { meshes->DrawVegetation(commands, frame.index); })
                .Step("herbe", [this](RHI::CommandList& commands) { meshes->DrawGrass(commands, frame.index); })
                .Step("pelouse (essai) : brins", [this](RHI::CommandList& commands) { lawnTest->DrawBlades(commands, frame.index); },
                      [this] { return lawnTest->IsActive(); })
                .Step("pelouse (essai) : sol", [this](RHI::CommandList& commands) { lawnTest->DrawGround(commands, frame.index); },
                      [this] { return lawnTest->HasGround(); })
                .Step("sol", [this](RHI::CommandList& commands) { meshes->DrawGround(commands, frame.index); });
            // Litière au pied des arbres de près (LitterRenderer) : la couleur de base du sol peinte, avant que l'occlusion
            // et l'éclairage la lisent.
            graph.AddPass("litière")
                .When([this] { return sceneVisible && !meshes->GetTrees().GetVegetation().GetLitter().empty(); })
                .Reads(cpu)
                .Reads(culled)
                .Reads(sceneDepth)
                .Reads(gbufferNormals)
                .Reads(gbufferSurface)
                .Writes(gbufferBase)
                .Begin([this](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.colorTarget = graph.GetTexture(targets.gbufferBase), .loadColor = true});
                    commands.SetViewport({0.0f, 0.0f, static_cast<float>(frame.render.width), static_cast<float>(frame.render.height)});
                    commands.SetScissor({0, 0, frame.render.width, frame.render.height});
                })
                .Step("litière", [this](RHI::CommandList& commands) {
                    litter->Draw(commands, frame.index, meshes->GetRayShadowView().forward[3]);
                });
            // Décalcomanies (DecalRenderer) : normales et sorte de matière copiées, puis posées sur le G-buffer, avant que
            // l'occlusion et l'éclairage le lisent.
            const auto decalsActive = [this] { return sceneVisible && !decals->IsEmpty(); };
            const auto decalNormals = targets.decalNormals;
            const auto decalKind = targets.decalKind;
            graph.AddPass("décalcomanies : copie")
                .When(decalsActive)
                .Reads(gbufferNormals)
                .Reads(gbufferBase)
                .Writes(decalNormals)
                .Writes(decalKind)
                .Begin([this](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.colorTarget = graph.GetTexture(targets.decalNormals),
                                              .extraColorTargets = {graph.GetTexture(targets.decalKind)}});
                    commands.SetViewport({0.0f, 0.0f, static_cast<float>(frame.render.width), static_cast<float>(frame.render.height)});
                    commands.SetScissor({0, 0, frame.render.width, frame.render.height});
                })
                .Step("copie", [this](RHI::CommandList& commands) { decals->DrawCopy(commands); });
            graph.AddPass("décalcomanies")
                .When(decalsActive)
                .Reads(cpu)
                .Reads(sceneDepth)
                .Reads(decalNormals)
                .Reads(decalKind)
                .Writes(gbufferBase)
                .Writes(gbufferNormals)
                .Writes(gbufferSurface)
                .Begin([this](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.colorTarget = graph.GetTexture(targets.gbufferBase),
                                              .extraColorTargets = {graph.GetTexture(targets.gbufferNormals),
                                                                    graph.GetTexture(targets.gbufferSurface)},
                                              .loadColor = true});
                    commands.SetViewport({0.0f, 0.0f, static_cast<float>(frame.render.width), static_cast<float>(frame.render.height)});
                    commands.SetScissor({0, 0, frame.render.width, frame.render.height});
                })
                .Step("décalcomanies", [this](RHI::CommandList& commands) {
                    decals->Draw(commands, frame.index, meshes->GetRayShadowView().forward[3]);
                });
            // Occlusion ambiante des pixels du G-buffer (AmbientOcclusionRenderer), lue par la passe « éclairage ».
            const auto occlusionActive = [this] { return sceneVisible && ambientOcclusion->IsActive(); };
            graph.AddPass("occlusion ambiante")
                .When(occlusionActive)
                .Reads(sceneDepth)
                .Reads(gbufferBase)
                .Reads(gbufferNormals)
                .Writes(targets.occlusionRaw, RHI::TextureAccess::Storage)
                .Step("occlusion ambiante", [this](RHI::CommandList& commands) {
                    ambientOcclusion->Compute(commands, meshes->GetRayShadowView(), frame.occlusion);
                });
            graph.AddPass("lissage de l'occlusion")
                .When(occlusionActive)
                .Reads(targets.occlusionRaw)
                .Writes(targets.occlusion, RHI::TextureAccess::Storage)
                .Step("lissage de l'occlusion", [this](RHI::CommandList& commands) {
                    ambientOcclusion->Denoise(commands, meshes->GetRayShadowView(), frame.occlusion);
                });
            // Ombres de contact du soleil (ContactShadowRenderer), lues par la passe « éclairage ».
            graph.AddPass("ombres de contact")
                .When([this] { return ContactShadowsActive(); })
                .Reads(sceneDepth)
                .Reads(gbufferBase)
                .Reads(gbufferNormals)
                .Writes(targets.contactShadows, RHI::TextureAccess::Storage)
                .Step("ombres de contact", [this](RHI::CommandList& commands) {
                    contactShadows->Compute(commands, meshes->GetRayShadowView(), frame.contact);
                });
            // Les pixels du G-buffer éclairés en compute, avec le code du rendu direct (LightingRenderer).
            auto lightingPass = graph.AddPass("éclairage");
            if (rayShadows) {
                lightingPass.Reads(motion)
                    .Writes(targets.sceneSun, RHI::TextureAccess::Storage)
                    .Writes(targets.reflectionRays, RHI::TextureAccess::Storage)
                    .Writes(targets.reflectionWeight, RHI::TextureAccess::Storage);
            }
            lightingPass
                .When(scene)
                .Reads(cpu)
                .Reads(rayScene)
                .Reads(shadowMap)
                .Reads(terrainShadowMap)
                .Reads(forestShadowMap)
                .Reads(airRayleigh)
                .Reads(airMie)
                .Reads(reflections)
                .Reads(irradiance)
                .Reads(probes)
                .Reads(sceneDepth)
                .Reads(gbufferBase)
                .Reads(gbufferNormals)
                .Reads(gbufferSurface)
                .Reads(targets.occlusion)
                .Reads(targets.contactShadows)
                .Writes(sceneColor, RHI::TextureAccess::Storage)
                .Step("éclairage", [this](RHI::CommandList& commands) {
                    lighting->Draw(commands, frame.index, meshes->GetRayShadowView().forward[3], ambientOcclusion->GetStride(),
                                   ContactShadowsActive());
                });
            // Reflets en rayons lissés puis ajoutés à l'image (RayReflectionRenderer), avant ce que la passe de la scène
            // dessine par-dessus.
            if (rayShadows) {
                const auto raysActive = [this] { return sceneVisible && meshes->AreRayReflectionsActive(); };
                graph.AddPass("lissage des reflets")
                    .When(raysActive)
                    .Reads(cpu)
                    .Reads(sceneDepth)
                    .Reads(gbufferNormals)
                    .Reads(targets.reflectionRays)
                    .Reads(targets.reflectionWeight)
                    .Writes(targets.reflectionFiltered, RHI::TextureAccess::Storage)
                    .Step("lissage des reflets", [this](RHI::CommandList& commands) {
                        rayReflections->Filter(commands, frame.index, meshes->GetRayShadowView().forward[3]);
                    });
                graph.AddPass("reflets en rayons")
                    .When(raysActive)
                    .Reads(cpu)
                    .Reads(sceneDepth)
                    .Reads(gbufferNormals)
                    .Reads(targets.reflectionWeight)
                    .Reads(targets.reflectionFiltered)
                    .Reads(targets.reflectionHistory)
                    .Reads(motion)
                    .Writes(targets.reflectionHistory, RHI::TextureAccess::Storage)
                    .Writes(sceneColor, RHI::TextureAccess::Storage)
                    .Prepare([this] { frame.reflectionCopy = graph.GetWriteCopy(targets.reflectionHistory); })
                    .Step("reflets en rayons", [this](RHI::CommandList& commands) {
                        rayReflections->Resolve(commands, frame.index, meshes->GetRayShadowView().forward[3], frame.reflectionCopy);
                    });
            }
            auto scenePass = graph.AddPass("scène");
            if (rayShadows) {
                scenePass.Writes(targets.sceneSun); // lumière du soleil à part, ombrée ensuite en rayons
            }
            scenePass
                .When(scene)
                .Reads(cpu)
                .Reads(tiles)
                .Reads(culled)
                .Reads(rayScene)
                .Reads(shadowMap)
                .Reads(terrainShadowMap)
                .Reads(forestShadowMap)
                .Reads(skyBackground)
                .Reads(skyRayleigh)
                .Reads(skyMie)
                .Reads(airRayleigh)
                .Reads(airMie)
                .Reads(reflections)
                .Reads(irradiance)
                .Reads(probes)
                .Writes(sceneColor)
                .Writes(motion)
                .Writes(sceneDepth)
                // Étapes enregistrées en même temps, chacune dans sa liste. La suite de la passe « G-buffer » et de
                // l'éclairage : image, mouvement et profondeur gardés.
                .BeginParallel(
                    [this] {
                        return RHI::RenderPassDesc{.depth = graph.GetTexture(targets.sceneDepth),
                                                   .colorTarget = graph.GetTexture(targets.sceneColor),
                                                   .extraColorTargets = {graph.GetTexture(targets.motion),
                                                                         rayShadows ? graph.GetTexture(targets.sceneSun) : nullptr},
                                                   .keepDepth = true, .loadDepth = true, .loadColor = true};
                    },
                    renderViewport)
                .Step("fond du ciel", [this](RHI::CommandList& commands) { sky->Draw(commands, frame.index); })
                .Step("océan", [this](RHI::CommandList& commands) { meshes->DrawOcean(commands, frame.index); });
            // Ombres des modèles fixes en rayons (RayShadowRenderer), ajoutées à l'image de la scène avant les nuages et
            // les transparents. Une passe par étape : chacune lit ce que la précédente a écrit (barrières du graphe).
            if (rayShadows) {
                const auto rays = [this] { return sceneVisible && meshes->AreRayShadowsActive() && meshes->GetSceneStructure(frame.index); };
                graph.AddPass("rayons du soleil")
                    .When(rays)
                    .Reads(cpu)
                    .Reads(rayScene)
                    .Reads(sceneDepth)
                    .Reads(targets.sceneSun)
                    .Writes(targets.rays, RHI::TextureAccess::Storage)
                    .Step("rayons du soleil", [this](RHI::CommandList& commands) {
                        rayShadows->Trace(commands, frame.index, *meshes->GetSceneStructure(frame.index), meshes->GetRayShadowView());
                    });
                graph.AddPass("lissage des ombres")
                    .When(rays)
                    .Reads(cpu)
                    .Reads(sceneDepth)
                    .Reads(targets.rays)
                    .Writes(targets.rayRows, RHI::TextureAccess::Storage)
                    .Step("lissage des ombres", [this](RHI::CommandList& commands) {
                        rayShadows->FilterRows(commands, meshes->GetRayShadowView());
                    });
                graph.AddPass("lissage des ombres (colonnes)")
                    .When(rays)
                    .Reads(cpu)
                    .Reads(sceneDepth)
                    .Reads(targets.rayRows)
                    .Writes(targets.rayMask, RHI::TextureAccess::Storage)
                    .Step("lissage des ombres (colonnes)", [this](RHI::CommandList& commands) {
                        rayShadows->FilterColumns(commands, meshes->GetRayShadowView());
                    });
                graph.AddPass("ombres en rayons")
                    .When(rays)
                    .Reads(targets.rayMask)
                    .Reads(targets.sceneSun)
                    .Writes(sceneColor)
                    .Begin([this](RHI::CommandList& commands) {
                        commands.BeginRenderPass({.colorTarget = graph.GetTexture(targets.sceneColor), .loadColor = true});
                        commands.SetViewport({0.0f, 0.0f, static_cast<float>(frame.render.width), static_cast<float>(frame.render.height)});
                        commands.SetScissor({0, 0, frame.render.width, frame.render.height});
                    })
                    .Step("ombres en rayons", [this](RHI::CommandList& commands) { rayShadows->Composite(commands); });
            }
            // Nuages : ils lisent la profondeur de la scène opaque (le relief, les vaisseaux les arrêtent), hors de sa passe.
            const auto hasClouds = [this] { return sceneVisible && meshes->HasClouds(); };
            const auto cloudLight = targets.cloudLight;
            const auto cloudDistances = targets.cloudDistances;
            const auto cloudHistory = targets.cloudHistory;
            const auto marchViewport = [this](RHI::CommandList& commands) {
                const RHI::Extent march = clouds->GetMarchExtent();
                commands.SetViewport({0.0f, 0.0f, static_cast<float>(march.width), static_cast<float>(march.height)});
                commands.SetScissor({0, 0, march.width, march.height});
            };
            graph.AddPass("nuages")
                .When(hasClouds)
                .Reads(cpu)
                .Reads(sceneDepth)
                .Reads(irradiance)
                .Writes(cloudLight)
                .Writes(cloudDistances)
                .Begin([this, marchViewport](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.colorTarget = graph.GetTexture(targets.cloudLight),
                                              .extraColorTargets = {graph.GetTexture(targets.cloudDistances)}});
                    marchViewport(commands);
                })
                .Step("nuages", [this](RHI::CommandList& commands) { clouds->DrawMarch(commands, frame.index); });
            graph.AddPass("historique des nuages")
                .When(hasClouds)
                .Reads(cpu)
                .Reads(cloudLight)
                .Reads(cloudDistances)
                .Reads(cloudHistory)
                .Writes(cloudHistory)
                .Prepare([this] { frame.cloudCopy = graph.GetWriteCopy(targets.cloudHistory); })
                .Begin([this, marchViewport](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.colorTarget = graph.GetCopy(targets.cloudHistory, frame.cloudCopy)});
                    marchViewport(commands);
                })
                .Step("historique des nuages", [this](RHI::CommandList& commands) {
                    clouds->DrawResolve(commands, frame.index, frame.cloudCopy);
                });
            graph.AddPass("composition des nuages")
                .When(hasClouds)
                .Reads(cpu)
                .Reads(sceneDepth)
                .Reads(cloudDistances)
                .Reads(cloudHistory)
                .Writes(sceneColor)
                .Begin([this, renderViewport](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.colorTarget = graph.GetTexture(targets.sceneColor), .loadColor = true});
                    renderViewport(commands);
                })
                .Step("composition des nuages", [this](RHI::CommandList& commands) {
                    clouds->DrawComposite(commands, frame.index, frame.cloudCopy);
                });
            // La scène reprise là où elle en était (couleur, mouvement et profondeur gardés) : ce qui reste est devant les
            // nuages ou mêlé à eux, dans l'ordre où il se recouvre.
            graph.AddPass("transparents")
                .When(scene)
                .Reads(cpu)
                .Reads(tiles)
                .Reads(culled)
                .Reads(rayScene)
                .Reads(shadowMap)
                .Reads(terrainShadowMap)
                .Reads(forestShadowMap)
                .Reads(skyBackground)
                .Reads(skyRayleigh)
                .Reads(skyMie)
                .Reads(airRayleigh)
                .Reads(airMie)
                .Reads(reflections)
                .Reads(irradiance)
                .Reads(probes)
                .Writes(sceneColor)
                .Writes(motion)
                .Writes(sceneDepth)
                .Begin([this, renderViewport](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.depth = graph.GetTexture(targets.sceneDepth),
                                              .colorTarget = graph.GetTexture(targets.sceneColor),
                                              .extraColorTargets = {graph.GetTexture(targets.motion)}, .keepDepth = true,
                                              .loadDepth = true, .loadColor = true});
                    renderViewport(commands);
                })
                .Step("transparents", [this](RHI::CommandList& commands) {
                    meshes->DrawTransparent(commands, frame.index);
                    commands.BeginStep("flammes des réacteurs");
                    thrusters->Draw(commands);
                    commands.BeginStep("traçantes");
                    tracers->Draw(commands);
                });
            // La lumière de la scène finie, avant le bloom : l'exposition des images suivantes (ExposureRenderer).
            graph.AddPass("mesure de la lumière")
                .When([this] { return sceneVisible && frame.autoExposure; })
                .Reads(sceneColor)
                .Reads(sceneDepth)
                .Writes(lightMeasure)
                .Step("mesure de la lumière", [this](RHI::CommandList& commands) {
                    exposure->Measure(commands, frame.index, frame.preExposure, !frame.cameraInAir);
                });
            // Masque réactif de FSR : là où l'image change sans que le mouvement le dise (gaz des flammes, traçantes plus
            // rapides que l'historique, nuages et leur propre historique), FSR suit l'image du moment au lieu de laisser
            // des traînées ou de faire trembler. Les flammes et traçantes redessinées (deux appels de plus), cachées par
            // la profondeur de la scène ; puis une passe plein écran pour les nuages. Rien de tout cela en Natif.
            const auto upscaled = [this] { return sceneVisible && frame.fsr; };
            graph.AddPass("masque réactif")
                .When(upscaled)
                .Reads(cpu)
                .Writes(reactive)
                .Writes(sceneDepth)
                .Begin([this, renderViewport](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.depth = graph.GetTexture(targets.sceneDepth),
                                              .colorTarget = graph.GetTexture(targets.reactive), .keepDepth = true,
                                              .loadDepth = true});
                    renderViewport(commands);
                })
                .Step("masque réactif", [this](RHI::CommandList& commands) {
                    thrusters->DrawReactive(commands);
                    tracers->DrawReactive(commands);
                });
            graph.AddPass("masque des nuages")
                .When([this, upscaled, hasClouds] { return upscaled() && hasClouds(); })
                .Reads(cpu)
                .Reads(sceneDepth)
                .Reads(cloudDistances)
                .Reads(cloudHistory)
                .Writes(reactive)
                .Begin([this, renderViewport](RHI::CommandList& commands) {
                    commands.BeginRenderPass({.colorTarget = graph.GetTexture(targets.reactive), .loadColor = true});
                    renderViewport(commands);
                })
                .Step("masque des nuages", [this](RHI::CommandList& commands) {
                    clouds->DrawReactive(commands, frame.index, frame.cloudCopy);
                });
            // La profondeur de la scène réduite, pour écarter à l'image suivante ce qui sera caché.
            graph.AddPass("pyramide")
                .When(scene)
                .Reads(sceneDepth)
                .Writes(pyramid)
                .Step("pyramide", [this](RHI::CommandList& commands) {
                    meshes->BuildDepthPyramid(commands, frame.index, *graph.GetTexture(targets.sceneDepth), frame.render);
                });
            // Coupé (réglage), ou FSR à la place : la passe ne joue pas, l'historique garde son dernier exemplaire écrit.
            graph.AddPass("anticrénelage")
                .When([this] { return sceneVisible && temporalAA && !frame.fsr; })
                .Reads(sceneColor)
                .Reads(motion)
                .Reads(sceneDepth)
                .Reads(history)
                .Writes(history)
                .Prepare([this] {
                    post->PrepareTemporal(graph.GetWriteCopy(targets.history), frame.reprojection, frame.temporal.history,
                                          frame.temporal.historyExposure);
                })
                .Step("anticrénelage", [this](RHI::CommandList& commands) { post->ResolveTemporal(commands); });
            graph.AddPass("mouvement complet")
                .When(upscaled)
                .Reads(motion)
                .Reads(sceneDepth)
                .Writes(fullMotion)
                .Step("mouvement complet", [this](RHI::CommandList& commands) { post->DrawMotion(commands, frame.reprojection); });
            // FSR écrit l'historique (taille de la vue) par ses compute shaders ; il garde son propre historique.
            graph.AddPass("FSR")
                .When(upscaled)
                .Reads(sceneColor)
                .Reads(fullMotion)
                .Reads(reactive)
                .Reads(sceneDepth)
                .Writes(history, RHI::TextureAccess::Storage)
                .Prepare([this] {
                    const std::uint32_t target = graph.GetWriteCopy(targets.history);
                    frame.upscale.color = graph.GetTexture(targets.sceneColor);
                    frame.upscale.depth = graph.GetTexture(targets.sceneDepth);
                    frame.upscale.motion = graph.GetTexture(targets.fullMotion);
                    frame.upscale.reactive = graph.GetTexture(targets.reactive);
                    frame.upscale.output = graph.GetCopy(targets.history, target);
                    post->UseUpscaled(target);
                })
                .Step("FSR", [this](RHI::CommandList& commands) { upscaler->Dispatch(commands, frame.upscale); });
            graph.AddPass("bloom")
                .When(scene)
                .Reads(sceneColor)
                .Reads(history)
                .Writes(bloomTextures)
                .Prepare([this] { post->PrepareBloom(bloom); })
                .Step("bloom", [this](RHI::CommandList& commands) { post->DrawBloom(commands); });
            graph.AddPass("image finale")
                .Reads(sceneColor)
                .Reads(history)
                .Reads(bloomTextures)
                .Reads(sceneDepth)
                .Writes(windowDepth)
                .Writes(windowImage)
                .Begin([this](RHI::CommandList& commands) {
                    // Vue de plus : vers son image (rendue lisible ensuite par Renderer::Impl::Render), sinon la fenêtre.
                    if (offscreen) {
                        commands.Use(*output, RHI::TextureAccess::ColorTarget, true);
                    }
                    commands.BeginRenderPass({.clearColor = clearColor, .depth = graph.GetTexture(targets.windowDepth),
                                              .clearDepth = 0.0f, .colorTarget = offscreen ? output.get() : nullptr});
                })
                .Step("scène", [this](RHI::CommandList& commands) {
                    // Marge de FSR autour de la scène (PrepareView) : en pixels entiers, l'image n'est pas rééchantillonnée.
                    const std::uint32_t marginX = (frame.view.width - frame.scene3d.width) / 2;
                    const std::uint32_t marginY = (frame.view.height - frame.scene3d.height) / 2;
                    commands.SetViewport({static_cast<float>(frame.scene3d.x) - static_cast<float>(marginX),
                                          static_cast<float>(frame.scene3d.y) - static_cast<float>(marginY),
                                          static_cast<float>(frame.view.width), static_cast<float>(frame.view.height)});
                    commands.SetScissor(frame.scene3d);
                    post->Composite(commands, bloom, frame.exposure / frame.preExposure, frame.serial);
                }, scene)
                // Même viewport que la scène.
                .Step("grille", [this](RHI::CommandList& commands) { post->DrawGrid(commands, frame.gridParams); },
                      [this] { return sceneVisible && grid; })
                .Step("interface", [this](RHI::CommandList& commands) {
                    overlay->Draw(commands, frame.index, device->GetSwapchainExtent());
                }, [this] { return !offscreen; });
            return graph.Compile();
        }
    };
    }

    // Ce qui est commun aux vues : la fenêtre, le périphérique, l'interface et le rythme des images (swapchain, fils,
    // mesures de l'image entière). Chaque image : BeginFrame, puis chaque vue préparée et enregistrée, puis EndFrame.
    struct Renderer::Impl {
        Window& window;
        // Déclaré en premier : détruit en dernier, après les ressources créées par lui.
        std::unique_ptr<RHI::Device> device;
        std::unique_ptr<OverlayRenderer> overlay;
        // Modèles chargés, partagés par les vues : chacun une fois en mémoire vidéo, un aperçu de matériau les touche
        // toutes. Détruit après les vues.
        std::unique_ptr<ModelCache> models;
        // Vues de rendu ; la première (principale) compose l'image de la fenêtre et son interface. Les suivantes
        // (Renderer::CreateView, rangées par leur numéro, nullptr une fois détruites) dessinent dans leur image.
        std::vector<std::unique_ptr<RenderView>> views;
        std::vector<UI::TextureId> freeTargets; // places de l'interface rendues par les vues détruites
        bool vsync = true;
        std::uint32_t swapchainImages = Renderer::DefaultSwapchainImages;
        // Image en cours, entre BeginFrame et EndFrame : false si BeginFrame l'a sautée.
        bool frameBegun = false;
        Clock::time_point prepareStart;
        Clock::time_point recordStart;
        GpuIdleTracker gpuIdle;
        // Début de l'enregistrement de chaque image en vol, pour quand le GPU l'aura finie.
        std::array<double, RHI::FramesInFlight> recordStarts{};
        bool detailedTimings = false; // heures du GPU demandées pour cette image seulement
        JobSystem* jobs = nullptr;     // Renderer::SetJobSystem
        bool parallelRecording = true;
        bool asyncCompute = true; // Renderer::SetAsyncCompute
        // Fils de travail pris à cette image (ChooseWorkers) : seulement quand le CPU limite l'image.
        bool workersActive = true;
        double cpuWait = 0.0;          // ms, moyenne glissante du temps où le CPU attend (GPU, écran)
        double executeMs = 0.0;        // ms, durée de l'enregistrement des graphes à la dernière image
        std::uint32_t framesSinceSwitch = 0;
        std::uint32_t presentedFrame = 0; // tramage de l'image finale : un bruit neuf à chaque image, anticrénelage ou non

        explicit Impl(Window& w) : window(w) {}

        ~Impl() {
            if (device) {
                device->WaitIdle(); // les ressources des vues ne servent plus quand elles sont détruites
            }
            views.clear(); // avant l'interface et le périphérique
        }

        RenderView& MainView() { return *views.front(); }
        const RenderView& MainView() const { return *views.front(); }

        // Un réglage donné à toutes les vues.
        template <typename Function>
        void ForEachView(Function&& function) {
            for (const std::unique_ptr<RenderView>& view : views) {
                if (view) {
                    function(*view);
                }
            }
        }

        // Vue de plus existante, ou nullptr.
        RenderView* FindView(ViewId id) {
            return id > 0 && id < views.size() ? views[id].get() : nullptr;
        }

        // Une nouvelle vue reprend les réglages de la vue principale (qualités, anticrénelage, fils…).
        void CopySettings(const RenderView& from, RenderView& to) {
            to.assetsDirectory = from.assetsDirectory;
            to.clearColor = from.clearColor;
            to.bloom = from.bloom;
            to.temporalAA = from.temporalAA;
            to.upscaling = from.upscaling;
            to.sharpness = from.sharpness;
            to.textureDetail = from.textureDetail;
            to.jobs = from.jobs;
            to.graph.SetParallelism(GetParallelism(), 100.0);
            MeshRenderer& meshes = *to.meshes;
            meshes.SetThrusterPreview(from.meshes->IsThrusterPreview());
            meshes.SetAnimations(from.meshes->GetAnimations());
            meshes.SetOcclusionCulling(from.meshes->IsOcclusionCullingEnabled());
            meshes.SetGroundGeometryOnly(from.meshes->IsGroundGeometryOnly());
            meshes.SetShowShadowCascades(from.meshes->IsShowingShadowCascades());
            meshes.SetRayTracedShadows(from.meshes->IsRayTracingShadows());
            meshes.SetRayTracedReflections(from.meshes->IsRayTracingReflections());
            meshes.SetGroundDetail(from.meshes->GetGroundDetail());
            meshes.GetTrees().SetDistance(from.meshes->GetTrees().GetDistance());
            meshes.SetModelDetail(from.meshes->GetModelDetail());
            if (to.rayShadows && from.rayShadows) {
                to.rayShadows->SetShowMask(from.rayShadows->IsShowingMask());
            }
            to.ambientOcclusion->SetQuality(from.ambientOcclusion->GetQuality());
            to.contactShadows->SetQuality(from.contactShadows->GetQuality());
            to.clouds->SetQuality(from.clouds->GetQuality());
        }

        // Listes enregistrées en même temps par un graphe : un fil par liste au plus, 8 en tout ; au-delà, chaque
        // liste n'aurait plus qu'une passe ou deux.
        std::uint32_t GetParallelism() const {
            constexpr std::uint32_t MaxLists = 8;
            return jobs ? std::min(jobs->GetWorkerCount() + 1, MaxLists) : 1;
        }

        // Copie de l'image de la vue (déjà dessinée, lisible par les shaders) vers un buffer lu par le CPU plus tard.
        void RequestRead(RHI::CommandList& commands, RenderView& view, std::uint32_t frameIndex) {
            // Un buffer le temps d'une lecture : rare (vignettes), pas la peine de le garder.
            auto buffer = device->CreateBuffer({.size = std::uint64_t{view.outputExtent.width} * view.outputExtent.height * 4,
                                                .usage = RHI::BufferUsage::Storage, .memory = RHI::MemoryType::Readback});
            view.readRequested = false;
            if (!buffer) {
                Log::Error("lecture de l'image d'une vue : {}", buffer.error());
                return;
            }
            commands.CopyTextureToBuffer(*view.output, **buffer);
            view.pendingRead.emplace(RenderView::PendingRead{std::move(*buffer), frameIndex, view.outputExtent});
        }

        void FinishRead(RenderView& view) {
            RenderView::PendingRead pending = std::move(*view.pendingRead);
            view.pendingRead.reset();
            ImageData image;
            image.size = {static_cast<int>(pending.extent.width), static_cast<int>(pending.extent.height)};
            image.rgba.resize(static_cast<std::size_t>(pending.buffer->GetSize()));
            pending.buffer->Read(image.rgba.data(), image.rgba.size());
            // Même format que la fenêtre : BGRA sur la plupart des PC, à remettre dans l'ordre d'ImageData.
            const RHI::Format format = device->GetSwapchainFormat();
            const bool bgra = format == RHI::Format::BGRA8Srgb || format == RHI::Format::BGRA8Unorm;
            for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
                if (bgra) {
                    std::swap(image.rgba[i], image.rgba[i + 2]);
                }
                image.rgba[i + 3] = 255; // l'alpha de l'image finale ne veut rien dire
            }
            view.readImage = std::move(image);
        }

        // Image de la vue de plus à `extent` : recréée quand la taille change (le GPU attendu : l'image en vol
        // la lit peut-être encore), et montrée à la même place de l'interface.
        bool ResizeOutput(RenderView& view, RHI::Extent extent) {
            if (view.output && view.outputExtent == extent) {
                return true;
            }
            if (view.output) {
                device->WaitIdle();
            }
            // Lisible par le CPU (ReadViewImage : vignettes de l'éditeur) ; une vue de plus est petite, rien à gagner à
            // s'en passer.
            auto created = device->CreateRenderTarget(device->GetSwapchainFormat(), extent, true, false, 1, true);
            if (!created) {
                Log::Error("image d'une vue : {}", created.error());
                return false;
            }
            view.output = std::move(*created);
            view.outputExtent = extent;
            view.outputDrawn = false;
            overlay->BindTarget(view.outputId, *view.output);
            return true;
        }

        RHI::Extent WindowExtent() const {
            const Math::Vector2i size = window.GetSize();
            return {static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)};
        }

        // Une vue et tous ses renderers. Une erreur : la vue n'est pas créée.
        std::expected<std::unique_ptr<RenderView>, std::string> CreateView(bool offscreen) {
            auto view = std::make_unique<RenderView>();
            view->offscreen = offscreen;
            view->device = device.get();
            view->overlay = overlay.get();
            RHI::Device& gpu = *device;
            // La scène est dessinée en HDR (PostRenderer) ; seules l'image finale et l'interface vont vers la fenêtre.
            constexpr RHI::Format sceneFormat = PostRenderer::SceneFormat;
            constexpr RHI::Format motionFormat = PostRenderer::MotionFormat;
            // Avec le ray tracing, la passe de la scène a une troisième cible : la lumière du soleil à part.
            const RHI::Format sunFormat = gpu.HasRayTracing() ? MeshRenderer::SunFormat : RHI::Format::Undefined;
            // Chaque renderer, ou l'erreur de sa création.
            const auto take = [](auto& member, auto created) -> std::expected<void, std::string> {
                if (!created) {
                    return std::unexpected(created.error());
                }
                member = std::move(*created);
                return {};
            };
            std::expected<void, std::string> made =
                take(view->sky, SkyRenderer::Create(gpu, sceneFormat, motionFormat, DepthFormat, sunFormat))
                    .and_then([&] { return take(view->environment, EnvironmentRenderer::Create(gpu)); })
                    .and_then([&] { return take(view->exposure, ExposureRenderer::Create(gpu)); })
                    .and_then([&] {
                        return take(view->meshes, MeshRenderer::Create(gpu, *view->environment, *models, sceneFormat,
                                                                       motionFormat, DepthFormat));
                    })
                    .and_then([&] { return take(view->lighting, LightingRenderer::Create(gpu, *view->meshes)); })
                    .and_then([&] { return take(view->litter, LitterRenderer::Create(gpu, *view->meshes)); })
                    .and_then([&]() -> std::expected<void, std::string> {
                        view->lawnTest = std::make_unique<LawnTestRenderer>(gpu, *view->meshes, sceneFormat, motionFormat, DepthFormat);
                        return {};
                    })
                    .and_then([&] { return take(view->decals, DecalRenderer::Create(gpu, *view->meshes)); })
                    .and_then([&] { return take(view->ambientOcclusion, AmbientOcclusionRenderer::Create(gpu)); })
                    .and_then([&] { return take(view->contactShadows, ContactShadowRenderer::Create(gpu)); })
                    .and_then([&]() -> std::expected<void, std::string> {
                        if (!view->meshes->HasRayTracing()) {
                            return {};
                        }
                        return take(view->rayShadows, RayShadowRenderer::Create(gpu, sceneFormat)).and_then([&] {
                            return take(view->rayReflections, RayReflectionRenderer::Create(gpu, *view->meshes));
                        });
                    })
                    .and_then([&] {
                        return take(view->clouds, Planetology::CloudRenderer::Create(gpu, *view->meshes, sceneFormat,
                                                                                     PostRenderer::ReactiveFormat));
                    })
                    .and_then([&] {
                        return take(view->thrusters, ThrusterRenderer::Create(gpu, sceneFormat, motionFormat, DepthFormat,
                                                                              PostRenderer::ReactiveFormat));
                    })
                    .and_then([&] {
                        return take(view->tracers, TracerRenderer::Create(gpu, sceneFormat, motionFormat, DepthFormat,
                                                                          PostRenderer::ReactiveFormat));
                    })
                    .and_then([&]() -> std::expected<void, std::string> {
                        view->worldScreens = std::make_unique<WorldScreenRenderer>(view->meshes->GetModels(), overlay->GetFont());
                        view->meshes->SetWorldScreens(view->worldScreens.get());
                        return {};
                    })
                    .and_then([&] { return take(view->post, PostRenderer::Create(gpu, device->GetSwapchainFormat(), DepthFormat)); })
                    .and_then([&] { return view->BuildGraph(); });
            if (!made) {
                return std::unexpected(made.error());
            }
            return view;
        }

        // Attend que le GPU libère les ressources de l'image (Device::BeginFrame). false sur une erreur irrécupérable ;
        // fenêtre réduite ou swapchain recréée : true, mais Render et EndFrame ne font rien à cette image.
        bool BeginFrame() {
            frameBegun = false;
            const RHI::Extent extent = WindowExtent();
            if (extent.width == 0 || extent.height == 0) {
                return true; // fenêtre réduite : rien à présenter
            }
            if (!device->ResizeSwapchain({extent, vsync, swapchainImages})) {
                return false;
            }
            // Profondeur de l'image finale à la taille de la swapchain (recréée quand la fenêtre change de taille).
            RenderView& main = MainView();
            if (auto resized = main.graph.ResizeTextures(*device, RenderGraph::TextureSize::Window, device->GetSwapchainExtent()); !resized) {
                Log::Error("{}", resized.error());
                return false;
            }
            switch (device->BeginFrame()) {
                case RHI::FrameStatus::Ready: break;
                case RHI::FrameStatus::Skip: return true;
                case RHI::FrameStatus::Error: return false;
            }
            frameBegun = true;
            prepareStart = Clock::now();
            const RHI::PresentMode mode = device->GetPresentMode();
            main.timings.gpuIdle = gpuIdle.Add(device->GetFrameTimeline(), recordStarts[device->GetFrameIndex()],
                                               mode == RHI::PresentMode::Fifo || mode == RHI::PresentMode::FifoRelaxed);
            // Copies des vues demandées par ReadViewImage, écrites par l'image qui avait ce numéro : finie, le GPU
            // vient de la rendre.
            for (const std::unique_ptr<RenderView>& view : views) {
                if (view && view->pendingRead && view->pendingRead->frameIndex == device->GetFrameIndex()) {
                    FinishRead(*view);
                }
            }
            // Mesures de la vue principale seulement : les vues de plus n'écrivent pas d'heures du GPU (cases communes).
            RenderTimings& timings = main.timings;
            timings.prepareSky = timings.prepareEntities = timings.prepareGround = timings.prepareGroundVisit = timings.prepareGroundTiles = timings.prepareTrees = timings.prepareUploads = 0.0;
            main.ReadGpuTimings();
            const RHI::WaitTimes& waits = device->GetWaitTimes();
            main.timings.waitGpu = waits.frame;
            main.timings.waitImage = waits.acquire;
            return true;
        }

        // Prépare chaque vue pour sa caméra, puis enregistre les commandes de l'image (leurs graphes).
        bool Render(const Scene& scene, const Camera& camera, Entity hidden) {
            if (!frameBegun) {
                return true;
            }
            const std::uint32_t frameIndex = device->GetFrameIndex();
            ChooseWorkers();
            RenderView& main = MainView();
            main.timings.fontsLoading = overlay->GetFontsLoading();
            if (!overlay->Upload(frameIndex)) {
                return false;
            }
            JobSystem* workers = workersActive ? jobs : nullptr;
            // Les vues de plus demandées à cette image d'abord : l'interface de la vue principale montre leur image.
            // Leurs étapes prennent les premiers repères de plantage de l'image (RHI::MaxSteps).
            RHI::CommandList& commands = device->GetCommandList();
            for (std::size_t v = 1; v < views.size(); ++v) {
                RenderView* view = views[v].get();
                if (!view || !view->requestScene) {
                    continue;
                }
                view->workersActive = workersActive;
                const Scene& viewScene = *std::exchange(view->requestScene, nullptr);
                const Camera& viewCamera = *std::exchange(view->requestCamera, nullptr);
                if (!view->Prepare(viewScene, viewCamera, NullEntity, frameIndex)) {
                    return false;
                }
                view->Record(commands, presentedFrame + 1, GpuStamps::None, workers);
                commands.Use(*view->output, RHI::TextureAccess::Sampled);
                view->outputDrawn = true;
                if (view->readRequested && !view->pendingRead) {
                    RequestRead(commands, *view, frameIndex);
                }
            }
            main.workersActive = workersActive;
            if (!main.Prepare(scene, camera, hidden, frameIndex)) {
                return false;
            }
            recordStart = Clock::now();
            recordStarts[frameIndex] = Milliseconds(recordStart.time_since_epoch());
            main.timings.prepare = Milliseconds(recordStart - prepareStart);
            const GpuStamps stamps = std::exchange(detailedTimings, false) ? GpuStamps::Steps : GpuStamps::Frame;
            main.Record(commands, ++presentedFrame, stamps, workers);
            executeMs = Milliseconds(Clock::now() - recordStart);
            return true;
        }

        // Envoie l'image au GPU et la présente.
        bool EndFrame() {
            if (!std::exchange(frameBegun, false)) {
                return true;
            }
            const bool presented = device->EndFrame();
            // Présentation exclue : mesurée à part par le RHI.
            RenderTimings& timings = MainView().timings;
            timings.record = Milliseconds(Clock::now() - recordStart) - device->GetWaitTimes().present;
            timings.present = device->GetWaitTimes().present;
            return presented;
        }

        // Les fils ne servent qu'à raccourcir le temps CPU de l'image. Quand le CPU attend déjà le GPU (ou l'écran,
        // V-Sync), ce temps est caché : couper l'enregistrement en plusieurs listes n'apporte rien et coûte un peu
        // (listes de plus pour le GPU, chaque secondaire recharge son état ; fils réveillés qui prennent du turbo au
        // fil principal et aux fils du pilote). Vu chez Bruno, GPU limitant : 163 images/s sur un fil, 153 avec les
        // fils. D'où : fils pris seulement si l'image est limitée par le CPU. L'écart entre les deux seuils et
        // l'attente entre deux bascules évitent de changer à chaque image.
        void ChooseWorkers() {
            constexpr double SerialSlackMs = 0.3;   // attente qui resterait sur un fil : au-dessus, un fil suffit
            constexpr double ParallelSlackMs = 0.1; // attente sur un fil : en dessous, le CPU limite, fils repris
            constexpr std::uint32_t MinFrames = 60;
            const RenderTimings& timings = MainView().timings;
            const double wait = timings.waitGpu + timings.waitImage + timings.present;
            cpuWait = framesSinceSwitch == 0 ? wait : cpuWait * 0.9 + wait * 0.1;
            ++framesSinceSwitch;
            if (!parallelRecording || !jobs) {
                workersActive = false;
                return;
            }
            if (framesSinceSwitch < MinFrames) {
                return;
            }
            bool wanted = workersActive;
            if (workersActive) {
                // Sur un fil, l'enregistrement prendrait le temps que les fils font gagner : l'attente baisserait d'autant.
                const double saved = std::max(MainView().graph.GetSerialMicroseconds() * 0.001 - executeMs, 0.0);
                wanted = cpuWait - saved < SerialSlackMs;
            } else {
                wanted = cpuWait < ParallelSlackMs;
            }
            if (wanted != workersActive) {
                workersActive = wanted;
                framesSinceSwitch = 0;
            }
        }

        // Attentes de BeginFrame et heures du GPU relues pour l'image qu'il vient de finir.
    };

    std::expected<std::unique_ptr<Renderer>, std::string> Renderer::Create(Window& window, const std::filesystem::path& uiFont) {
        auto impl = std::make_unique<Impl>(window);

        auto device = RHI::Device::Create(window.GetNativeHandle(), {impl->WindowExtent(), impl->vsync, impl->swapchainImages});
        if (!device) {
            return std::unexpected(device.error());
        }
        impl->device = std::move(*device);
        auto overlay = OverlayRenderer::Create(*impl->device, impl->device->GetSwapchainFormat(), DepthFormat, uiFont);
        if (!overlay) {
            return std::unexpected(overlay.error());
        }
        impl->overlay = std::move(*overlay);
        auto models = ModelCache::Create(*impl->device);
        if (!models) {
            return std::unexpected(models.error());
        }
        impl->models = std::move(*models);
        auto view = impl->CreateView(false);
        if (!view) {
            return std::unexpected(view.error());
        }
        impl->views.push_back(std::move(*view));
        // Vue principale seulement : les vues de plus sont petites, couper l'image pour elles coûterait plus que le gain.
        impl->MainView().graph.SetAsyncCompute(impl->device->HasAsyncCompute());

        return std::unique_ptr<Renderer>(new Renderer(std::move(impl)));
    }
    Renderer::Renderer(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}

    Renderer::~Renderer() = default;

    bool Renderer::BeginFrame() {
        return m_impl->BeginFrame();
    }

    bool Renderer::Render(const Scene& scene, const Camera& camera, Entity hidden) {
        return m_impl->Render(scene, camera, hidden);
    }

    bool Renderer::EndFrame() {
        const bool ok = m_impl->EndFrame();
        // Demandes de DrawView non servies (image sautée) : leur scène ne vivra peut-être plus à la prochaine image.
        m_impl->ForEachView([](RenderView& view) {
            view.requestScene = nullptr;
            view.requestCamera = nullptr;
        });
        m_impl->overlay->GetDrawList().Clear(); // même si l'image n'a pas été présentée (fenêtre réduite, swapchain recréée)
        m_impl->ForEachView([](RenderView& view) { view.worldScreens->EndFrame(); });
        return ok;
    }

    void Renderer::SetSceneViewport(Math::Vector2f min, Math::Vector2f max) {
        m_impl->MainView().sceneViewportMin = min;
        m_impl->MainView().sceneViewportMax = max;
    }

    void Renderer::SetSceneVisible(bool visible) {
        RenderView& view = m_impl->MainView();
        view.sceneShown = visible;
        view.sceneVisible = view.sceneShown && !view.sceneCovered;
    }

    void Renderer::SetSceneCovered(bool covered) {
        RenderView& view = m_impl->MainView();
        view.sceneCovered = covered;
        view.sceneVisible = view.sceneShown && !view.sceneCovered;
    }

    std::optional<Renderer::ViewId> Renderer::CreateView() {
        auto created = m_impl->CreateView(true);
        if (!created) {
            Log::Error("vue de rendu : {}", created.error());
            return std::nullopt;
        }
        RenderView& view = **created;
        if (!m_impl->freeTargets.empty()) {
            view.outputId = m_impl->freeTargets.back();
            m_impl->freeTargets.pop_back();
        } else if (const std::optional<UI::TextureId> id = m_impl->overlay->AddTarget()) {
            view.outputId = *id;
        } else {
            return std::nullopt;
        }
        m_impl->CopySettings(m_impl->MainView(), view);
        std::vector<std::unique_ptr<RenderView>>& views = m_impl->views;
        const auto hole = std::find(views.begin() + 1, views.end(), nullptr);
        const auto id = static_cast<ViewId>(hole - views.begin());
        if (hole == views.end()) {
            views.push_back(std::move(*created));
        } else {
            *hole = std::move(*created);
        }
        return id;
    }

    void Renderer::DestroyView(ViewId id) {
        if (RenderView* view = m_impl->FindView(id)) {
            m_impl->device->WaitIdle(); // les images en vol dessinent peut-être encore avec ses ressources
            m_impl->freeTargets.push_back(view->outputId);
            m_impl->views[id].reset();
        }
    }

    std::optional<UI::TextureInfo> Renderer::DrawView(ViewId id, const Scene& scene, const Camera& camera, Math::Vector2i size) {
        RenderView* view = m_impl->FindView(id);
        if (!view || size.x < 1 || size.y < 1) {
            return std::nullopt;
        }
        if (!m_impl->ResizeOutput(*view, {static_cast<std::uint32_t>(size.x), static_cast<std::uint32_t>(size.y)})) {
            return std::nullopt;
        }
        view->requestScene = &scene;
        view->requestCamera = &camera;
        return UI::TextureInfo{view->outputId, size};
    }

    bool Renderer::ReadViewImage(ViewId id) {
        RenderView* view = m_impl->FindView(id);
        if (!view) {
            return false;
        }
        view->readRequested = true;
        view->readImage.reset();
        return true;
    }

    std::optional<ImageData> Renderer::TakeViewImage(ViewId id) {
        RenderView* view = m_impl->FindView(id);
        return view ? std::exchange(view->readImage, std::nullopt) : std::nullopt;
    }

    std::optional<UI::TextureInfo> Renderer::GetViewImage(ViewId id) const {
        const RenderView* view = id > 0 && id < m_impl->views.size() ? m_impl->views[id].get() : nullptr;
        if (!view || !view->outputDrawn) {
            return std::nullopt;
        }
        return UI::TextureInfo{view->outputId, {static_cast<int>(view->outputExtent.width), static_cast<int>(view->outputExtent.height)}};
    }

    void Renderer::SetViewGrid(ViewId id, bool visible) {
        if (RenderView* view = m_impl->FindView(id)) {
            view->grid = visible;
        }
    }

    void Renderer::SetViewGBufferView(ViewId id, GBufferView mode) {
        if (RenderView* view = m_impl->FindView(id)) {
            view->lighting->SetView(mode);
        }
    }

    void Renderer::SetThrusterPreview(bool preview) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetThrusterPreview(preview); });
    }

    void Renderer::SetAnimations(const AnimationLibrary* animations) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetAnimations(animations); });
    }

    void Renderer::SetProjectiles(std::span<const Projectile> projectiles, std::span<const Impact> impacts) {
        // Les projectiles sont ceux de la scène du jeu : vue principale seulement.
        m_impl->MainView().projectiles = projectiles;
        m_impl->MainView().impacts = impacts;
    }

    void Renderer::SetDebugLines(std::span<const DebugLine> lines) {
        m_impl->MainView().debugLines = lines;
    }

    void Renderer::SetClearColor(Math::LinearColor color) {
        m_impl->ForEachView([&](RenderView& view) { view.clearColor = color; });
    }

    void Renderer::SetVSync(bool enabled) {
        m_impl->vsync = enabled; // swapchain recréée au début de la prochaine image
    }

    bool Renderer::IsVSyncEnabled() const {
        return m_impl->vsync;
    }

    void Renderer::SetSwapchainImages(std::uint32_t images) {
        m_impl->swapchainImages = std::clamp(images, MinSwapchainImages, MaxSwapchainImages); // recréée à la prochaine image
    }

    std::uint32_t Renderer::GetSwapchainImages() const {
        return m_impl->swapchainImages;
    }

    std::uint32_t Renderer::GetSwapchainImageCount() const {
        return m_impl->device->GetSwapchainImageCount();
    }

    void Renderer::SetBloom(float strength) {
        m_impl->ForEachView([&](RenderView& view) { view.bloom = std::clamp(strength, 0.0f, 1.0f); });
    }

    float Renderer::GetBloom() const {
        return m_impl->MainView().bloom;
    }

    void Renderer::RequestDetailedTimings() {
        m_impl->detailedTimings = true;
    }

    void Renderer::SetTemporalAA(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) { view.temporalAA = enabled; });
    }

    bool Renderer::IsTemporalAAEnabled() const {
        return m_impl->MainView().temporalAA;
    }

    void Renderer::SetUpscaling(Upscaling upscaling) {
        // FSR créé ou libéré au début de la prochaine image.
        m_impl->ForEachView([&](RenderView& view) { view.upscaling = upscaling; });
    }

    Upscaling Renderer::GetUpscaling() const {
        return m_impl->MainView().upscaling;
    }

    bool Renderer::IsUpscalingAvailable() const {
        return !m_impl->MainView().upscalerFailed;
    }

    std::string_view Renderer::GetActiveUpscaler() const {
        const RHI::Upscaler* upscaler = m_impl->MainView().upscaler.get();
        return upscaler ? std::string_view(upscaler->GetName()) : std::string_view();
    }

    void Renderer::SetSharpness(float sharpness) {
        m_impl->ForEachView([&](RenderView& view) { view.sharpness = std::clamp(sharpness, 0.0f, 1.0f); });
    }

    float Renderer::GetSharpness() const {
        return m_impl->MainView().sharpness;
    }

    void Renderer::SetTextureDetail(const TextureDetail& detail) {
        const TextureDetail clamped{std::clamp(detail.color, 0.0f, 1.0f), std::clamp(detail.relief, 0.0f, 1.0f)};
        m_impl->ForEachView([&](RenderView& view) { view.textureDetail = clamped; });
    }

    TextureDetail Renderer::GetTextureDetail() const {
        return m_impl->MainView().textureDetail;
    }

    Math::Vector2i Renderer::GetRenderSize() const {
        const RHI::Extent extent = m_impl->MainView().renderExtent;
        return {static_cast<int>(extent.width), static_cast<int>(extent.height)};
    }

    void Renderer::SetGridVisible(bool visible) {
        m_impl->MainView().grid = visible;
    }

    bool Renderer::IsGridVisible() const {
        return m_impl->MainView().grid;
    }

    void Renderer::SetJobSystem(JobSystem* jobs) {
        m_impl->jobs = jobs;
        // Une liste par 100 µs d'enregistrement : moins, couper coûterait plus que le gain.
        const std::uint32_t lists = m_impl->GetParallelism();
        m_impl->ForEachView([&](RenderView& view) {
            view.jobs = jobs;
            view.graph.SetParallelism(lists, 100.0);
        });
    }

    void Renderer::SetParallelRecording(bool enabled) {
        if (m_impl->parallelRecording != enabled) {
            m_impl->parallelRecording = enabled;
            m_impl->workersActive = enabled; // repart de l'état demandé ; ChooseWorkers juge ensuite
            m_impl->framesSinceSwitch = 0;
        }
    }

    bool Renderer::IsUsingWorkers() const {
        return m_impl->workersActive && m_impl->jobs != nullptr;
    }

    void Renderer::SetAsyncCompute(bool enabled) {
        m_impl->asyncCompute = enabled;
        m_impl->MainView().graph.SetAsyncCompute(enabled && HasAsyncCompute());
    }

    bool Renderer::IsAsyncCompute() const {
        return m_impl->asyncCompute && HasAsyncCompute();
    }

    bool Renderer::HasAsyncCompute() const {
        return m_impl->device->HasAsyncCompute();
    }

    bool Renderer::IsParallelRecording() const {
        return m_impl->parallelRecording;
    }

    void Renderer::SetOcclusionCulling(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetOcclusionCulling(enabled); });
    }

    bool Renderer::IsOcclusionCullingEnabled() const {
        return m_impl->MainView().meshes->IsOcclusionCullingEnabled();
    }

    void Renderer::SetGroundGeometryOnly(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetGroundGeometryOnly(enabled); });
    }

    bool Renderer::IsGroundGeometryOnly() const {
        return m_impl->MainView().meshes->IsGroundGeometryOnly();
    }

    void Renderer::SetLightShadowGround(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetLightShadowGround(enabled); });
    }

    bool Renderer::IsLightShadowGround() const {
        return m_impl->MainView().meshes->IsLightShadowGround();
    }

    void Renderer::SetShowShadowCascades(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetShowShadowCascades(enabled); });
    }

    bool Renderer::IsShowingShadowCascades() const {
        return m_impl->MainView().meshes->IsShowingShadowCascades();
    }

    void Renderer::SetRayTracedShadows(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetRayTracedShadows(enabled); });
    }

    bool Renderer::IsRayTracingShadows() const {
        return m_impl->MainView().meshes->IsRayTracingShadows();
    }

    void Renderer::SetRayTracedReflections(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetRayTracedReflections(enabled); });
    }

    bool Renderer::IsRayTracingReflections() const {
        return m_impl->MainView().meshes->IsRayTracingReflections();
    }

    void Renderer::SetShowRayShadowMask(bool enabled) {
        m_impl->ForEachView([&](RenderView& view) {
            if (view.rayShadows) {
                view.rayShadows->SetShowMask(enabled);
            }
        });
    }

    bool Renderer::IsShowingRayShadowMask() const {
        return m_impl->MainView().rayShadows && m_impl->MainView().rayShadows->IsShowingMask();
    }

    void Renderer::SetGBufferView(GBufferView view) {
        m_impl->MainView().lighting->SetView(view);
    }

    GBufferView Renderer::GetGBufferView() const {
        return m_impl->MainView().lighting->GetView();
    }

    void Renderer::SetAmbientOcclusion(AmbientOcclusionQuality quality) {
        m_impl->ForEachView([&](RenderView& view) { view.ambientOcclusion->SetQuality(quality); });
    }

    AmbientOcclusionQuality Renderer::GetAmbientOcclusion() const {
        return m_impl->MainView().ambientOcclusion->GetQuality();
    }

    void Renderer::SetContactShadows(ContactShadowQuality quality) {
        m_impl->ForEachView([&](RenderView& view) { view.contactShadows->SetQuality(quality); });
    }

    ContactShadowQuality Renderer::GetContactShadows() const {
        return m_impl->MainView().contactShadows->GetQuality();
    }

    void Renderer::SetGroundDetail(GroundDetail detail) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetGroundDetail(detail); });
    }

    GroundDetail Renderer::GetGroundDetail() const {
        return m_impl->MainView().meshes->GetGroundDetail();
    }

    void Renderer::SetVegetationDistance(VegetationDistance distance) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->GetTrees().SetDistance(distance); });
    }

    VegetationDistance Renderer::GetVegetationDistance() const {
        return m_impl->MainView().meshes->GetTrees().GetDistance();
    }

    void Renderer::SetModelDetail(ModelDetail detail) {
        m_impl->ForEachView([&](RenderView& view) { view.meshes->SetModelDetail(detail); });
    }

    ModelDetail Renderer::GetModelDetail() const {
        return m_impl->MainView().meshes->GetModelDetail();
    }

    void Renderer::SetCloudQuality(CloudQuality quality) {
        m_impl->ForEachView([&](RenderView& view) { view.clouds->SetQuality(quality); });
    }

    CloudQuality Renderer::GetCloudQuality() const {
        return m_impl->MainView().clouds->GetQuality();
    }

    std::string_view Renderer::GetPresentModeName() const {
        switch (m_impl->device->GetPresentMode()) {
            case RHI::PresentMode::Fifo: return "FIFO (synchronisé)";
            case RHI::PresentMode::FifoRelaxed: return "FIFO relaxed";
            case RHI::PresentMode::Mailbox: return "MAILBOX (sans déchirure)";
            case RHI::PresentMode::Immediate: return "IMMEDIATE (déchirure possible)";
            case RHI::PresentMode::Other: break;
        }
        return "autre";
    }

    std::optional<UI::TextureInfo> Renderer::LoadTexture(const std::filesystem::path& path) {
        return m_impl->overlay->LoadTexture(path);
    }

    std::optional<UI::TextureInfo> Renderer::CreateTexture(const ImageData& image) {
        return m_impl->overlay->CreateTexture(image);
    }

    bool Renderer::UpdateTexture(UI::TextureId id, const ImageData& image) {
        return m_impl->overlay->UpdateTexture(id, image);
    }

    std::optional<UI::FontRef> Renderer::LoadFont(const std::filesystem::path& path) {
        return m_impl->overlay->LoadFont(path);
    }

    void Renderer::SetAssetsDirectory(const std::filesystem::path& directory) {
        if (directory != m_impl->MainView().assetsDirectory) {
            m_impl->ForEachView([&](RenderView& view) { view.assetsDirectory = directory; });
            m_impl->models->SetAssetsDirectory(directory);
        }
    }

    std::optional<Math::Box3f> Renderer::LoadModel(const std::filesystem::path& path) {
        if (const GpuModel* model = m_impl->models->Find(path)) {
            return model->bounds;
        }
        return std::nullopt;
    }

    std::vector<std::string> Renderer::GetMaterialNames(const std::filesystem::path& path) {
        if (const GpuModel* model = m_impl->models->Find(path)) {
            return model->materialNames;
        }
        return {};
    }

    std::vector<std::string> Renderer::GetMorphNames(const std::filesystem::path& path) {
        if (const GpuModel* model = m_impl->models->Find(path)) {
            return model->morphNames;
        }
        return {};
    }

    void Renderer::PreviewMaterial(const std::filesystem::path& file, std::string text) {
        m_impl->models->PreviewMaterial(file, std::move(text));
    }

    std::vector<std::string> Renderer::GetAnimationNames(const std::filesystem::path& path) {
        std::vector<std::string> names;
        if (const GpuModel* model = m_impl->models->Find(path)) {
            for (const ModelAnimation& animation : model->skeleton.animations) {
                names.push_back(animation.name);
            }
        }
        return names;
    }

    bool Renderer::RequestCapture() {
        return m_impl->device->RequestCapture();
    }

    std::optional<ImageData> Renderer::TakeCapture() {
        return m_impl->device->TakeCapture();
    }

    UI::DrawList& Renderer::GetOverlay() {
        return m_impl->overlay->GetDrawList();
    }

    std::optional<Renderer::WorldScreenCanvas> Renderer::BeginWorldScreen(Entity entity, const WorldScreenComponent& screen) {
        // Écrans de la scène du jeu : vue principale.
        UI::DrawList* list = m_impl->MainView().worldScreens->BeginScreen(entity);
        if (!list) {
            return std::nullopt;
        }
        const Math::Vector2i pixels = WorldScreenRenderer::GetPixelSize(screen);
        return WorldScreenCanvas{*list, {static_cast<float>(pixels.x), static_cast<float>(pixels.y)}};
    }

    const RenderTimings& Renderer::GetTimings() const {
        return m_impl->MainView().timings;
    }

    std::string_view Renderer::GetDeviceName() const {
        return m_impl->device->GetName();
    }

    std::string_view Renderer::GetApiVersion() const {
        return m_impl->device->GetApiVersion();
    }

    std::pair<std::uint64_t, std::uint64_t> Renderer::GetGpuMemory() const {
        const RHI::MemoryUsage usage = m_impl->device->GetMemoryUsage();
        return {usage.device, usage.host};
    }
}
