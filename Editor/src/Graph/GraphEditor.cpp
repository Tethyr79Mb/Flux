#include "Graph/GraphEditor.hpp"

#include "Panels/FieldWidget.hpp"

#include <Flux/Core/EditorExtensions.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Platform/Dialogs.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/SceneSerializer.hpp>
#include <Flux/UI/DrawList.hpp>

#include <algorithm>
#include <expected>
#include <format>
#include <system_error>

namespace FluxEditor {
    using namespace Flux;

    namespace {
        constexpr auto CheckInterval = std::chrono::seconds(1); // fichier changé hors de l'éditeur

        std::expected<std::string, std::string> ReadText(const std::filesystem::path& path) {
            std::vector<std::uint8_t> bytes;
            if (!Platform::ReadFileBytes(path, bytes)) {
                return std::unexpected("fichier introuvable ou illisible");
            }
            return std::string(bytes.begin(), bytes.end());
        }

        std::filesystem::file_time_type WriteTime(const std::filesystem::path& path) {
            std::error_code error;
            return std::filesystem::last_write_time(path, error);
        }

        // Identifiants des nœuds sélectionnés : ils survivent à une relecture, pas les indices.
        std::vector<std::string> SelectedIds(const GraphDocument& document, const GraphCanvas& canvas) {
            std::vector<std::string> ids;
            for (const int node : canvas.GetSelection()) {
                ids.push_back(document.GetNodeId(node));
            }
            return ids;
        }

        void SelectIds(const GraphDocument& document, GraphCanvas& canvas, const std::vector<std::string>& ids) {
            std::vector<int> nodes;
            for (int node = 0; node < document.GetNodeCount(); ++node) {
                if (std::ranges::contains(ids, document.GetNodeId(node))) {
                    nodes.push_back(node);
                }
            }
            canvas.Reset();
            canvas.SetSelection(std::move(nodes));
        }
    }

    std::string GraphEditor::OpenGraph::GetName() const {
        if (path.empty()) {
            return "Sans fichier";
        }
        std::string name = Platform::ToUtf8(path.filename());
        if (name.ends_with(extension)) {
            name.resize(name.size() - extension.size());
        }
        return name;
    }

    std::string GraphEditor::GetTabLabel(std::size_t index) const {
        const OpenGraph& open = *m_open[index];
        return open.GetName() + (open.sheet.IsModified() ? " *" : "");
    }

    void GraphEditor::Open(Engine& engine, const std::filesystem::path& path) {
        const std::filesystem::path normal = path.lexically_normal();
        for (std::size_t i = 0; i < m_open.size(); ++i) {
            if (m_open[i]->path.lexically_normal() == normal) {
                m_active = static_cast<int>(i);
                m_opened = true;
                return;
            }
        }
        const std::string name = Platform::ToUtf8(path.filename());
        const GraphKind* kind = engine.GetEditorExtensions().FindGraphKind(name);
        if (!kind) {
            return;
        }
        auto open = std::make_unique<OpenGraph>();
        open->path = path;
        open->savedTime = WriteTime(path);
        open->icon = kind->icon;
        open->kindName = kind->name;
        open->extension = kind->extension;
        const auto text = ReadText(path);
        const auto opened = text ? open->sheet.Open(*kind, *text) : std::unexpected(text.error());
        if (!opened) {
            Platform::ShowError(engine.GetWindow(), kind->name, "« " + name + " » : " + opened.error());
            return;
        }
        m_open.push_back(std::move(open));
        m_active = static_cast<int>(m_open.size()) - 1;
        m_opened = true;
    }

