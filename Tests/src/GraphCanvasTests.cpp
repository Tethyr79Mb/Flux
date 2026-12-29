// Éditeur de graphes (Editor/src/Graph), sur une mission : ajouter, relier, déplacer, supprimer et annuler avec une souris
// et un clavier simulés.
#include "Check.hpp"

#include "Graph/GraphCanvas.hpp"
#include "Graph/GraphSheet.hpp"
#include "GameSim.hpp"
#include "Missions/MissionEditor.hpp"
#include "Missions/MissionGiver.hpp"

#include "Flux/Core/EditorExtensions.hpp"
#include "Flux/Core/Simulation.hpp"
#include "Flux/Graphics/Font.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Platform/Input.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/UI/Context.hpp"
#include "Flux/UI/DrawList.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Flux;
using Math::Vector2f;

namespace {
    // Un graphe ouvert plein écran.
    class Harness {
        public:
        Harness(const UI::Font& font, const GraphKind& kind) : m_kind(kind), m_ui(font), m_view(font), m_panels(font) {
            const auto opened = sheet.Open(kind, kind.create()->Write());
            if (opened) {
                Frame();
            }
        }

        void Frame() {
            m_view.Clear();
            m_ui.BeginFrame(input, {1280.0f, 720.0f}, 1.0 / 60.0);
            if (canvas.Update(m_kind, sheet.GetDocument(), m_ui, input, m_view, {{0.0f, 0.0f}, {1280.0f, 720.0f}})) {
                sheet.MarkChanged();
            }
            if (!canvas.IsInteracting()) {
                sheet.Commit();
            }
            m_panels.Clear();
            m_ui.EndFrame(m_panels);
            input.BeginFrame();
        }
        void Move(Vector2f mouse) {
            input.SetMousePosition(mouse);
            Frame();
        }
        void Press(MouseButton button, bool down) {
            input.SetMouseButton(button, down);
            Frame();
        }
        void Click(Vector2f mouse, MouseButton button = MouseButton::Left) {
            Move(mouse);
            Press(button, true);
            Press(button, false);
        }
        void Drag(Vector2f from, Vector2f to) {
            Move(from);
            Press(MouseButton::Left, true);
            Move((from + to) * 0.5f);
            Move(to);
            Press(MouseButton::Left, false);
        }
        void Delete() {
            input.SetKey(static_cast<std::uint16_t>(Key::Delete), true);
            Frame();
            input.SetKey(static_cast<std::uint16_t>(Key::Delete), false);
            Frame();
        }
        bool Undo(bool redo = false) {
            const bool done = redo ? sheet.Redo() : sheet.Undo();
            canvas.Reset();
            Frame();
            return done;
        }

        int Find(std::string_view id) {
            for (int node = 0; node < sheet.GetDocument().GetNodeCount(); ++node) {
                if (sheet.GetDocument().GetNodeId(node) == id) {
                    return node;
                }
            }
            return -1;
        }
        bool Linked(std::string_view from, std::string_view to) {
            return std::ranges::contains(sheet.GetDocument().GetLinks(Find(from), 0), Find(to));
        }
        // Clique de haut en bas dans le menu ouvert, jusqu'à son premier élément (un titre de famille ne fait rien).
        void ChooseInMenu(Vector2f position, std::string_view id) {
            const int before = sheet.GetDocument().GetNodeCount();
            for (float y = 12.0f; y < 400.0f && sheet.GetDocument().GetNodeCount() == before; y += 12.0f) {
                Click(position + Vector2f{30.0f, y});
            }
            if (Find(id) < 0) {
                std::printf("menu : « %.*s » pas ajouté\n", static_cast<int>(id.size()), id.data());
            }
        }

        Input input;
        FluxEditor::GraphSheet sheet;
        FluxEditor::GraphCanvas canvas;

        private:
        const GraphKind& m_kind;
        UI::Context m_ui;
        UI::DrawList m_view;
        UI::DrawList m_panels;
    };

