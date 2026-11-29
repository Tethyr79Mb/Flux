#include "Panels/MaterialDrop.hpp"

#include "Panels/ContentBrowser.hpp"
#include "Panels/MaterialPanel.hpp"
#include "Panels/SceneEditor.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/UI/DrawList.hpp>

#include <cmath>
#include <limits>

using namespace Flux;
using Math::Vector2f;

namespace FluxEditor {
    namespace {
        constexpr float LabelTextSize = 14.0f;
    }

    void MaterialDrop::Update(Engine& engine, SceneEditor& sceneEditor, const ContentBrowser& files, const UI::Rect& view) {
        const std::filesystem::path dragged = files.GetDraggedFile();
        const Project* project = engine.GetProject();
        if (dragged.empty() || !MaterialPanel::IsMaterial(dragged) || !project || engine.GetGameState() != GameState::Stopped) {
            if (m_active) {
                // Glissement fini ou abandonné : les triangles lus ne servent plus (un modèle peut peser des dizaines de Mo).
                m_models.clear();
                m_target.reset();
                m_lastMouse = {-1.0f, -1.0f};
                m_active = false;
            }
            return;
        }
        m_active = true;
        UI::Context& ui = engine.GetUi();
        const Input& input = engine.GetWindow().GetInput();
        const Vector2f mouse = input.GetMousePosition();
        const bool inView = mouse.x >= view.min.x && mouse.x < view.max.x && mouse.y >= view.min.y && mouse.y < view.max.y
                         && !ui.IsMouseOverPanel();
        if (!inView) {
            m_target.reset();
            m_lastMouse = {-1.0f, -1.0f};
            return;
        }
        // Tous les triangles des modèles sous la souris sont parcourus : seulement quand elle bouge.
        if (mouse.x != m_lastMouse.x || mouse.y != m_lastMouse.y) {
            m_lastMouse = mouse;
            m_target = FindTarget(engine, mouse, view);
        }
        const std::string material = Platform::ToGenericUtf8(dragged.lexically_relative(project->assetsDirectory));
        if (!input.IsMouseButtonDown(MouseButton::Left)) {
            // Lâché dans la vue : le Contenu oublie le glissement à cette frame.
            if (m_target) {
                sceneEditor.AssignModelMaterial(engine, m_target->model, m_target->material, material);
            }
            return;
        }
        // Le matériau visé, près de la souris (comme l'angle du gizmo de rotation).
        UI::DrawList& list = engine.GetRenderer().GetOverlay();
        const UI::Style& style = ui.GetStyle();
        const std::string label = m_target ? m_target->material + " : " + Platform::ToUtf8(dragged.stem())
                                           : std::string("Lâcher sur un modèle");
        const Vector2f padding{8.0f, 4.0f};
        const Vector2f min = mouse + Vector2f{16.0f, 8.0f};
        const Vector2f size = list.MeasureText(label, LabelTextSize) + padding * 2.0f;
        list.SetClipRect(view.min, view.max);
        list.AddRoundedRect(min, min + size, style.panelBackground, style.frameRounding);
        list.AddText(min + padding, label, LabelTextSize, m_target ? style.text : style.textDisabled);
        list.ResetClipRect();
    }

    const ModelData* MaterialDrop::GetModel(Engine& engine, const std::string& model) {
        auto found = m_models.find(model);
        if (found == m_models.end()) {
            const std::filesystem::path path = engine.GetProject()->assetsDirectory / Platform::PathFromUtf8(model);
            auto data = LoadModelFile(path, false, false);
            if (!data) {
                Log::Warning("{} : {}", model, data.error());
            }
            found = m_models.emplace(model, data ? std::optional<ModelData>(std::move(*data)) : std::nullopt).first;
        }
        return found->second ? &*found->second : nullptr;
    }

    std::optional<MaterialDrop::Target> MaterialDrop::FindTarget(Engine& engine, Vector2f mouse, const UI::Rect& view) {
        Scene& scene = engine.GetScene();
        const Camera& camera = engine.GetCamera();
        const Ray ray = ScreenProjection(camera, view.min, view.max).GetRay(mouse);
        scene.ComputeRelativeTransforms(camera.position, m_transforms);
        std::optional<Target> best;
        double bestDistance = std::numeric_limits<double>::max();
        for (const RelativeTransform& transform : m_transforms) {
            const auto* component = scene.TryGet<ModelComponent>(transform.entity);
            if (!component || !component->visible || component->model.empty()) {
                continue;
            }
            // La boîte d'abord : les triangles d'un modèle ne sont lus que s'il peut être touché plus près.
            const std::optional<Math::Box3f> box = engine.GetMeshBounds(transform.entity);
            const std::optional<double> entry = box ? IntersectBox(ray, transform, *box) : std::nullopt;
            if (!entry || *entry >= bestDistance) {
                continue;
            }
            const ModelData* model = GetModel(engine, component->model);
            if (!model) {
                continue;
            }
            const std::optional<ModelRayHit> hit = IntersectModel(ray, transform, *model);
            if (hit && hit->distance < bestDistance && hit->material < model->materials.size()) {
                bestDistance = hit->distance;
                best = Target{component->model, model->materials[hit->material].name};
            }
        }
        // Un matériau sans nom (glb mal exporté) ne peut pas être désigné dans la liste.
        if (best && best->material.empty()) {
            best.reset();
        }
        return best;
    }
}