    bool GraphEditor::Save(Engine& engine, OpenGraph& open) {
        if (open.path.empty()) {
            const Project* project = engine.GetProject();
            const auto path = Platform::ShowSaveFileDialog(engine.GetWindow(), "Enregistrer", {open.kindName, open.extension},
                                                           project ? project->assetsDirectory : std::filesystem::path{},
                                                           open.GetName() + open.extension);
            if (!path) {
                return false;
            }
            open.path = *path;
        }
        if (auto written = SceneSerializer::WriteFile(open.path, open.sheet.GetText()); !written) {
            Platform::ShowError(engine.GetWindow(), "Enregistrer", written.error());
            return false;
        }
        open.savedTime = WriteTime(open.path);
        open.sheet.MarkSaved();
        return true;
    }

    bool GraphEditor::ConfirmSave(Engine& engine, OpenGraph& open) {
        open.sheet.Commit();
        if (!open.sheet.IsModified()) {
            return true;
        }
        const Platform::Answer answer = Platform::AskYesNoCancel(
            engine.GetWindow(), open.kindName, "Enregistrer les modifications de « " + open.GetName() + " » ?");
        return answer == Platform::Answer::No || (answer == Platform::Answer::Yes && Save(engine, open));
    }

    bool GraphEditor::ConfirmClose(Engine& engine) {
        return std::ranges::all_of(m_open, [&](const std::unique_ptr<OpenGraph>& open) { return ConfirmSave(engine, *open); });
    }

    void GraphEditor::OfferSaveBeforePlay(Engine& engine) {
        for (const std::unique_ptr<OpenGraph>& open : m_open) {
            open->sheet.Commit();
            if (open->sheet.IsModified()
                && Platform::AskYesNo(engine.GetWindow(), open->kindName,
                                      "« " + open->GetName() + " » n'est pas enregistré : le jeu lirait l'ancienne version. L'enregistrer ?")) {
                Save(engine, *open);
            }
        }
    }

    void GraphEditor::CloseTab(Engine& engine, std::size_t index) {
        if (!ConfirmSave(engine, *m_open[index])) {
            return;
        }
        m_open.erase(m_open.begin() + static_cast<std::ptrdiff_t>(index));
        m_shown = nullptr;
        const int closed = static_cast<int>(index);
        if (m_active == closed) {
            // L'onglet voisin prend la place ; plus aucun : retour à la scène.
            m_active = m_open.empty() ? -1 : std::min(closed, static_cast<int>(m_open.size()) - 1);
        } else if (m_active > closed) {
            --m_active;
        }
    }

    void GraphEditor::Undo(bool redo) {
        OpenGraph* open = GetActive();
        if (!open || !open->sheet.IsReady() || open->canvas.IsInteracting()) {
            return;
        }
        const std::vector<std::string> selected = SelectedIds(open->sheet.GetDocument(), open->canvas);
        if (redo ? open->sheet.Redo() : open->sheet.Undo()) {
            SelectIds(open->sheet.GetDocument(), open->canvas, selected);
        }
    }

    void GraphEditor::HandleShortcuts(Engine& engine) {
        OpenGraph* open = GetActive();
        const Input& input = engine.GetWindow().GetInput();
        if (!open || engine.GetUi().WantsKeyboard() || !input.IsControlDown()) {
            return;
        }
        if (input.WasLetterPressed('S')) {
            Save(engine, *open);
        } else if (input.WasLetterPressed('Z')) {
            Undo(input.IsShiftDown());
        } else if (input.WasLetterPressed('Y')) {
            Undo(true);
        }
    }

    void GraphEditor::DrawFileMenuItems(UI::Context& ui, Engine& engine) {
        OpenGraph* open = GetActive();
        if (!open) {
            return;
        }
        if (ui.MenuItem("Enregistrer « " + open->GetName() + " »###enregistrer le graphe", "Ctrl+S")) {
            Save(engine, *open);
        }
        if (ui.MenuItem("Fermer l'onglet")) {
            CloseTab(engine, static_cast<std::size_t>(m_active));
        }
    }

