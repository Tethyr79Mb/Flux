#include "Hud.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionNodes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/HudText.hpp>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr float WindowWidth = 440.0f;
        constexpr std::size_t LineLength = 58; // caractères par ligne de l'ordre de mission, à la largeur de la fenêtre

        // Liste des objectifs de la mission suivie, à gauche.
        constexpr float ListLeft = 24.0f;
        constexpr float ListTop = 0.22f; // de la hauteur de la vue
        constexpr float ListTextSize = 16.0f;
        constexpr float ListLine = 28.0f;

        // Texte coupé en lignes aux espaces (FluxUI n'a pas de texte à la ligne automatique).
        std::vector<std::string> WrapLines(std::string_view text) {
            std::vector<std::string> lines;
            std::string line;
            std::size_t start = 0;
            while (start <= text.size()) {
                const std::size_t end = std::min(text.find(' ', start), text.size());
                const std::string_view word = text.substr(start, end - start);
                if (!line.empty() && line.size() + 1 + word.size() > LineLength) {
                    lines.push_back(std::move(line));
                    line.clear();
                }
                if (!line.empty()) {
                    line += ' ';
                }
                line += word;
                start = end + 1;
            }
            if (!line.empty()) {
                lines.push_back(std::move(line));
            }
            return lines;
        }

        std::string NameOf(const Scene& scene, Entity entity) {
            const auto* name = scene.IsValid(entity) ? scene.TryGet<NameComponent>(entity) : nullptr;
            return name ? name->name : std::string("le donneur");
        }

        // Objectifs en cours, dans l'ordre du graphe.
        template <typename Function>
        void ForEachObjective(Engine& engine, const ActiveMission& mission, Function&& function) {
            const Math::WorldPosition eye = engine.GetCamera().position;
            for (std::size_t i = 0; i < mission.steps.size(); ++i) {
                if (mission.steps[i].status != MissionStepState::Status::Active) {
                    continue;
                }
                if (const auto objective = mission.graph->steps[i].node->Describe(engine.GetScene(), mission, mission.steps[i], eye)) {
                    function(*objective);
                }
            }
        }

        void DrawWindow(Engine& engine, MissionState& missions, Entity player, const HudView& view) {
            if (missions.request) {
                return; // déjà répondu, fait au pas suivant
            }
            Scene& scene = engine.GetScene();
            // Chez le client d'un serveur, c'est lui qui dit si le joueur est à portée : sa place affichée a du retard.
            if (missions.window == NullEntity || !scene.IsValid(missions.window) || !scene.TryGet<MissionGiverComponent>(missions.window)
                || !missions.offer
                || (!engine.GetSimulation().IsReplicated() && Missions::FindGiver(scene, player) != missions.window)) {
                missions.window = NullEntity;
                return;
            }
            const Entity giver = missions.window;
            const MissionGraph& offer = *missions.offer;
            bool open = true;
            MissionRequest request; // fermer
            UI::Context& ui = engine.GetUi();
            if (ui.BeginPanel(NameOf(scene, giver) + "###mission", {view.GetCenter().x - WindowWidth * 0.5f, view.min.y + view.GetSize().y * 0.3f}, WindowWidth,
                              0.0f, &open)) {
                ui.Text(offer.title);
                ui.Separator();
                for (const std::string& line : WrapLines(offer.briefing)) {
                    ui.Text(line);
                }
                ui.Separator();
                if (const ActiveMission* mission = Missions::FindRunning(scene, missions, giver)) {
                    ui.Text("Mission en cours");
                    ForEachObjective(engine, *mission, [&](const MissionObjective& objective) { ui.Text("Objectif : " + objective.text); });
                    ui.TextDisabled("M : toutes vos missions.");
                    if (ui.Button("Abandonner")) {
                        request = {MissionRequest::Kind::Abandon, mission->id};
                        open = false;
                    }
                } else if (missions.active.size() >= Missions::MaxActive) {
                    ui.TextDisabled(std::format("{} missions déjà en cours : finissez-en une (M).", Missions::MaxActive));
                } else {
                    for (const MissionStep& step : offer.steps) {
                        if (const std::string line = step.node->Summarize(offer); !line.empty()) {
                            ui.Text(line);
                        }
                    }
                    const std::optional<std::int32_t> reward = Missions::GetReward(offer);
                    if (!reward || *reward > 0) {
                        ui.Text("Récompense : " + (reward ? Wallet::Format(*reward) : std::string("selon le résultat")));
                    }
                    if (ui.Button("Accepter")) {
                        request = {MissionRequest::Kind::Accept};
                        open = false;
                    }
                    ui.SameLine();
                    if (ui.Button("Refuser")) {
                        open = false;
                    }
                }
            }
            ui.EndPanel();
            if (!open) {
                Missions::AnswerWindow(missions, request, engine.GetSimulation().IsReplicated());
            }
        }

        void DrawInfo(Engine& engine, MissionState& missions, Entity player, const HudView& view, double deltaSeconds) {
            const Scene& scene = engine.GetScene();
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            constexpr float Size = 18.0f;
            const auto box = [&](const std::string& text, float y, Math::LinearColor color) {
                const Math::Vector2f extent = list.MeasureText(text, Size);
                const Math::Vector2f topLeft{view.GetCenter().x - extent.x * 0.5f, view.min.y + y};
                list.AddRoundedRect(topLeft - Math::Vector2f{14.0f, 8.0f}, topLeft + extent + Math::Vector2f{14.0f, 8.0f},
                                    {0.0f, 0.0f, 0.0f, 0.45f}, 8.0f);
                list.AddText(topLeft, text, Size, color);
            };
            // À pied près d'un donneur, fenêtre fermée : comment lui parler.
            if (missions.window == NullEntity) {
                if (const Entity giver = Missions::FindGiver(scene, player); giver != NullEntity) {
                    box("F : parler à " + NameOf(scene, giver), view.GetSize().y * 0.62f, {1.0f, 1.0f, 1.0f, 1.0f});
                }
            }
            if (missions.messageSeconds > 0.0) {
                missions.messageSeconds -= deltaSeconds;
                box(missions.message, 20.0f, {0.6f, 1.0f, 0.6f, 1.0f});
            }
        }

        // Mission suivie : ses objectifs à gauche, et une marque pour chacun (losange sur l'ennemi le plus proche, cercle
        // sur un lieu).
        void DrawTracked(Engine& engine, const ActiveMission& mission, const HudView& view) {
            constexpr Math::LinearColor MissionColor{1.0f, 0.8f, 0.3f, 1.0f};
            constexpr Math::LinearColor TextColor{1.0f, 1.0f, 1.0f, 0.95f};
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            const ScreenProjection projection(engine.GetCamera(), view.min, view.max);
            const Math::WorldPosition eye = engine.GetCamera().position;
            Math::Vector2f at = view.min + Math::Vector2f{ListLeft, view.GetSize().y * ListTop};
            const auto line = [&](const std::string& text, Math::LinearColor color) {
                const Math::Vector2f extent = list.MeasureText(text, ListTextSize);
                list.AddRoundedRect(at - Math::Vector2f{10.0f, 4.0f}, at + extent + Math::Vector2f{10.0f, 4.0f}, {0.0f, 0.0f, 0.0f, 0.45f}, 6.0f);
                list.AddText(at, text, ListTextSize, color);
                at.y += ListLine;
            };
            line(mission.graph->title, MissionColor);
            ForEachObjective(engine, mission, [&](const MissionObjective& objective) {
                std::string text = objective.text;
                if (!text.empty() && text.front() >= 'a' && text.front() <= 'z') {
                    text.front() = static_cast<char>(text.front() - 'a' + 'A'); // début de ligne
                }
                line(objective.marker ? text + "   " + FormatDistance(objective.distance) : text, TextColor);
                const auto point = objective.marker ? projection.ToScreen(Math::Delta(eye, *objective.marker)) : std::nullopt;
                if (!point) {
                    return;
                }
                if (!objective.enemy) {
                    list.AddCircleOutline(*point, 10.0f, MissionColor, 2.0f);
                    return;
                }
                constexpr float Half = 10.0f;
                const Math::Vector2f c = *point;
                list.AddLine({c.x, c.y - Half}, {c.x + Half, c.y}, MissionColor, 2.0f);
                list.AddLine({c.x + Half, c.y}, {c.x, c.y + Half}, MissionColor, 2.0f);
                list.AddLine({c.x, c.y + Half}, {c.x - Half, c.y}, MissionColor, 2.0f);
                list.AddLine({c.x - Half, c.y}, {c.x, c.y - Half}, MissionColor, 2.0f);
            });
        }

        // Solde du portefeuille, en haut à droite, dès qu'il en a un (première récompense).
        void DrawCredits(Engine& engine, Entity player, const HudView& view) {
            const auto* wallet = engine.GetScene().IsValid(player) ? engine.GetScene().TryGet<WalletComponent>(player) : nullptr;
            if (!wallet) {
                return;
            }
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            constexpr float Size = 18.0f;
            const std::string text = Wallet::Format(wallet->credits);
            const Math::Vector2f extent = list.MeasureText(text, Size);
            const Math::Vector2f topLeft{view.max.x - extent.x - 34.0f, view.min.y + 20.0f};
            list.AddRoundedRect(topLeft - Math::Vector2f{14.0f, 8.0f}, topLeft + extent + Math::Vector2f{14.0f, 8.0f},
                                {0.0f, 0.0f, 0.0f, 0.45f}, 8.0f);
            list.AddText(topLeft, text, Size, {1.0f, 0.85f, 0.4f, 1.0f});
        }

        // Missions et crédits du joueur de cet écran.
        void DrawHud(Engine& engine, double deltaSeconds) {
            const Entity player = engine.GetPlayer();
            const HudView view = engine.GetHudView();
            DrawCredits(engine, player, view);
            PlayerStateComponent* state = FindPlayerState(engine.GetScene(), player);
            if (!state) {
                return;
            }
            DrawInfo(engine, state->missions, player, view, deltaSeconds);
            if (const ActiveMission* tracked = state->missions.GetTracked()) {
                DrawTracked(engine, *tracked, view);
            }
            DrawWindow(engine, state->missions, player, view);
        }

        constexpr const char* HudSystem = "Missions : affichage";
        constexpr const char* SaveData = "missions";
    }

    float GetMissionListBottom(Engine& engine) {
        const HudView view = engine.GetHudView();
        const PlayerStateComponent* state = FindPlayerState(engine.GetScene(), engine.GetPlayer());
        const ActiveMission* tracked = state ? state->missions.GetTracked() : nullptr;
        int lines = tracked ? 1 : 0;
        if (tracked) {
            ForEachObjective(engine, *tracked, [&](const MissionObjective&) { ++lines; });
        }
        return view.min.y + view.GetSize().y * ListTop + ListLine * static_cast<float>(lines);
    }

    void RegisterMissionsHud(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem, [](Engine& e, double dt) { DrawHud(e, dt); });
        // Missions du joueur de cet écran (partie solo).
        engine.AddGameSaveData(
            SaveData,
            [](Engine& e) {
                const PlayerStateComponent* state = FindPlayerState(e.GetScene(), e.GetPlayer());
                return state ? Missions::Save(e.GetScene(), state->missions) : std::string{};
            },
            [](Engine& e, std::string_view data) { Missions::Load(e.GetSimulation(), e.GetPlayer(), data); });
    }

    void UnregisterMissionsHud(Engine& engine) {
        engine.RemoveGameSystem(HudSystem);
        engine.RemoveGameSaveData(SaveData);
    }
}
