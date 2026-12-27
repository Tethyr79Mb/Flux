#include "Panels/ModelViewer.hpp"

#include <Flux/Assets/Model.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Components/Sky.hpp>
#include <Flux/UI/DrawList.hpp>
#include <Flux/UI/Icons.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <format>
#include <numbers>
#include <string>

namespace FluxEditor {
    using namespace Flux;
    using Math::Vector2f;
    using Math::Vector2i;
    using Math::Vector3d;
    using Math::Vector3f;

    namespace {
        constexpr std::string_view PanelTitle = "Modèle";
        constexpr float MaxPitch = 1.55f; // un peu moins que la verticale : le haut de l'image reste défini

        bool Contains(const UI::Rect& rect, Vector2f point) {
            return point.x >= rect.min.x && point.y >= rect.min.y && point.x < rect.max.x && point.y < rect.max.y;
        }

        // Panorama du studio : livré avec le moteur (Engine/assets/editeur), hors des assets du projet. Un chemin absolu
        // passe tel quel au ciel (dossier des assets / chemin absolu = chemin absolu).
        std::string StudioPanorama() {
            return Platform::ToGenericUtf8(Platform::GetExecutableDirectory() / "assets" / "editeur" / "Studio.png");
        }

        std::string Thousands(std::size_t value) {
            std::string digits = std::to_string(value);
            for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) {
                digits.insert(static_cast<std::size_t>(i), " "); // espace simple : la police n'a pas l'espace fine
            }
            return digits;
        }
    }

    bool ModelViewer::IsModel(const std::filesystem::path& path) {
        std::string extension = Platform::ToUtf8(path.extension());
        std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return extension == ".glb" || extension == ".gltf";
    }

    void ModelViewer::Open(Engine& engine, const std::filesystem::path& path) {
        const std::filesystem::path normal = path.lexically_normal();
        m_opened = true;
        for (std::size_t i = 0; i < m_open.size(); ++i) {
            if (m_open[i]->path.lexically_normal() == normal) {
                m_active = static_cast<int>(i);
                return;
            }
        }
        auto open = std::make_unique<OpenModel>();
        open->path = path;
        Load(engine, *open);
        m_open.push_back(std::move(open));
        m_active = static_cast<int>(m_open.size()) - 1;
    }

    std::string ModelViewer::GetTabLabel(std::size_t index) const {
        return Platform::ToUtf8(m_open[index]->path.filename());
    }

    void ModelViewer::CloseTab(std::size_t index) {
        m_closed.push_back(std::move(m_open[index]));
        m_open.erase(m_open.begin() + static_cast<std::ptrdiff_t>(index));
        const int closed = static_cast<int>(index);
        if (m_active == closed) {
            // L'onglet voisin prend la place ; plus aucun : retour à la scène.
            m_active = m_open.empty() ? -1 : std::min(closed, static_cast<int>(m_open.size()) - 1);
        } else if (m_active > closed) {
            --m_active;
        }
    }

    void ModelViewer::Load(Engine& engine, OpenModel& open) {
        // Géométrie seule, sans les images ni la préparation au rendu : rapide, et les noms des matériaux restent ceux
        // du fichier (PrepareModel réunit les matériaux identiques). Le rendu charge le modèle de son côté.
        Info& info = open.info;
        if (auto model = LoadModelFile(open.path, false, false)) {
            info.vertices = model->vertices.size();
            info.triangles = model->indices.size() / 3;
            info.bounds = model->bounds;
            info.animated = model->IsAnimated();
            info.warnings = std::move(model->warnings);
            for (const ModelMaterial& material : model->materials) {
                info.materials.push_back(material.name.empty() ? "(sans nom)" : material.name);
            }
        } else {
            info.error = model.error();
        }

        if (info.error.empty()) {
            const Project* project = engine.GetProject();
            open.pending = std::async(std::launch::async, &ModelViewer::ComputeDetails, open.path,
                                      project ? project->assetsDirectory : std::filesystem::path{});
        }

        Scene& scene = open.scene;
        open.model = scene.CreateEntity("Modèle");
        scene.Add<ModelComponent>(open.model);
        ShowModelFile(engine, open);
        // Sol sous le modèle, pour son ombre : une dalle assez grande pour le modèle vu de loin (son aspect :
        // ApplyLighting, qui le retire quand « Sol » est décoché).
        open.ground = scene.CreateEntity("Sol");
        const Vector3f size = info.bounds.GetSize();
        // Bien plus grand que le modèle : son bord se perd au loin dans le fond au lieu de couper l'image.
        const float extent = std::max({size.x, size.z, 1.0f}) * 40.0f;
        const float thickness = std::max(std::max({size.x, size.z, 1.0f}) * 0.01f, 0.01f);
        TransformComponent& groundTransform = scene.Get<TransformComponent>(open.ground);
        const Vector3f center = info.bounds.GetCenter();
        groundTransform.position = {center.x, info.bounds.min.y - 0.5 * thickness, center.z};
        groundTransform.scale = {extent, thickness, extent};
        open.sky = scene.CreateEntity("Ciel");
        scene.Add<SkyComponent>(open.sky);
        ApplyLighting(engine, open);
        Frame(open);
        open.yaw = 0.6f; // de trois quarts, un peu au-dessus : on voit le dessus et deux côtés
        open.pitch = -0.35f;
    }

    ModelViewer::Details ModelViewer::ComputeDetails(const std::filesystem::path& path, const std::filesystem::path& assets) {
        Details details;
        const auto triangles = [](const std::vector<ModelPrimitive>& primitives) {
            std::size_t count = 0;
            for (const ModelPrimitive& primitive : primitives) {
                count += primitive.indexCount / 3;
            }
            return count;
        };
        // Comme au chargement pour le rendu (sans les images) : mêmes niveaux simplifiés que ceux dessinés.
        if (auto model = LoadModelFile(path, false, false)) {
            PrepareModel(*model, true);
            details.lodTriangles.push_back(triangles(model->primitives));
            for (const ModelLod& lod : model->lods) {
                details.lodTriangles.push_back(triangles(lod.primitives));
                details.lodErrors.push_back(lod.error);
            }
        }
        const std::filesystem::path collision =
            path.parent_path() / (Platform::ToUtf8(path.stem()) + "-collision" + Platform::ToUtf8(path.extension()));
        std::error_code error;
        if (!assets.empty() && std::filesystem::is_regular_file(collision, error)) {
            if (auto model = LoadModelFile(collision, false, false)) {
                details.collision = Platform::ToGenericUtf8(collision.lexically_relative(assets));
                details.collisionTriangles = model->indices.size() / 3;
            }
        }
        return details;
    }

    void ModelViewer::ShowModelFile(Engine& engine, OpenModel& open) const {
        const Project* project = engine.GetProject();
        ModelComponent& component = open.scene.Get<ModelComponent>(open.model);
        if (open.showCollision && !open.details.collision.empty()) {
            component.model = open.details.collision;
            component.forcedLod = -1;
        } else {
            component.model = project ? Platform::ToGenericUtf8(open.path.lexically_relative(project->assetsDirectory)) : std::string{};
            component.forcedLod = open.lodChoice - 1;
        }
    }

    void ModelViewer::ApplyLighting(Engine& engine, OpenModel& open) const {
        Scene& scene = open.scene;
        SkyComponent& sky = scene.Get<SkyComponent>(open.sky);
        if (m_lighting.studio) {
            sky = SkyComponent{};
            sky.image = StudioPanorama();
            sky.luminance = m_lighting.luminance;
            // Le ciel multiplie sa lumière ambiante et ses reflets par ambient x luminance / 20 (échelle d'avant les
            // unités physiques, voir SkyRenderer) : à 5000 cd/m², ambient 1 les rendait 1300 fois plus forts que le fond
            // et l'exposition butait à EV 17. Ici, 1 donne au studio le même éclat dans les reflets que vu en fond.
            constexpr float NitsPerShaderUnit = 80000.0f / std::numbers::pi_v<float>; // Photometry::NitsPerUnit
            sky.ambient = m_lighting.ambient * SkyComponent{}.luminance / NitsPerShaderUnit;
        } else {
            // Ciel de la scène ouverte (fond, nébuleuse...), éclairé par le soleil réglé ici.
            sky = SkyComponent{};
            for (const auto [entity, sceneSky] : engine.GetScene().GetRegistry().view<const SkyComponent>().each()) {
                sky = sceneSky; // sa lumière ambiante comprise
                break;
            }
        }
        sky.sunElevation = m_lighting.sunElevation;
        sky.sunAzimuth = m_lighting.sunAzimuth;
        sky.sunIlluminance = m_lighting.sunIlluminance;
        sky.autoExposure = true;
        sky.exposure = m_lighting.exposure;
        sky.minEv100 = 3.0f;
        sky.maxEv100 = 17.0f;
        if (!m_lighting.ground) {
            scene.Remove<MeshRendererComponent>(open.ground);
        } else if (!scene.TryGet<MeshRendererComponent>(open.ground)) {
            MeshRendererComponent& ground = scene.Add<MeshRendererComponent>(open.ground);
            ground.color = {0.18f, 0.18f, 0.18f}; // gris moyen, mat : ne vole pas la vedette au modèle
            ground.roughness = 0.85f;
        }
    }

    void ModelViewer::Frame(OpenModel& open) {
        const Math::Box3f& bounds = open.info.bounds;
        const Vector3f center = bounds.GetCenter();
        const float radius = std::max(0.5f * Math::Length(bounds.GetSize()), 0.05f);
        open.target = Vector3d(center);
        // La sphère englobante tient presque dans le champ vertical : elle déborde la boîte du modèle, qui reste
        // ainsi entière sous presque tous les angles (la sphère entière le laissait à un tiers de la largeur).
        open.distance = 0.8 * radius / std::sin(0.5 * static_cast<double>(open.camera.verticalFov));
    }

    void ModelViewer::UpdateCamera(Engine& engine, OpenModel& open, const UI::Rect& view) {
        const Input& input = engine.GetWindow().GetInput();
        const UI::Context& ui = engine.GetUi();
        const Vector2f mouse = input.GetMousePosition();
        const bool mouseInView = Contains(view, mouse) && !ui.WantsMouse();

        // Glissement commencé dans la vue : il continue même si la souris en sort.
        if (m_drag == 0 && mouseInView) {
            if (input.WasMouseButtonPressed(MouseButton::Left) || input.WasMouseButtonPressed(MouseButton::Right)) {
                m_drag = 1;
            } else if (input.WasMouseButtonPressed(MouseButton::Middle)) {
                m_drag = 2;
            }
            m_lastMouse = mouse;
        }
        const Vector2f delta = mouse - m_lastMouse;
        m_lastMouse = mouse;
        if (m_drag == 1) {
            open.yaw -= delta.x * 0.006f;
            open.pitch = std::clamp(open.pitch - delta.y * 0.006f, -MaxPitch, MaxPitch);
            if (!input.IsMouseButtonDown(MouseButton::Left) && !input.IsMouseButtonDown(MouseButton::Right)) {
                m_drag = 0;
            }
        } else if (m_drag == 2) {
            // Le point sous la souris suit la souris (à la distance du centre visé).
            const double height = std::max(view.max.y - view.min.y, 1.0f);
            const double metersPerPixel = 2.0 * open.distance * std::tan(0.5 * static_cast<double>(open.camera.verticalFov)) / height;
            open.target = open.target - Vector3d(open.camera.GetRight()) * (static_cast<double>(delta.x) * metersPerPixel)
                        + Vector3d(open.camera.GetUp()) * (static_cast<double>(delta.y) * metersPerPixel);
            if (!input.IsMouseButtonDown(MouseButton::Middle)) {
                m_drag = 0;
            }
        }
        if (mouseInView && input.GetWheelDelta() != 0.0f) {
            open.distance = std::clamp(open.distance * std::pow(0.85, static_cast<double>(input.GetWheelDelta())), 0.01, 1.0e7);
        }
        if (mouseInView && !ui.WantsKeyboard() && input.WasLetterPressed('F')) {
            Frame(open);
        }

        Camera& camera = open.camera;
        camera.yaw = open.yaw;
        camera.pitch = open.pitch;
        camera.roll = 0.0f;
        camera.position = {};
        camera.position.offset = open.target - Vector3d(camera.GetForward()) * open.distance;
        // Reverse-Z infini : le plan proche seul compte ; près d'un petit objet, il doit être plus près encore.
        camera.nearPlane = static_cast<float>(std::clamp(open.distance * 0.01, 0.005, 0.5));
    }

    void ModelViewer::Update(Engine& engine, const UI::Rect& view) {
        const bool active = IsActive();
        m_closed.clear(); // le rendu de l'image précédente est enregistré : leur scène ne sert plus
        if (m_viewId && m_open.empty()) {
            engine.GetRenderer().DestroyView(*m_viewId);
            m_viewId.reset();
        }
        if (!active) {
            if (m_wasActive) {
                m_drag = 0;
            }
            m_wasActive = false;
            return;
        }
        OpenModel& open = *m_open[static_cast<std::size_t>(m_active)];
        UI::Context& ui = engine.GetUi();
        if (!m_wasActive) {
            if (!m_panelPlaced) {
                ui.DockPanelNextTo(PanelTitle, "Inspecteur");
                m_panelPlaced = true;
            }
            ui.FocusPanel(PanelTitle);
        }
        Renderer& renderer = engine.GetRenderer();
        if (!m_viewId) {
            // Sans grille (la grille de la scène, à y = 0, couperait le modèle).
            m_viewId = renderer.CreateView();
        }
        m_wasActive = true;
        // L'aperçu couvre la vue : la caméra de la scène ne bouge pas, et la scène n'est pas dessinée.
        engine.SetCameraInputEnabled(false);
        renderer.SetSceneVisible(false);
        if (std::exchange(m_lightingChanged, false)) {
            for (const std::unique_ptr<OpenModel>& model : m_open) {
                ApplyLighting(engine, *model);
            }
        }
        if (m_viewId) {
            renderer.SetViewGBufferView(*m_viewId, m_view);
        }
        if (open.pending.valid() && open.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            open.details = open.pending.get();
            open.detailsReady = true;
            open.lodLabels = {"Automatique", "Complet"};
            for (std::size_t level = 1; level < open.details.lodTriangles.size(); ++level) {
                open.lodLabels.push_back(std::format("Niveau {}", level));
            }
            open.lodLabelViews.assign(open.lodLabels.begin(), open.lodLabels.end());
        }
        UpdateCamera(engine, open, view);
        // Dessiné dans l'image de la vue d'aperçu, posée sur la zone de la vue 3D (sous les panneaux).
        const Vector2f size = view.max - view.min;
        const Vector2i pixels{static_cast<int>(std::round(size.x)), static_cast<int>(std::round(size.y))};
        if (m_viewId) {
            if (const std::optional<UI::TextureInfo> image = renderer.DrawView(*m_viewId, open.scene, open.camera, pixels)) {
                renderer.GetOverlay().AddImage(view.min, view.max, image->id);
            }
        }
        DrawPanel(engine, open);
        if (!open.info.error.empty()) {
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            list.AddText(view.min + Vector2f{12.0f, 12.0f}, "Modèle illisible : " + open.info.error, ui.GetStyle().fontSize,
                         ui.GetStyle().text);
        }
    }

    void ModelViewer::DrawPanel(Engine& engine, OpenModel& open) {
        UI::Context& ui = engine.GetUi();
        const float screenWidth = static_cast<float>(engine.GetWindow().GetSize().x);
        ui.SetNextPanelIcon(UI::Icon::Model);
        if (ui.BeginPanel(PanelTitle, {std::max(316.0f, screenWidth - 752.0f), 8.0f}, 368.0f, 0.0f)) {
            const Info& info = open.info;
            ui.Text(Platform::ToUtf8(open.path.filename()));
            if (ui.Button("Cadrer", UI::Icon::Camera)) {
                Frame(open);
            }
            ui.SetItemTooltip("Tout le modèle dans la vue (F, souris sur la vue)");
            ui.HelpText("Glisser (clic gauche ou droit) : tourner autour. Clic milieu : déplacer. Molette : avancer.");

            if (ui.CollapsingHeader("Infos", true, UI::Icon::Info)) {
                if (!info.error.empty()) {
                    ui.Text("Illisible : " + info.error);
                } else {
                    const Vector3f size = info.bounds.GetSize();
                    ui.LabelText("Triangles", Thousands(info.triangles));
                    ui.LabelText("Sommets", Thousands(info.vertices));
                    ui.LabelText("Taille", std::format("{:.2f} × {:.2f} × {:.2f} m", size.x, size.y, size.z));
                    ui.LabelText("Matériaux", std::to_string(info.materials.size()));
                    ui.LabelText("Animé", info.animated ? "oui" : "non");
                    for (const std::string& warning : info.warnings) {
                        ui.TextDisabled(warning);
                    }
                }
            }
            if (!info.materials.empty() && ui.CollapsingHeader("Matériaux", true, UI::Icon::Image)) {
                m_modelMaterials.Draw(engine, open.path, info.materials, false, m_materials);
            }
            if (ui.CollapsingHeader("Affichage", true, UI::Icon::Inspector)) {
                int view = static_cast<int>(m_view);
                ui.Choice("Vue", view, GBufferViewLabels);
                m_view = static_cast<GBufferView>(view);
                ui.SetItemTooltip("Couleur de base, normales, métal et rugosité... à la place de l'éclairage");
                DrawDetails(engine, open);
            }
            if (ui.CollapsingHeader("Éclairage", true, UI::Icon::Light)) {
                Lighting& l = m_lighting;
                bool changed = false;
                changed |= ui.Checkbox("Studio", l.studio);
                ui.SetItemTooltip("Coché : fond gris et boîtes à lumière (reflets sur le métal).\n"
                                  "Décoché : le ciel de la scène ouverte.");
                if (l.studio) {
                    changed |= ui.DragFloat("Luminance du studio", l.luminance, 50.0f, 0.0, 200000.0, 0);
                    ui.SetItemTooltip("cd/m² du blanc des boîtes à lumière ; le fond en a environ 10 fois moins");
                    changed |= ui.DragFloat("Lumière ambiante", l.ambient, 0.01f, 0.0, 10.0, 2);
                    ui.SetItemTooltip("Lumière et reflets venus du studio : 1 comme en vrai, plus pour déboucher les ombres");
                }
                changed |= ui.DragFloat("Hauteur du soleil", l.sunElevation, 0.5f, -90.0, 90.0, 1);
                changed |= ui.DragFloat("Direction du soleil", l.sunAzimuth, 0.5f, -360.0, 360.0, 1);
                changed |= ui.DragFloat("Éclairement (lux)", l.sunIlluminance, 200.0f, 0.0, 200000.0, 0);
                changed |= ui.DragFloat("Exposition", l.exposure, 0.02f, -10.0, 10.0, 2);
                ui.SetItemTooltip("Décalage de l'exposition automatique, en stops");
                changed |= ui.Checkbox("Sol", l.ground);
                if (changed) {
                    m_lightingChanged = true; // appliqué à tous les modèles ouverts, à l'image suivante
                }
            }
        }
        ui.EndPanel();
    }

    void ModelViewer::SetOrbit(bool frame, std::optional<float> yaw, std::optional<float> pitch, std::optional<double> distance) {
        if (!IsActive()) {
            return;
        }
        OpenModel& open = *m_open[static_cast<std::size_t>(m_active)];
        if (frame) {
            Frame(open);
        }
        open.yaw = yaw.value_or(open.yaw);
        open.pitch = std::clamp(pitch.value_or(open.pitch), -MaxPitch, MaxPitch);
        open.distance = std::clamp(distance.value_or(open.distance), 0.01, 1.0e7);
    }

    std::string ModelViewer::Describe() const {
        if (!IsActive()) {
            return std::format("Aucun modèle affiché ({} ouvert(s)).", m_open.size());
        }
        const OpenModel& open = *m_open[static_cast<std::size_t>(m_active)];
        const Info& info = open.info;
        const Lighting& l = m_lighting;
        std::string text = std::format("Modèle affiché : {} ({} ouvert(s))\n", Platform::ToGenericUtf8(open.path), m_open.size());
        if (!info.error.empty()) {
            text += "Illisible : " + info.error + "\n";
        }
        const Vector3f size = info.bounds.GetSize();
        text += std::format("{} triangles, {} sommets, {:.2f} x {:.2f} x {:.2f} m, {} matériaux{}\n", info.triangles,
                            info.vertices, size.x, size.y, size.z, info.materials.size(), info.animated ? ", animé" : "");
        for (const std::string& material : info.materials) {
            text += "- " + material + "\n";
        }
        text += std::format("Caméra : lacet {:.3f}, tangage {:.3f} rad, distance {:.2f} m, visée [{:.2f}, {:.2f}, {:.2f}]\n",
                            open.yaw, open.pitch, open.distance, open.target.x, open.target.y, open.target.z);
        text += std::format("Éclairage : studio {}, luminance {} cd/m², ambiante {}, soleil hauteur {} direction {} "
                            "{} lux, exposition {}, sol {}",
                            l.studio, l.luminance, l.ambient, l.sunElevation, l.sunAzimuth, l.sunIlluminance, l.exposure,
                            l.ground);
        return text;
    }

    void ModelViewer::DrawDetails(Engine& engine, OpenModel& open) {
        UI::Context& ui = engine.GetUi();
        if (!open.info.error.empty()) {
            return;
        }
        if (!open.detailsReady) {
            ui.TextDisabled("Niveaux de détail et collision : calcul en cours...");
            return;
        }
        const Details& details = open.details;
        bool changed = false;
        if (details.lodTriangles.size() > 1) {
            ui.BeginDisabled(open.showCollision);
            changed |= ui.Choice("Détail", open.lodChoice, open.lodLabelViews);
            ui.EndDisabled();
            ui.SetItemTooltip("Automatique : selon la distance, comme en jeu");
            for (std::size_t level = 0; level < details.lodTriangles.size(); ++level) {
                ui.LabelText(level == 0 ? std::string("Complet") : std::format("Niveau {}", level),
                             level == 0 ? Thousands(details.lodTriangles[0]) + " triangles"
                                        : std::format("{} triangles, écart {:.3f} m", Thousands(details.lodTriangles[level]),
                                                      details.lodErrors[level - 1]));
            }
        } else if (!details.lodTriangles.empty()) {
            ui.TextDisabled("Pas de niveau simplifié (modèle animé, petit, ou rien à gagner).");
        }
        if (!details.collision.empty()) {
            changed |= ui.Checkbox("Collision", open.showCollision);
            ui.SetItemTooltip(details.collision + " : à la place du modèle");
            ui.LabelText("Triangles de collision", Thousands(details.collisionTriangles));
        } else {
            ui.TextDisabled("Pas de modèle de collision (<nom>-collision.glb à côté).");
        }
        if (changed) {
            ShowModelFile(engine, open);
        }
    }

    void ModelViewer::FileMoved(Engine& engine, const std::filesystem::path& from, const std::filesystem::path& to) {
        const std::filesystem::path normalFrom = from.lexically_normal();
        for (const std::unique_ptr<OpenModel>& open : m_open) {
            const std::filesystem::path normal = open->path.lexically_normal();
            const std::filesystem::path relative = normal.lexically_relative(normalFrom);
            if (normal != normalFrom && (relative.empty() || *relative.begin() == "..")) {
                continue; // ni ce fichier, ni dans ce dossier
            }
            open->path = normal == normalFrom ? to : to / relative;
            ShowModelFile(engine, *open);
        }
    }

    void ModelViewer::FileDeleted(const std::filesystem::path& path) {
        const std::filesystem::path normalPath = path.lexically_normal();
        for (std::size_t i = m_open.size(); i-- > 0;) {
            const std::filesystem::path normal = m_open[i]->path.lexically_normal();
            const std::filesystem::path relative = normal.lexically_relative(normalPath);
            if (normal == normalPath || (!relative.empty() && *relative.begin() != "..")) {
                CloseTab(i);
            }
        }
    }
}