    void GraphEditor::DrawEditMenuItems(UI::Context& ui) {
        OpenGraph* open = GetActive();
        if (!open) {
            return;
        }
        if (ui.MenuItem("Annuler##graphe", "Ctrl+Z", open->sheet.CanUndo())) {
            Undo(false);
        }
        if (ui.MenuItem("Rétablir##graphe", "Ctrl+Y", open->sheet.CanRedo())) {
            Undo(true);
        }
        ui.Separator();
        if (ui.MenuItem("Supprimer##graphe", "Suppr", open->sheet.IsReady() && open->canvas.HasSelection())) {
            if (open->canvas.DeleteSelection(open->sheet.GetDocument())) {
                open->sheet.MarkChanged();
            }
        }
        if (ui.MenuItem("Tout voir", "F")) {
            open->canvas.FrameAll();
        }
    }

    void GraphEditor::DrawToolBarItems(UI::Context& ui, Engine& engine) {
        OpenGraph* open = GetActive();
        if (!open) {
            return;
        }
        if (ui.MenuBarButton("##enregistrer le graphe", false, UI::Icon::Save)) {
            Save(engine, *open);
        }
        ui.SetItemTooltip("Enregistrer (Ctrl+S)");
        ui.ToolBarSeparator();
        ui.BeginDisabled(!open->sheet.CanUndo());
        if (ui.MenuBarButton("##annuler le graphe", false, UI::Icon::Undo)) {
            Undo(false);
        }
        ui.SetItemTooltip("Annuler (Ctrl+Z)");
        ui.EndDisabled();
        ui.BeginDisabled(!open->sheet.CanRedo());
        if (ui.MenuBarButton("##rétablir le graphe", false, UI::Icon::Redo)) {
            Undo(true);
        }
        ui.SetItemTooltip("Rétablir (Ctrl+Y)");
        ui.EndDisabled();
    }

    // Fichier réécrit hors de l'éditeur (Git, éditeur de texte) : relu, s'il n'y a rien à perdre ici.
    void GraphEditor::ReloadIfChanged(OpenGraph& open) {
        const auto now = std::chrono::steady_clock::now();
        if (now - m_lastCheck < CheckInterval || open.path.empty() || !open.sheet.IsReady() || open.canvas.IsInteracting()) {
            return;
        }
        m_lastCheck = now;
        const auto time = WriteTime(open.path);
        if (time == open.savedTime || open.sheet.IsModified()) {
            return;
        }
        open.savedTime = time;
        const GraphKind& kind = open.sheet.GetKind();
        const std::vector<std::string> selected = SelectedIds(open.sheet.GetDocument(), open.canvas);
        const auto text = ReadText(open.path);
        if (const auto opened = text ? open.sheet.Open(kind, *text) : std::unexpected(text.error()); !opened) {
            Log::Warning("« {} » a changé mais ne se relit pas : {}", open.GetName(), opened.error());
            return;
        }
        SelectIds(open.sheet.GetDocument(), open.canvas, selected);
    }

    void GraphEditor::Update(Engine& engine, const UI::Rect& view) {
        OpenGraph* open = GetActive();
        if (!open) {
            m_shown = nullptr;
            return;
        }
        UI::Context& ui = engine.GetUi();
        if (open != m_shown) {
            m_shown = open;
            ui.DockPanelNextTo(open->kindName, "Inspecteur"); // sans effet s'il a déjà sa place
            ui.FocusPanel(open->kindName);
        }
        // Le graphe couvre la vue : la scène n'est pas dessinée et sa caméra ne bouge pas.
        engine.SetCameraInputEnabled(false);
        engine.GetRenderer().SetSceneVisible(false);
        ReloadIfChanged(*open);
        WatchGame(engine, *open);
        // Le panneau d'abord : un champ en saisie est validé pour son nœud avant qu'un clic en choisisse un autre.
        DrawPanel(engine, *open);
        UI::DrawList& list = engine.GetRenderer().GetOverlay();
        if (!open->sheet.IsReady()) {
            list.AddRect(view.min, view.max, ui.GetStyle().windowBackground);
            list.AddText(view.min + Math::Vector2f{16.0f, 16.0f}, open->error, ui.GetStyle().fontSize, ui.GetStyle().text);
            return;
        }
        open->canvas.SetStates(m_states);
        if (open->canvas.Update(open->sheet.GetKind(), open->sheet.GetDocument(), ui, engine.GetWindow().GetInput(), list, view)) {
            open->sheet.MarkChanged();
        }
        if (!ui.IsInteracting() && !open->canvas.IsInteracting()) {
            open->sheet.Commit();
        }
    }

