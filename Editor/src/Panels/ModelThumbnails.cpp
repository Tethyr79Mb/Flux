#include "Panels/ModelThumbnails.hpp"

#include <Flux/Assets/Model.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Components/Sky.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace FluxEditor {
    using namespace Flux;
    using Math::Vector3d;
    using Math::Vector3f;

    namespace {
        constexpr int ImageSize = 2 * ThumbnailAtlas::SlotSize; // réduite de moitié ensuite : bords adoucis
        constexpr int SettleFrames = 30;   // images après le chargement : exposition et anticrénelage posés
        constexpr int MaxFrames = 600;     // modèle qui ne finit pas de charger (dix secondes à 60 images/s) : pris tel quel
        constexpr int ReadFrames = 30;     // lecture jamais arrivée : abandon (ne devrait pas arriver)
        constexpr auto IdleDelay = std::chrono::seconds(3); // plus rien à dessiner : la vue rend sa mémoire vidéo
    }

    void ModelThumbnails::Update(Engine& engine, ThumbnailAtlas& atlas) {
        Renderer& renderer = engine.GetRenderer();
        const auto now = std::chrono::steady_clock::now();

        if (m_step == Step::Idle) {
            const Project* project = engine.GetProject();
            std::optional<ThumbnailAtlas::RenderRequest> request = project ? atlas.TakeRenderRequest() : std::nullopt;
            if (!request) {
                if (m_view && now - m_idleSince > IdleDelay) {
                    renderer.DestroyView(*m_view);
                    m_view.reset();
                }
                return;
            }
            m_request = std::move(*request);
            if (m_request.kind == ThumbnailAtlas::Kind::Material) {
                // Sphère de diamètre 1 m, centrée : rien à lire pour la cadrer.
                std::promise<std::expected<Math::Box3f, std::string>> sphere;
                sphere.set_value(Math::Box3f{{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}});
                m_bounds = sphere.get_future();
            } else {
                // Géométrie seule (sans images ni préparation) : la taille du modèle, pour le cadrer et poser le sol.
                m_bounds = std::async(std::launch::async, [path = m_request.source]() -> std::expected<Math::Box3f, std::string> {
                    auto model = LoadModelFile(path, false, false);
                    if (!model) {
                        return std::unexpected(model.error());
                    }
                    return model->bounds;
                });
            }
            m_step = Step::Bounds;
        }

        if (m_step == Step::Bounds) {
            if (m_bounds.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                return;
            }
            const std::expected<Math::Box3f, std::string> bounds = m_bounds.get();
            if (!bounds) {
                Finish(atlas, std::nullopt);
                return;
            }
            if (!m_view) {
                m_view = renderer.CreateView(); // sans grille : elle couperait le modèle
            }
            if (!m_view) {
                Finish(atlas, std::nullopt);
                return;
            }
            Start(engine, *bounds);
        }

        // Dessinée à chaque image tant que la vignette n'est pas lue : le modèle se charge, l'image se pose.
        renderer.DrawView(*m_view, m_scene, m_camera, {ImageSize, ImageSize});
        ++m_frames;
        if (m_step == Step::Draw) {
            // Quelques images d'abord : le rendu n'a vu la demande du modèle qu'à son premier dessin.
            const bool loading = m_frames < 3 || renderer.GetTimings().modelsLoading > 0;
            m_settledFrames = loading ? 0 : m_settledFrames + 1;
            if (m_settledFrames >= SettleFrames || m_frames >= MaxFrames) {
                renderer.ReadViewImage(*m_view);
                m_step = Step::Read;
                m_frames = 0;
            }
        } else if (m_step == Step::Read) {
            if (std::optional<ImageData> image = renderer.TakeViewImage(*m_view)) {
                Finish(atlas, std::move(image));
            } else if (m_frames >= ReadFrames) {
                Finish(atlas, std::nullopt);
            }
        }
    }

    void ModelThumbnails::Start(Engine& engine, const Math::Box3f& bounds) {
        Scene& scene = m_scene;
        if (m_model == NullEntity) {
            m_model = scene.CreateEntity("Modèle");
            scene.Add<ModelComponent>(m_model);
            m_ground = scene.CreateEntity("Sol"); // son aspect : plus bas, selon la vignette

            // Studio du visualiseur (ModelViewer::Lighting par défaut) : la vignette ressemble à ce qu'il montre.
            SkyComponent& sky = scene.Add<SkyComponent>(scene.CreateEntity("Ciel"));
            sky.image = Platform::ToGenericUtf8(Platform::GetExecutableDirectory() / "assets" / "editeur" / "Studio.png");
            sky.luminance = 20000.0f;
            constexpr float NitsPerShaderUnit = 80000.0f / std::numbers::pi_v<float>; // voir ModelViewer::ApplyLighting
            sky.ambient = 2.0f * SkyComponent{}.luminance / NitsPerShaderUnit;
            sky.sunElevation = 50.0f;
            sky.sunAzimuth = 35.0f;
            sky.sunIlluminance = 60000.0f;
            sky.autoExposure = true;
            sky.exposure = 0.3f;
            sky.minEv100 = 3.0f;
            sky.maxEv100 = 17.0f;
            // L'exposition passe d'un modèle à l'autre sans repartir de zéro : elle doit se poser en quelques images.
            sky.adaptationSpeed = 30.0f;
        }

        const Project* project = engine.GetProject();
        const std::filesystem::path assets = project ? project->assetsDirectory : std::filesystem::path{};
        const bool material = m_request.kind == ThumbnailAtlas::Kind::Material;
        ModelComponent& model = scene.Get<ModelComponent>(m_model);
        if (material) {
            // La sphère de l'éditeur (chemin absolu : pris tel quel par le rendu) porte le matériau par son seul
            // matériau glTF, « Sphere ».
            model.model = Platform::ToGenericUtf8(Platform::GetExecutableDirectory() / "assets" / "editeur" / "Sphere.glb");
            model.materials = "Sphere=" + Platform::ToGenericUtf8(m_request.source.lexically_relative(assets));
        } else {
            model.model = Platform::ToGenericUtf8(m_request.source.lexically_relative(assets));
            model.materials.clear();
        }
        // Une sphère seule sur le fond du studio, comme les vignettes de matériaux habituelles ; un modèle, posé sur
        // son sol (son ombre le situe).
        if (material) {
            scene.Remove<MeshRendererComponent>(m_ground);
        } else if (!scene.TryGet<MeshRendererComponent>(m_ground)) {
            MeshRendererComponent& ground = scene.Add<MeshRendererComponent>(m_ground);
            ground.color = {0.18f, 0.18f, 0.18f}; // comme le visualiseur : gris moyen, mat
            ground.roughness = 0.85f;
        }

        // Sol sous le modèle, bien plus grand que lui (son bord se perd dans le fond), comme ModelViewer::Load.
        const Vector3f size = bounds.GetSize();
        const Vector3f center = bounds.GetCenter();
        const float extent = std::max({size.x, size.z, 1.0f}) * 40.0f;
        const float thickness = std::max(std::max({size.x, size.z, 1.0f}) * 0.01f, 0.01f);
        TransformComponent& groundTransform = scene.Get<TransformComponent>(m_ground);
        groundTransform.position = {center.x, bounds.min.y - 0.5 * thickness, center.z};
        groundTransform.scale = {extent, thickness, extent};

        // Cadrage du visualiseur (ModelViewer::Frame) : de trois quarts, un peu au-dessus. La sphère d'un matériau
        // remplit presque l'image (un peu de fond autour pour la voir ronde).
        const float radius = material ? 0.5f : std::max(0.5f * Math::Length(size), 0.05f);
        const double fill = material ? 1.08 : 0.8;
        const double distance = fill * radius / std::sin(0.5 * static_cast<double>(m_camera.verticalFov));
        m_camera.yaw = 0.6f;
        m_camera.pitch = material ? -0.25f : -0.35f;
        m_camera.roll = 0.0f;
        m_camera.position = {};
        m_camera.position.offset = Vector3d(center) - Vector3d(m_camera.GetForward()) * distance;
        m_camera.nearPlane = static_cast<float>(std::clamp(distance * 0.01, 0.005, 0.5));

        m_frames = 0;
        m_settledFrames = 0;
        m_step = Step::Draw;
    }

    void ModelThumbnails::Finish(ThumbnailAtlas& atlas, std::optional<ImageData> image) {
        atlas.Deliver(m_request, std::move(image));
        m_request = {};
        m_step = Step::Idle;
        m_frames = 0;
        m_idleSince = std::chrono::steady_clock::now();
    }
}