    bool Editing(const UI::Font& font, const GraphKind& kind) {
        Harness editor(font, kind);
        FluxEditor::GraphSheet& sheet = editor.sheet;
        FluxEditor::GraphCanvas& canvas = editor.canvas;
        CHECK(sheet.IsReady() && !sheet.IsModified() && !sheet.CanUndo());
        CHECK(editor.Linked("start", "success") && canvas.GetProblems().empty()); // une mission neuve se joue déjà

        // Le lien, cliqué en son milieu puis supprimé : la fin n'est plus atteinte, c'est dit sur elle.
        editor.Click((canvas.GetOutputPoint(0, 0) + canvas.GetInputPoint(1)) * 0.5f);
        editor.Delete();
        CHECK(!editor.Linked("start", "success") && sheet.IsModified());
        CHECK(std::ranges::contains(canvas.GetProblems(), editor.Find("success"), &GraphProblem::node));
        CHECK(editor.Undo() && editor.Linked("start", "success") && !sheet.IsModified() && canvas.GetProblems().empty());
        CHECK(editor.Undo(true) && !editor.Linked("start", "success"));

        // Lien lâché dans le vide : le menu ajoute le premier objectif et le relie.
        // En haut de la vue : le menu tient dessous, à la place demandée.
        const Vector2f empty = canvas.GetOutputPoint(0, 0) + Vector2f{120.0f, -330.0f};
        editor.Drag(canvas.GetOutputPoint(0, 0), empty);
        editor.ChooseInMenu(empty, "destroy");
        const int destroy = editor.Find("destroy");
        CHECK(destroy >= 0 && editor.Linked("start", "destroy") && canvas.GetSelection() == std::vector{destroy});
        CHECK(std::ranges::contains(canvas.GetProblems(), destroy, &GraphProblem::node)); // aucun groupe n'apparaît

        // Pastille à pastille, puis à l'envers sur le départ : refusé, rien ne change.
        editor.Drag(canvas.GetOutputPoint(destroy, 0), canvas.GetInputPoint(editor.Find("success")));
        CHECK(editor.Linked("destroy", "success"));
        const std::string linked = sheet.GetText();
        editor.Drag(canvas.GetOutputPoint(destroy, 0), canvas.GetNodeRect(editor.Find("start")).min + Vector2f{40.0f, 8.0f});
        CHECK(sheet.GetText() == linked);

        // Nœud glissé : aligné sur la grille, un seul pas d'annulation.
        const Vector2f before = sheet.GetDocument().GetNodePosition(destroy);
        const Vector2f held = canvas.GetNodeRect(destroy).min + Vector2f{60.0f, 10.0f};
        editor.Drag(held, held + Vector2f{83.0f, 47.0f});
        const Vector2f after = sheet.GetDocument().GetNodePosition(destroy);
        CHECK(after.x != before.x && std::remainder(after.x, 10.0f) == 0.0f && std::remainder(after.y, 10.0f) == 0.0f);
        CHECK(editor.Undo() && sheet.GetDocument().GetNodePosition(destroy).x == before.x && sheet.GetText() == linked);

        // Cadre autour de tout, puis Suppr : il ne reste rien, et la mission le dit ; annulé d'un coup.
        editor.Drag({5.0f, 5.0f}, {1270.0f, 700.0f});
        CHECK(canvas.GetSelection().size() == 3);
        editor.Delete();
        CHECK(sheet.GetDocument().GetNodeCount() == 0 && !canvas.GetProblems().empty());
        CHECK(editor.Undo() && sheet.GetText() == linked);

        // Enregistré, puis le jeu rechargé : même graphe, plus rien à enregistrer.
        sheet.MarkSaved();
        CHECK(!sheet.IsModified());
        sheet.Release();
        CHECK(!sheet.IsReady() && !sheet.CanUndo() && sheet.Restore(&kind).has_value());
        canvas.Reset();
        editor.Frame();
        CHECK(sheet.GetDocument().Write() == linked && !sheet.IsModified() && sheet.CanUndo());
        return true;
    }

    // Pendant Jouer : l'état des étapes de la mission du joueur, retrouvées par leur nom.
    bool Watching(const GraphKind& kind) {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> game = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity giver = scene.CreateEntity("Donneur");
        scene.Add<Game::MissionGiverComponent>(giver).mission = "Missions/Essai.fluxmission";
        const Entity player = scene.CreateEntity("Joueur");
        const auto document = kind.create();
        auto graph = Game::MissionFile::Parse(document->Write());
        CHECK(graph.has_value());
        std::vector<GraphNodeState> states;
        const auto watch = [&](std::string_view asset) { return kind.watch(scene, player, asset, *document, states); };
        CHECK(!watch("Missions/Essai.fluxmission")); // pas encore acceptée

        Game::ActiveMission mission;
        mission.id = 1;
        mission.giver = giver;
        mission.graph = std::make_shared<const Game::MissionGraph>(std::move(*graph));
        mission.steps.resize(2);
        mission.steps[static_cast<std::size_t>(mission.graph->FindStep("start"))].status = Game::MissionStepState::Status::Done;
        mission.steps[static_cast<std::size_t>(mission.graph->FindStep("success"))].status = Game::MissionStepState::Status::Active;
        Game::GetPlayerState(scene, player).missions.active.push_back(std::move(mission));
        document->AddNode(document->GetNodeType(1), {}); // ajoutée depuis : inconnue de la partie en cours
        const bool watched = watch("Missions/Essai.fluxmission");
        const bool other = watch("Missions/Autre.fluxmission");
        Game::UnregisterSimulation(simulation);
        const std::vector expected{GraphNodeState::Done, GraphNodeState::Active, GraphNodeState::Idle};
        CHECK(watched && !other && states == expected);
        return true;
    }

    // Une boucle et un deuxième départ : refusés par la mission, quelle que soit la vue.
    bool Links(const GraphKind& kind) {
        const auto document = kind.create();
        const auto type = [&](std::string_view label) {
            return static_cast<int>(std::ranges::find(kind.nodeTypes, label, &GraphNodeType::label) - kind.nodeTypes.begin());
        };
        const int first = document->AddNode(type("Afficher un message"), {});
        const int second = document->AddNode(type("Afficher un message"), {});
        CHECK(document->GetNodeId(first) == "message" && document->GetNodeId(second) == "message2");
        CHECK(document->Link(first, 0, second).has_value() && !document->Link(second, 0, first) && !document->Link(first, 0, first));
        CHECK(!document->Link(second, 0, 0)); // vers le départ
        document->RemoveNode(first);
        CHECK(document->GetNodeId(first) == "message2" && document->GetLinks(0, 0).size() == 1);
        return true;
    }
}

bool RunGraphCanvasTests() {
    const auto font = UI::Font::Load(Platform::GetExecutableDirectory() / "assets" / "fonts" / "Arimo.ttf");
    CHECK(font.has_value());
    EditorExtensions extensions;
    Game::RegisterMissionEditor(extensions);
    const GraphKind* kind = extensions.FindGraphKind("Patrouille.fluxmission");
    CHECK(kind != nullptr && !extensions.FindGraphKind("Partie.scene.json"));
    return Links(*kind) && Watching(*kind) && Editing(**font, *kind);
}
