#include "Hud.hpp"

#include "GameSim.hpp"
#include "GlassStyle.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionNodes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/HudText.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>

// Fenêtre des missions : à gauche celles du joueur, à droite le détail de celle qu'il choisit (ordre de mission, donneur,
// récompense, étapes faites, en cours et à venir), avec « Suivre » et « Abandonner ».
namespace Game {
    namespace {
        using namespace Flux;
        using Status = MissionStepState::Status;

        constexpr float Width = 920.0f;
        constexpr float Height = 550.0f;
        constexpr float ListWidth = 270.0f;
        constexpr const char* LogSystem = "Missions : fenêtre";
        constexpr const char* KeySystem = "Missions : touche";
        constexpr const char* RemoteKeySystem = "Missions : touche, monde répliqué";

        struct MissionLog
        {
            bool open = false;
            GlassStyle glass;
            std::uint32_t selected = 0; // ActiveMission::id montrée à droite ; finie : la suivie la remplace
        };

        std::string NameOf(const Scene& scene, Entity entity) {
            const auto* name = scene.IsValid(entity) ? scene.TryGet<NameComponent>(entity) : nullptr;
            return name ? name->name : std::string("inconnu");
        }

        void DrawSteps(Engine& engine, const ActiveMission& mission) {
            UI::Context& ui = engine.GetUi();
            const MissionGraph& graph = *mission.graph;
            const Math::WorldPosition eye = engine.GetCamera().position;
            for (const int index : graph.GetOrder()) {
                const MissionNode& node = *graph.steps[static_cast<std::size_t>(index)].node;
                const MissionStepState& state = mission.steps[static_cast<std::size_t>(index)];
                // Une étape sans résumé (payer, attendre...) ne regarde pas le joueur.
                const std::string summary = node.Summarize(graph);
                if (state.status == Status::Active) {
                    // L'étape en cours ressort sur sa carte, les autres restent de simples lignes.
                    const auto objective = node.Describe(engine.GetScene(), mission, state, eye);
                    if (!objective && summary.empty()) {
                        continue;
                    }
                    ui.PushId(static_cast<std::uint64_t>(index));
                    ui.BeginCard("étape");
                    if (objective) {
                        ui.Text("En cours - " + objective->text
                                + (objective->marker ? ", à " + FormatDistance(objective->distance) : std::string{}));
                    }
                    if (!summary.empty()) {
                        ui.TextDisabled(summary);
                    }
                    ui.EndCard();
                    ui.PopId();
                } else if (!summary.empty() && state.status != Status::Stopped) {
                    ui.TextDisabled((state.status == Status::Done ? "Fait - " : "À venir - ") + summary);
                }
            }
        }

        void DrawDetails(Engine& engine, MissionState& missions, const ActiveMission& mission) {
            UI::Context& ui = engine.GetUi();
            const Scene& scene = engine.GetScene();
            ui.Heading(mission.graph->title);
            ui.HelpText(mission.graph->briefing);
            const Entity station = scene.IsValid(mission.giver) ? Missions::GetStation(scene, mission.giver) : Entity{NullEntity};
            const std::string giver = NameOf(scene, mission.giver);
            const std::string place = NameOf(scene, station);
            const std::optional<std::int32_t> amount = Missions::GetReward(*mission.graph);
            const std::string reward = amount ? Wallet::Format(*amount) : std::string("selon le résultat");
            const std::string paid = Wallet::Format(mission.paid);
            std::array<UI::Context::StatTile, 4> tiles;
            std::size_t count = 0;
            tiles[count++] = {"Donneur", giver};
            if (station != mission.giver) {
                tiles[count++] = {"Lieu", place};
            }
            tiles[count++] = {"Récompense", reward, GlassStyle::Money()};
            if (mission.paid > 0) {
                tiles[count++] = {"Déjà versé", paid, GlassStyle::Money()};
            }
            ui.StatTiles(std::span(tiles).first(count));
            ui.SectionTitle("Étapes");
            DrawSteps(engine, mission);
            ui.Separator();
            const bool tracked = missions.tracked == mission.id;
            ui.BeginDisabled(tracked);
            if (ui.AccentButton(tracked ? "Mission suivie" : "Suivre")) {
                missions.request = {MissionRequest::Kind::Track, mission.id}; // fait au pas suivant, ici ou sur le serveur
            }
            ui.EndDisabled();
            ui.SameLine();
            if (ui.Button("Abandonner")) {
                missions.request = {MissionRequest::Kind::Abandon, mission.id};
            }
        }

        void Draw(Engine& engine, MissionLog& log) {
            const UI::Style& glass = log.glass.Get(engine); // même fenêtre fermée : la police se charge d'avance
            PlayerStateComponent* state = log.open ? FindPlayerState(engine.GetScene(), engine.GetPlayer()) : nullptr;
            if (!state) {
                return;
            }
            MissionState& missions = state->missions;
            const HudView view = engine.GetHudView();
            // Petite vue (jouer dans l'éditeur) : la fenêtre y tient quand même.
            const Math::Vector2f size{std::min(Width, view.GetSize().x), std::min(Height, view.GetSize().y)};
            const Math::Vector2f corner = view.GetCenter() - size * 0.5f;
            UI::Context& ui = engine.GetUi();
            ui.PushStyle(glass);
            if (ui.BeginPanel("Missions###journal", corner, size.x, size.y, &log.open)) {
                if (missions.active.empty()) {
                    ui.Text("Aucune mission en cours.");
                    ui.TextDisabled("Parlez à un donneur de missions (F près de lui).");
                } else {
                    if (!missions.Find(log.selected)) {
                        log.selected = missions.tracked;
                    }
                    ui.BeginChild("liste", ListWidth, 0.0f);
                    for (const ActiveMission& mission : missions.active) {
                        // L'œil marque la mission suivie, celle dont l'écran montre les objectifs.
                        const UI::Icon icon = mission.id == missions.tracked ? UI::Icon::Eye : UI::Icon::None;
                        if (ui.Selectable(std::format("{}###{}", mission.graph->title, mission.id), icon, mission.id == log.selected)) {
                            log.selected = mission.id;
                        }
                    }
                    ui.EndChild();
                    ui.SameLine();
                    ui.BeginChild("détail", 0.0f, 0.0f, false);
                    if (const ActiveMission* mission = missions.Find(log.selected)) {
                        DrawDetails(engine, missions, *mission);
                    }
                    ui.EndChild();
                }
            }
            ui.EndPanel();
            ui.PopStyle();
        }
    }

    void RegisterMissionLog(Engine& engine, InputActionId toggle) {
        auto log = std::make_shared<MissionLog>();
        engine.AddGameSystem(Engine::GameStage::Hud, LogSystem, [log](Engine& e, double) { Draw(e, *log); });
        // Un pas joué ici passe par Interaction, un pas chez le client d'un serveur par Replication : jamais les deux.
        const auto listen = [log, toggle](Engine& e, double) {
            if (e.GetPlayerCommand(e.GetPlayer()).WasPressed(toggle)) {
                log->open = !log->open;
            }
        };
        engine.AddGameSystem(Engine::GameStage::Interaction, KeySystem, listen);
        engine.AddGameSystem(Engine::GameStage::Replication, RemoteKeySystem, listen);
    }

    void UnregisterMissionLog(Engine& engine) {
        for (const char* system : {LogSystem, KeySystem, RemoteKeySystem}) {
            engine.RemoveGameSystem(system);
        }
    }
}
