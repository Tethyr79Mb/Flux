#include "EditorLayout.hpp"

#include "Panels/MaterialLibrary.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/UI/Context.hpp>

#include <fstream>
#include <iterator>
#include <string>

namespace FluxEditor {
    using namespace Flux;

    void EditorLayout::Load(UI::Context& ui) {
        m_loaded = true;
        std::ifstream file(FilePath(), std::ios::binary);
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        if (!file.is_open() || !ui.LoadDockLayout(text)) {
            BuildDefault(ui); // premier lancement, ou fichier abîmé
        }
    }

    void EditorLayout::Save(Engine& engine) const {
        if (!m_loaded) {
            return; // l'éditeur n'a pas démarré : rien à retenir, et l'ancien fichier reste
        }
        std::ofstream file(FilePath(), std::ios::binary | std::ios::trunc);
        file << engine.GetUi().SaveDockLayout();
        if (!file) {
            Log::Warning("disposition de l'éditeur non enregistrée");
        }
    }

    void EditorLayout::DrawWindowMenu(Engine& engine, MaterialLibrary& materials) {
        UI::Context& ui = engine.GetUi();
        if (ui.BeginMenu("Fenêtre")) {
            if (ui.MenuItem("Bibliothèque de matériaux", {}, true, UI::Icon::Image)) {
                materials.Show();
            }
            ui.Separator();
            if (ui.MenuItem("Vue seule en plein écran", "F11")) {
                SetViewOnly(engine, true);
            }
            if (ui.MenuItem("Réinitialiser la disposition")) {
                BuildDefault(ui);
            }
            ui.EndMenu();
        }
    }

    void EditorLayout::SetViewOnly(Engine& engine, bool viewOnly) {
        m_viewOnly = viewOnly;
        engine.GetWindow().SetFullscreen(viewOnly);
    }

    void EditorLayout::HandleShortcuts(Engine& engine, bool playing) {
        Window& window = engine.GetWindow();
        const Input& input = window.GetInput();
        if (input.WasKeyPressed(Key::F11)) {
            // Le moteur a déjà basculé le plein écran de la fenêtre à cette frame : la vue seule le suit.
            m_viewOnly = window.IsFullscreen();
        } else if (m_viewOnly && !window.IsFullscreen()) {
            m_viewOnly = false; // sortie du plein écran par Alt+Entrée : les panneaux reviennent avec la bordure
        } else if (m_viewOnly && !playing && input.WasKeyPressed(Key::Escape) && !engine.GetUi().WantsKeyboard()) {
            SetViewOnly(engine, false);
        }
    }

    UI::Rect EditorLayout::Update(Engine& engine) {
        UI::Context& ui = engine.GetUi();
        if (!m_loaded) {
            Load(ui);
        }
        const Math::Vector2i size = engine.GetWindow().GetSize();
        if (m_viewOnly) {
            // Sans DockSpace à cette frame, la disposition reste en mémoire telle quelle pour le retour des panneaux.
            const UI::Rect view{{0.0f, 0.0f}, {static_cast<float>(size.x), static_cast<float>(size.y)}};
            engine.GetRenderer().SetSceneViewport(view.min, view.max);
            return view;
        }
        const UI::Rect view = ui.DockSpace({0.0f, ui.GetMenuBarHeight()},
                                           {static_cast<float>(size.x), static_cast<float>(size.y) - ui.GetStatusBarHeight()});
        engine.GetRenderer().SetSceneViewport(view.min, view.max);
        return view;
    }

    // Placer et Scènes en onglets à gauche, inspecteur à droite, contenu, caméra et console en bas, la vue 3D au centre.
    // Les panneaux du jeu et les Paramètres flottent dans la vue.
    void EditorLayout::BuildDefault(UI::Context& ui) {
        const UI::DockId root = ui.ClearDockLayout();
        const auto [left, rest] = ui.SplitDock(root, UI::DockSide::Left, 0.2f);
        const auto [right, middle] = ui.SplitDock(rest, UI::DockSide::Right, 0.3f);
        const UI::DockId bottom = ui.SplitDock(middle, UI::DockSide::Bottom, 0.3f).side; // le reste : la vue 3D
        ui.DockPanel("Placer", left);
        ui.DockPanel("Scènes", left);
        ui.DockPanel("Inspecteur", right);
        ui.DockPanel("Contenu", bottom);
        ui.DockPanel("Caméra", bottom);
        ui.DockPanel("Console", bottom);
    }

    std::filesystem::path EditorLayout::FilePath() {
        // Numéro changé quand la disposition par défaut gagne un panneau (v2 : « Placer » ; v3 : « Scènes » remplace
        // « Hiérarchie ») : l'ancienne n'est plus relue, sinon le nouveau panneau flotterait au milieu de la vue.
        return Platform::GetExecutableDirectory() / "FluxEditor.layout.v3.json";
    }
}
