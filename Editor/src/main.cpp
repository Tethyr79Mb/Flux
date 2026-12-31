#include <Flux/Core/Diagnostics.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Core/Project.hpp>
#include <Flux/Core/Version.hpp>
#include <Flux/Platform/Console.hpp>
#include <Flux/Platform/Dialogs.hpp>
#include <Flux/Platform/Environment.hpp>
#include <Flux/Platform/Filesystem.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Scene.hpp>

#include <Flux/UI/Context.hpp>

#include "Document/GameBuild.hpp"
#include "Document/PlayMode.hpp"
#include "Document/SceneDocument.hpp"
#include "Document/UndoHistory.hpp"
#include "Document/ViewTabs.hpp"
#include "EditorLayout.hpp"
#include "Graph/GraphEditor.hpp"
#include "Interface/InterfaceEditor.hpp"
#include "Mcp/EditorTools.hpp"
#include "Mcp/McpServer.hpp"
#include "Panels/CameraPanel.hpp"
#include "Panels/ConsolePanel.hpp"
#include "Panels/ContentBrowser.hpp"
#include "Panels/MaterialLibrary.hpp"
#include "Panels/MaterialPanel.hpp"
#include "Panels/ModelViewer.hpp"
#include "Panels/VegetationPanel.hpp"
#include "Platform/SplashScreen.hpp"
#include "Panels/PlacePanel.hpp"
#include "Panels/SceneEditor.hpp"
#include "Panels/SceneViewport.hpp"
#include "Panels/SettingsWindow.hpp"
#include "Panels/TextTools.hpp"
#include "Document/EditorSession.hpp"
#include "Panels/ModelThumbnails.hpp"
#include "Panels/ThumbnailAtlas.hpp"
#include "Panels/ViewCapture.hpp"
#include "Panels/WorldWindow.hpp"

