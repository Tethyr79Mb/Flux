#include "Hud.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionNodes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/HudText.hpp>

#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>

// Fenêtre des missions : à gauche celles du joueur, à droite le détail de celle qu'il choisit (ordre de mission, donneur,
// récompense, étapes faites, en cours et à venir), avec « Suivre » et « Abandonner ».
namespace Game {
    namespace {
        using namespace Flux;
        using Status = MissionStepState::Status;

        constexpr float Width = 760.0f;
        constexpr float Height = 440.0f;
        constexpr float ListWidth = 230.0f;
        constexpr const char* LogSystem = "Missions : fenêtre";
        constexpr const char* KeySystem = "Missions : touche";
        constexpr const char* RemoteKeySystem = "Missions : touche, monde répliqué";

        struct MissionLog
        {
            bool open = false;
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
                if (state.status == Status::Active) {
                    if (const auto objective = node.Describe(engine.GetScene(), mission, state, eye)) {
                        ui.Text("En cours - " + objective->text
                                + (objective->marker ? ", à " + FormatDistance(objective->distance) : std::string{}));
                    }
                }
                // Une étape sans résumé (payer, attendre...) ne regarde pas le joueur.
                const std::string summary = node.Summarize(graph);
                if (summary.empty()) {
                    continue;
                }
                switch (state.status) {
                    case Status::Active: ui.TextDisabled("      " + summary); break;
                    case Status::Done: ui.TextDisabled("Fait - " + summary); break;
                    case Status::Idle: ui.TextDisabled("À venir - " + summary); break;
                    case Status::Stopped: break;
                }
            }
        }

        void DrawDetails(Engine& engine, MissionState& missions, const ActiveMission& mission) {
            UI::Context& ui = engine.GetUi();
            const Scene& scene = engine.GetScene();
            ui.Heading(mission.graph->title);
            ui.HelpText(mission.graph->briefing);
            ui.Separator();
            const Entity station = scene.IsValid(mission.giver) ? Missions::GetStation(scene, mission.giver) : Entity{NullEntity};
            ui.LabelText("Donneur", NameOf(scene, mission.giver));
            if (station != mission.giver) {
                ui.LabelText("Lieu", NameOf(scene, station));
            }
            const std::optional<std::int32_t> reward = Missions::GetReward(*mission.graph);
            ui.LabelText("Récompense", reward ? Wallet::Format(*reward) : std::string("selon le résultat"));
            if (mission.paid > 0) {
                ui.LabelText("Déjà versé", Wallet::Format(mission.paid));
            }
            ui.SectionTitle("Étapes");
            DrawSteps(engine, mission);
            ui.Separator();
            const bool tracked = missions.tracked == mission.id;
            ui.BeginDisabled(tracked);
            if (ui.Button(tracked ? "Mission suivie" : "Suivre")) {
                missions.request = {MissionRequest::Kind::Track, mission.id}; // fait au pas suivant, ici ou sur le serveur
            }
            ui.EndDisabled();
            ui.SameLine();
            if (ui.Button("Abandonner")) {
                missions.request = {MissionRequest::Kind::Abandon, mission.id};
            }
        }

        void Draw(Engine& engine, MissionLog& log) {
            PlayerStateComponent* state = log.open ? FindPlayerState(engine.GetScene(), engine.GetPlayer()) : nullptr;
            if (!state) {
                return;
            }
            MissionState& missions = state->missions;
            const HudView view = engine.GetHudView();
            const Math::Vector2f corner = view.GetCenter() - Math::Vector2f{Width * 0.5f, Height * 0.5f};
            UI::Context& ui = engine.GetUi();
            if (ui.BeginPanel("Missions###journal", corner, Width, Height, &log.open)) {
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