    void GraphEditor::WatchGame(Engine& engine, OpenGraph& open) {
        const Project* project = engine.GetProject();
        const bool playing = engine.GetGameState() != GameState::Stopped && project && !open.path.empty() && open.sheet.IsReady();
        if (!playing || !open.sheet.GetKind().watch
            || !open.sheet.GetKind().watch(engine.GetScene(), engine.GetPlayer(),
                                           Platform::ToGenericUtf8(open.path.lexically_normal().lexically_relative(project->assetsDirectory.lexically_normal())),
                                           open.sheet.GetDocument(), m_states)) {
            m_states.clear();
        }
    }

    void GraphEditor::DrawPanel(Engine& engine, OpenGraph& open) {
        UI::Context& ui = engine.GetUi();
        ui.SetNextPanelIcon(open.icon);
        if (ui.BeginPanel(open.kindName, {980.0f, 80.0f}) && open.sheet.IsReady()) {
            GraphDocument& document = open.sheet.GetDocument();
            const GraphKind& kind = open.sheet.GetKind();
            ui.PushId(Platform::ToUtf8(open.path));
            bool changed = false;
            const auto drawFields = [&](const ComponentInfo& info, void* settings) {
                for (const FieldInfo& field : info.fields) {
                    if (!field.options.hidden) {
                        changed |= DrawFieldWidget(engine, field.label + "###" + field.key, field, field.access(settings));
                    }
                }
            };

            // « Étape » dans les textes : la police de l'interface n'a pas le « œ » de nœud.
            ui.TitleLine(open.GetName(), open.icon, kind.name);
            if (kind.watch && engine.GetGameState() != GameState::Stopped) {
                if (m_states.empty()) {
                    ui.TextDisabled("En jeu : pas en cours pour le joueur.");
                } else {
                    ui.Text(std::format("En jeu : {} en cours, {} sur {} faites", std::ranges::count(m_states, GraphNodeState::Active),
                                        std::ranges::count(m_states, GraphNodeState::Done), m_states.size()));
                }
            }
            drawFields(document.GetSettingsInfo(), document.GetSettings());

            const std::vector<int>& selection = open.canvas.GetSelection();
            const auto typeOf = [&](int node) -> const GraphNodeType& {
                return kind.nodeTypes[static_cast<std::size_t>(document.GetNodeType(node))];
            };
            if (selection.size() == 1 && selection.front() < document.GetNodeCount()) {
                const int node = selection.front();
                const GraphNodeType& type = typeOf(node);
                ui.PushId(document.GetNodeId(node));
                ui.SectionTitle(type.label);
                if (type.settings && !type.settings->fields.empty()) {
                    drawFields(*type.settings, document.GetNodeSettings(node));
                } else {
                    ui.TextDisabled("Rien à régler.");
                }
                ui.PopId();
            } else {
                ui.SectionTitle(selection.empty() ? std::string("Aucune étape sélectionnée") : std::format("{} étapes sélectionnées", selection.size()));
                ui.HelpText("Clic droit dans la vue : ajouter une étape. Tirer une pastille vers une autre étape : les relier ; "
                            "dans le vide : relier à une nouvelle. Suppr : retirer. Molette : zoom. Clic droit glissé : déplacer la vue. F : tout voir.");
            }

            const std::vector<GraphProblem>& problems = open.canvas.GetProblems();
            ui.SectionTitle("À corriger");
            if (problems.empty()) {
                ui.TextDisabled("Rien : prêt à jouer une fois enregistré.");
            }
            int shown = -1;
            for (std::size_t i = 0; i < problems.size(); ++i) {
                const GraphProblem& problem = problems[i];
                ui.PushId(i);
                const bool node = problem.node >= 0 && problem.node < document.GetNodeCount();
                if (ui.Selectable(node ? typeOf(problem.node).label + " : " + problem.text : problem.text, UI::Icon::Error) && node) {
                    shown = problem.node;
                }
                ui.SetItemTooltip(problem.text);
                ui.PopId();
            }
            if (shown >= 0) {
                open.canvas.ShowNode(shown);
            }
            ui.PopId();
            if (changed) {
                open.sheet.MarkChanged();
                open.canvas.Invalidate();
            }
        }
        ui.EndPanel();
    }