#include <charconv>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace {
    // FluxEditor.exe [projet.fluxproject] : sans argument, le projet du dépôt (à défaut, celui copié dans bin/).
    std::filesystem::path ProjectPath(int argc, char** argv) {
        if (argc > 1) {
            return argv[1];
        }
        const std::filesystem::path source(u8"" FLUX_DEFAULT_PROJECT);
        std::error_code error;
        return std::filesystem::exists(source, error) ? source
                                                      : Flux::Platform::GetExecutableDirectory() / "Game.fluxproject";
    }

    // Port du serveur MCP (Claude) : 7777, ou FLUX_MCP_PORT (0 : pas de serveur).
    std::uint16_t McpPort() {
        std::uint16_t port = 7777;
        if (const std::optional<std::string> text = Flux::Platform::ReadEnvironment("FLUX_MCP_PORT")) {
            std::from_chars(text->data(), text->data() + text->size(), port);
        }
        return port;
    }

    // Annule ou refait un pas, puis sélectionne l'entité concernée (ou rien si elle n'existe plus).
    void Undo(Flux::Engine& engine, FluxEditor::UndoHistory& history, FluxEditor::SceneEditor& sceneEditor, bool redo) {
        const Flux::Uuid entity = redo ? history.Redo(engine) : history.Undo(engine);
        Flux::Scene& scene = engine.GetScene();
        sceneEditor.Select(scene, entity ? scene.FindById(entity) : Flux::NullEntity);
    }

    // Menu « Édition » : celui de l'interface ou du graphe affiché, ou de la scène.
    void DrawEditMenu(Flux::Engine& engine, FluxEditor::UndoHistory& history, FluxEditor::SceneEditor& sceneEditor,
                      FluxEditor::InterfaceEditor& interfaceEditor, FluxEditor::GraphEditor& graphEditor) {
        Flux::UI::Context& ui = engine.GetUi();
        if (!ui.BeginMenu("Édition")) {
            return;
        }
        if (interfaceEditor.IsActive()) {
            interfaceEditor.DrawEditMenuItems(ui);
            ui.EndMenu();
            return;
        }
        if (graphEditor.IsActive()) {
            graphEditor.DrawEditMenuItems(ui);
            ui.EndMenu();
            return;
        }
        const bool canUndo = history.IsEnabled() && history.CanUndo();
        const bool canRedo = history.IsEnabled() && history.CanRedo();
        // Libellés à identifiant fixe : l'élément reste le même quand le nom du pas change.
        if (ui.MenuItem((canUndo ? "Annuler : " + history.GetUndoLabel() : std::string("Annuler")) + "##annuler", "Ctrl+Z",
                        canUndo)) {
            Undo(engine, history, sceneEditor, false);
        }
        if (ui.MenuItem((canRedo ? "Rétablir : " + history.GetRedoLabel() : std::string("Rétablir")) + "##retablir",
                        "Ctrl+Y", canRedo)) {
            Undo(engine, history, sceneEditor, true);
        }
        ui.Separator();
        if (ui.MenuItem("Supprimer", "Suppr", sceneEditor.CanDelete())) {
            sceneEditor.RequestDelete();
        }
        ui.EndMenu();
    }

    // Barre d'outils : l'espace de travail (Scène, Interface, Modèle, Mission) puis fichier et annuler / rétablir à gauche (de
    // l'interface affichée, ou de la scène), Jouer et Pause au milieu suivis de Recompiler le jeu et Code, Paramètres à
    // droite.
    void DrawToolBar(Flux::Engine& engine, FluxEditor::SceneDocument& document, FluxEditor::UndoHistory& history,
                     FluxEditor::SceneEditor& sceneEditor, FluxEditor::InterfaceEditor& interfaceEditor,
                     FluxEditor::ModelViewer& modelViewer, FluxEditor::GraphEditor& graphEditor, FluxEditor::ViewTabs& viewTabs,
                     FluxEditor::PlayMode& playMode,
                     FluxEditor::GameBuild& game, FluxEditor::SettingsWindow& settings, FluxEditor::TextTools& textTools) {
        Flux::UI::Context& ui = engine.GetUi();
        if (!ui.BeginToolBar()) {
            return;
        }
        viewTabs.DrawWorkspaces(ui, interfaceEditor, modelViewer, graphEditor, playMode.IsPlaying());
        ui.ToolBarSeparator();
        if (interfaceEditor.IsActive()) {
            interfaceEditor.DrawToolBarItems(ui, engine);
        } else if (graphEditor.IsActive()) {
            graphEditor.DrawToolBarItems(ui, engine);
        } else {
            document.DrawToolBarItems(ui, engine);
            ui.ToolBarSeparator();
            const bool canUndo = history.IsEnabled() && history.CanUndo();
            const bool canRedo = history.IsEnabled() && history.CanRedo();
            ui.BeginDisabled(!canUndo);
            if (ui.MenuBarButton("##annuler", false, Flux::UI::Icon::Undo)) {
                Undo(engine, history, sceneEditor, false);
            }
            ui.SetItemTooltip(canUndo ? "Annuler : " + history.GetUndoLabel() + " (Ctrl+Z)" : std::string("Annuler (Ctrl+Z)"));
            ui.EndDisabled();
            ui.BeginDisabled(!canRedo);
            if (ui.MenuBarButton("##rétablir", false, Flux::UI::Icon::Redo)) {
                Undo(engine, history, sceneEditor, true);
            }
            ui.SetItemTooltip(canRedo ? "Rétablir : " + history.GetRedoLabel() + " (Ctrl+Y)" : std::string("Rétablir (Ctrl+Y)"));
            ui.EndDisabled();
            ui.ToolBarSeparator();
            textTools.DrawToolBarItems(engine, sceneEditor, history, playMode.IsPlaying());
        }
        playMode.DrawToolbar(ui, engine, document.GetPath());
        ui.ToolBarSeparator();
        game.DrawToolBarItems(engine, sceneEditor, playMode.IsPlaying());
        const float right = static_cast<float>(engine.GetWindow().GetSize().x) - ui.GetStyle().panelPadding * 0.5f;
        ui.SetMenuBarCursor(right - ui.GetBarItemHeight());
        if (ui.MenuBarButton("##paramètres", false, Flux::UI::Icon::Settings)) {
            settings.Open();
        }
        ui.SetItemTooltip("Paramètres de l'éditeur");
        ui.EndToolBar();
    }

    // Barre d'état : cadence et temps du GPU. La V-Sync est dite : elle plafonne les images/s, seul le temps du GPU compare.
    std::string StatusPerformance(Flux::Engine& engine) {
        std::string text = std::format("{:.0f} images/s", engine.GetFps());
        if (engine.GetRenderer().IsVSyncEnabled()) {
            text += " (V-Sync)";
        }
        if (const double gpu = engine.GetGpuMilliseconds(); gpu > 0.0) {
            text += std::format("   ·   GPU {:.2f} ms", gpu);
        }
        return text;
    }

    // Droite de la barre d'état : mode, scène ouverte, nombre d'objets, sélection.
    std::string StatusDetails(Flux::Engine& engine, const FluxEditor::SceneDocument& document,
                              const FluxEditor::SceneEditor& sceneEditor, bool playing) {
        Flux::Scene& scene = engine.GetScene();
        const std::filesystem::path& path = document.GetPath();
        std::string details = playing ? "En jeu   ·   " : "";
        details += path.empty() ? std::string("Nouvelle scène") : Flux::Platform::ToUtf8(path.filename());
        details += "   ·   " + std::to_string(scene.GetEntityCount()) + " objets";
        if (const Flux::Entity selected = scene.FindById(sceneEditor.GetSelection()); selected != Flux::NullEntity) {
            details += "   ·   Sélection : " + scene.Get<Flux::NameComponent>(selected).name;
        }
        return details;
    }

    // Claude pilote l'éditeur (MCP) : la caméra ou la scène peuvent bouger seules, autant le voir.
    FluxEditor::ConsolePanel::Badge ClaudeBadge(const FluxEditor::McpServer& mcp) {
        const FluxEditor::McpActivity activity = mcp.GetActivity();
        if (!activity.connected) {
            return {};
        }
        std::string tooltip = activity.lastTool.empty()
                                  ? std::string("Claude est relié à l'éditeur (MCP)")
                                  : std::format("Claude pilote l'éditeur (MCP). Dernière commande : {}, il y a {} s",
                                                activity.lastTool, activity.idle.count());
        return {.label = "Claude connecté", .tooltip = std::move(tooltip), .highlighted = activity.working};
    }

    // Ctrl+Z annule, Ctrl+Y ou Ctrl+Maj+Z rétablit (par la lettre de la touche : Z reste Z en AZERTY).
    void HandleEditShortcuts(Flux::Engine& engine, FluxEditor::UndoHistory& history, FluxEditor::SceneEditor& sceneEditor) {
        const Flux::Input& input = engine.GetWindow().GetInput();
        // Pendant une saisie, Ctrl+Z appartient au champ : la scène ne doit pas changer sous lui.
        if (!history.IsEnabled() || engine.GetUi().WantsKeyboard() || !input.IsControlDown()) {
            return;
        }
        if (input.WasLetterPressed('Z')) {
            Undo(engine, history, sceneEditor, input.IsShiftDown());
        } else if (input.WasLetterPressed('Y')) {
            Undo(engine, history, sceneEditor, true);
        }
    }
}