    bool GraphEditor::ReplaceReferences(const GraphKind& kind, GraphDocument& document, const std::string& oldReference,
                                        const std::string& newReference) {
        bool changed = false;
        const auto replace = [&](const ComponentInfo* info, void* settings) {
            if (!info) {
                return;
            }
            for (const FieldInfo& field : info->fields) {
                if (field.type != FieldType::String || field.asset == AssetType::None || field.asset == AssetType::Animation) {
                    continue;
                }
                auto& text = *static_cast<std::string*>(field.access(settings));
                if (text == oldReference || text.starts_with(oldReference + "/")) {
                    text = newReference + text.substr(oldReference.size());
                    changed = true;
                }
            }
        };
        replace(&document.GetSettingsInfo(), document.GetSettings());
        for (int node = 0; node < document.GetNodeCount(); ++node) {
            replace(kind.nodeTypes[static_cast<std::size_t>(document.GetNodeType(node))].settings, document.GetNodeSettings(node));
        }
        return changed;
    }

    void GraphEditor::FileMoved(const std::filesystem::path& from, const std::filesystem::path& to, const std::string& oldReference,
                                const std::string& newReference) {
        for (const std::unique_ptr<OpenGraph>& open : m_open) {
            const std::filesystem::path relative = open->path.lexically_normal().lexically_relative(from.lexically_normal());
            if (!open->path.empty() && !relative.empty() && *relative.begin() != "..") {
                open->path = relative == "." ? to : to / relative;
            }
            if (open->sheet.IsReady() && ReplaceReferences(open->sheet.GetKind(), open->sheet.GetDocument(), oldReference, newReference)) {
                open->sheet.Rebase();
                open->canvas.Invalidate();
            }
        }
    }

    void GraphEditor::FileDeleted(const std::filesystem::path& path) {
        for (const std::unique_ptr<OpenGraph>& open : m_open) {
            const std::filesystem::path relative = open->path.lexically_normal().lexically_relative(path.lexically_normal());
            if (!open->path.empty() && !relative.empty() && *relative.begin() != "..") {
                open->path.clear();
                open->sheet.ForgetSaved(); // à enregistrer sous un autre nom
            }
        }
    }

    void GraphEditor::ReleaseGame() {
        for (const std::unique_ptr<OpenGraph>& open : m_open) {
            open->sheet.Release();
        }
    }

    void GraphEditor::RestoreGame(Engine& engine) {
        for (const std::unique_ptr<OpenGraph>& open : m_open) {
            const auto restored = open->sheet.Restore(engine.GetEditorExtensions().FindGraphKind(open->extension));
            open->error = restored ? std::string() : "Le jeu recompilé ne sait plus lire ce fichier : " + restored.error();
            if (!restored) {
                Log::Error("« {} » : {}", open->GetName(), open->error);
            }
            open->canvas.Invalidate();
        }
    }
}