int main(int argc, char** argv) {
    Flux::Platform::UseUtf8Console();
    Flux::StartDiagnostics({.program = "FluxEditor", .version = std::string(Flux::GetFullVersion()), .showMessage = true, .directory = {}});
    // Logo pendant le démarrage (Vulkan, module du jeu, première scène), fermé avant la première image.
    FluxEditor::SplashScreen splash;
    splash.Show(Flux::Platform::GetExecutableDirectory() / "assets" / "logo" / "FluxEngine.png");

    // Déclarés avant le moteur, donc détruits après lui : les fonctions qui les référencent ne leur survivent pas.
    FluxEditor::SceneDocument document;
    FluxEditor::SceneEditor sceneEditor;
    FluxEditor::SceneViewport viewport;
    FluxEditor::ContentBrowser contentBrowser;
    FluxEditor::PlayMode playMode;
    FluxEditor::EditorLayout layout;
    FluxEditor::SettingsWindow settings;
    FluxEditor::TextTools textTools;
    FluxEditor::WorldWindow world; // bouton « Monde » de la barre de menus
    FluxEditor::UndoHistory history;
    FluxEditor::PlacePanel placePanel;
    FluxEditor::InterfaceEditor interfaceEditor;
    FluxEditor::VegetationPanel vegetationPanel;
    FluxEditor::MaterialPanel materialPanel;
    FluxEditor::MaterialLibrary materialLibrary;
    FluxEditor::ModelViewer modelViewer;
    FluxEditor::GraphEditor graphEditor; // missions et autres graphes du jeu
    FluxEditor::ThumbnailAtlas thumbnails; // aperçus de Contenu et de la bibliothèque de matériaux
    FluxEditor::ModelThumbnails modelThumbnails; // les modèles de ces aperçus, dessinés hors écran
    FluxEditor::ViewTabs viewTabs;
    FluxEditor::ConsolePanel console;
    FluxEditor::ViewCapture capture; // F12
    // Pas de panneau « Moteur » (images/s, GPU...) : l'éditeur a son panneau Caméra et Fichier > Paramètres.
    Flux::Engine engine({.title = "Flux Editor", .windowSize = {1600, 900}, .maximized = true, .showDebugOverlay = false,
                          .drawScreenUi = false, .loadingScreen = false, // la vue dessine l'interface de la scène
                          .uiFont = "Inter.ttf"}); // dessinée pour les écrans, plus lisible qu'Arimo en petit
    engine.SetGameState(Flux::GameState::Stopped); // on édite : le jeu ne tourne qu'avec « Jouer »
    FluxEditor::GameBuild game(graphEditor); // après le moteur, donc détruit avant lui : le jeu se retire du moteur en partant
    settings.Load(engine); // thème de l'interface choisi la dernière fois
    contentBrowser.SetInterfaceEditor(&interfaceEditor);
    contentBrowser.SetVegetationPanel(&vegetationPanel);
    contentBrowser.SetMaterialPanel(&materialPanel);
    contentBrowser.SetModelViewer(&modelViewer);
    contentBrowser.SetGraphEditor(&graphEditor);
    contentBrowser.SetThumbnails(&thumbnails);
    materialLibrary.SetThumbnails(&thumbnails);
    modelViewer.SetMaterialPanel(&materialPanel);
    sceneEditor.SetMaterialPanel(&materialPanel);
    materialLibrary.SetMaterialPanel(&materialPanel);
    modelViewer.SetMaterialLibrary(&materialLibrary);
    sceneEditor.SetMaterialLibrary(&materialLibrary);
    // Claude (Claude Code sur ce PC) branché sur l'éditeur : mesures, objets de la scène, caméra, captures.
    FluxEditor::EditorToolContext toolContext{.engine = engine, .sceneEditor = sceneEditor, .history = history,
                                              .prefabs = &contentBrowser.GetPrefabs(), .document = &document,
                                              .playMode = &playMode};
    FluxEditor::McpServer mcp;
    FluxEditor::RegisterEditorTools(mcp, toolContext);
    FluxEditor::RegisterInterfaceTools(mcp, toolContext, interfaceEditor);
    FluxEditor::RegisterModelTools(mcp, toolContext, modelViewer);
    mcp.Start(McpPort());
    bool wasPlaying = false;
    engine.SetEditorUpdate([&](Flux::Engine& e, double deltaSeconds) {
        game.Update(e, playMode.IsPlaying()); // module recompilé : rechargé avant que quoi que ce soit décrive la scène
        // Barre de menus d'abord : « Ouvrir » ou « Arrêter » remplacent la scène avant que les panneaux la décrivent.
        playMode.HandleShortcuts(e, document.GetPath());
        layout.HandleShortcuts(e, playMode.IsPlaying());
        capture.HandleShortcuts(e);
        // Vue seule (F11) : la vue 3D sur tout l'écran, sans rien de l'éditeur autour ni dedans.
        const bool viewOnly = layout.IsViewOnly();
        if (playMode.IsPlaying() || viewOnly) {
            interfaceEditor.ShowScene(); // le jeu se joue dans la vue de la scène, et la vue seule la montre
            modelViewer.ShowScene();
            graphEditor.ShowScene();
        }
        if (playMode.IsPlaying() && !wasPlaying) {
            graphEditor.OfferSaveBeforePlay(e);
        }
        wasPlaying = playMode.IsPlaying();
        document.SetLocked(playMode.IsPlaying());
        // Raccourcis des panneaux Végétation et Matériau (Ctrl+Z quand la souris est dessus ; Ctrl+S pour les deux),
        // puis de l'interface affichée, sinon ceux de la scène.
        const bool vegetationKey = vegetationPanel.HandleShortcuts(e);
        const bool materialKey = materialPanel.HandleShortcuts(e);
        const bool vegetationShortcut = vegetationKey || materialKey;
        if (interfaceEditor.IsActive()) {
            if (!vegetationShortcut) {
                interfaceEditor.HandleShortcuts(e);
            }
        } else if (graphEditor.IsActive()) {
            if (!vegetationShortcut) {
                graphEditor.HandleShortcuts(e);
            }
        } else {
            document.HandleShortcuts(e);
            if (!vegetationShortcut) {
                HandleEditShortcuts(e, history, sceneEditor);
            }
        }
        Flux::UI::Context& ui = e.GetUi();
        if (!viewOnly && ui.BeginMainMenuBar()) {
            if (ui.BeginMenu("Fichier")) {
                if (interfaceEditor.IsActive()) {
                    interfaceEditor.DrawFileMenuItems(ui, e);
                    ui.Separator();
                } else if (graphEditor.IsActive()) {
                    graphEditor.DrawFileMenuItems(ui, e);
                    ui.Separator();
                }
                document.DrawSceneMenuItems(ui, e);
                ui.Separator();
                if (ui.MenuItem("Paramètres...")) {
                    settings.Open();
                }
                ui.Separator();
                document.DrawQuitMenuItem(ui, e);
                ui.EndMenu();
            }
            DrawEditMenu(e, history, sceneEditor, interfaceEditor, graphEditor);
            layout.DrawWindowMenu(e, materialLibrary);
            if (ui.MenuBarButton("Monde", world.IsOpen(), Flux::UI::Icon::Planet)) {
                world.Toggle();
            }
            ui.SetItemTooltip("Gravité, air et chute max de la scène");
            ui.EndMainMenuBar();
        }
        if (!viewOnly) {
            DrawToolBar(e, document, history, sceneEditor, interfaceEditor, modelViewer, graphEditor, viewTabs, playMode, game, settings,
                        textTools);
            console.DrawStatusBar(e, StatusPerformance(e), StatusDetails(e, document, sceneEditor, playMode.IsPlaying()),
                                  ClaudeBadge(mcp));
        }
        document.SetLocked(playMode.IsPlaying());
        if (document.TakeReplaced()) {
            history.Clear(); // l'historique parlait de l'ancienne scène
        }
        // Pendant le jeu, les modifications disparaissent à l'arrêt : ni historique, ni fichier concernés.
        if (playMode.IsPlaying() && history.IsEnabled()) {
            history.Commit(e); // la scène du jeu est encore identique à la scène éditée
        }
        history.SetEnabled(!playMode.IsPlaying());
        // Outils appelés par Claude : avant les panneaux, qui montrent leurs modifications dès cette image.
        toolContext.playing = playMode.IsPlaying();
        toolContext.dropToGround = viewport.IsDroppingToGround();
        mcp.Update();
        history.BeginFrame(e, sceneEditor.GetSelection());

        if (viewOnly) {
            // Ni panneaux ni onglets : ceux qui ne sont pas décrits à cette frame ne s'affichent pas, et la
            // disposition les retrouve au retour. La console relit le journal à son retour.
            const Flux::UI::Rect view = layout.Update(e);
            toolContext.view = view;
            viewport.Update(e, sceneEditor, view, true);
            interfaceEditor.Update(e, view); // vue de la scène affichée (ShowScene) : elle n'y dessine rien
            modelViewer.Update(e, view);
            capture.Update(e, view);
        } else {
            // Onglets au-dessus de la vue : la scène, une interface ou un modèle ouverts (qui remplacent alors la scène).
            const Flux::UI::Rect view = viewTabs.Draw(e, layout.Update(e), document, interfaceEditor, modelViewer, graphEditor);
            toolContext.view = view;
            const bool sceneShown = !interfaceEditor.IsActive() && !modelViewer.IsActive() && !graphEditor.IsActive();
            if (sceneShown) {
                placePanel.Update(e, sceneEditor, history, view, contentBrowser.GetPrefabs(), viewport.IsDroppingToGround()); // « Placer » pose dans la vue 3D
            }
            sceneEditor.Update(e, history, document);
            if (sceneShown) {
                viewport.Update(e, sceneEditor, view, capture.IsCapturingFrame()); // après l'inspecteur : le gizmo suit ses modifications
            }
            interfaceEditor.Update(e, view);
            modelViewer.Update(e, view); // après l'éditeur d'interface : il reprend la vue s'il affiche un modèle
            graphEditor.Update(e, view);
            vegetationPanel.Update(e);
            materialPanel.Update(e);
            materialLibrary.Update(e);
            contentBrowser.Update(e, document, deltaSeconds);
            FluxEditor::DrawCameraPanel(e);
            console.Update(e);
            settings.Draw(e);
            world.Draw(e, sceneEditor, history, playMode.IsPlaying());
            capture.Update(e, view);
        }

        if (sceneEditor.TakeModified()) {
            history.NoteModified();
        }
        if (viewport.TakeModified()) {
            history.NoteModified("Déplacer");
        }
        thumbnails.Update(e.GetRenderer()); // après les panneaux : les vignettes qu'ils ont demandées partent au calcul
        modelThumbnails.Update(e, thumbnails); // après la planche : elle vient de lui passer les modèles à dessiner
        history.EndFrame(e, ui.IsInteracting() || viewport.IsDragging());
        if (history.TakeChanged()) {
            document.MarkModified();
        }
        document.UpdateTitle(e);
    });
    // Bouton « Quitter le jeu » d'une interface : dans l'éditeur, on revient à la scène éditée.
    engine.SetGameQuitHandler([&](Flux::Engine& e) { playMode.Stop(e); });
    engine.SetCloseRequestHandler([&](Flux::Engine& e) {
        playMode.Stop(e); // la question porte sur la scène éditée, pas sur sa copie en jeu
        return document.ConfirmClose(e) && interfaceEditor.ConfirmClose(e) && vegetationPanel.ConfirmClose(e) && materialPanel.ConfirmClose(e)
               && graphEditor.ConfirmClose(e);
    });

    // Sans projet, l'éditeur démarre quand même, sur une scène vide : on peut toujours ouvrir un fichier.
    auto project = Flux::ProjectFile::Load(ProjectPath(argc, argv));
    if (project) {
        engine.SetProject(*project);
    } else {
        splash.Close(); // toujours au-dessus : il cacherait le message
        Flux::Platform::ShowError(engine.GetWindow(), "Projet", project.error());
    }

    // Composants du jeu d'abord : la scène de démarrage peut les utiliser.
    if (auto loaded = game.Load(engine, Flux::Platform::GetExecutableDirectory() / FLUX_GAME_MODULE_FILE); !loaded) {
        std::fprintf(stderr, "Module de jeu : %s\n", loaded.error().c_str());
        return 1;
    }
    // Scène de démarrage absente ou refusée : l'éditeur démarre sur une scène vide, le projet reste ouvert. Écran de
    // démarrage fermé avant : toujours au-dessus, il cacherait le message d'erreur et l'éditeur paraîtrait bloqué.
    splash.Close();
    // Onglets, scène affichée et présentation de Contenu de la dernière fois (pour ce projet).
    const FluxEditor::EditorSession session = project ? FluxEditor::EditorSession::Load(project->file) : FluxEditor::EditorSession{};
    contentBrowser.SetViewState({session.contentFolder, session.contentList, session.contentTileWidth});
    // Scène affichée en quittant ; illisible (message déjà montré) : repli sur celle de démarrage.
    const bool restored = project && !session.activeScene.empty() && document.Load(engine, session.activeScene);
    if (project && !restored) {
        if (std::filesystem::exists(project->GetStartupScenePath())) {
            document.Load(engine, project->GetStartupScenePath());
        } else {
            Flux::Log::Warning("scène de démarrage introuvable : {}, scène vide ouverte",
                               Flux::Platform::ToUtf8(project->GetStartupScenePath()));
        }
    }
    document.RestoreOpenScenes(session.scenes);

    const int exitCode = engine.Run();
    layout.Save(engine);
    if (project) {
        const FluxEditor::ContentBrowser::ViewState content = contentBrowser.GetViewState();
        FluxEditor::EditorSession{.scenes = document.GetOpenScenes(),
                                  .activeScene = document.GetPath(),
                                  .contentFolder = content.folder,
                                  .contentList = content.list,
                                  .contentTileWidth = content.tileWidth}
            .Save(project->file);
    }
    return exitCode;
}
