#include "Hud.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Planet.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/HudText.hpp>

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr float WindowWidth = 440.0f;
        constexpr std::size_t LineLength = 58; // caractères par ligne de l'ordre de mission, à la largeur de la fenêtre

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

        void DrawWindow(Engine& engine, MissionState& missions, Entity player, const HudView& view) {
            Scene& scene = engine.GetScene();
            if (missions.window == NullEntity || !scene.IsValid(missions.window) || !scene.TryGet<MissionGiverComponent>(missions.window)
                || Missions::FindGiver(scene, player) != missions.window) {
                missions.window = NullEntity;
                return;
            }
            const Entity giver = missions.window;
            const MissionGiverComponent& mission = scene.Get<MissionGiverComponent>(giver);
            bool open = true;
            UI::Context& ui = engine.GetUi();
            if (ui.BeginPanel(NameOf(scene, giver) + "###mission", {view.GetCenter().x - WindowWidth * 0.5f, view.min.y + view.GetSize().y * 0.3f}, WindowWidth,
                              0.0f, &open)) {
                ui.Text(mission.title);
                ui.Separator();
                for (const std::string& line : WrapLines(mission.briefing)) {
                    ui.Text(line);
                }
                ui.Separator();
                if (missions.mission && missions.mission->giver == giver) {
                    if (mission.kind == MissionKind::Destroy) {
                        const int alive = Missions::CountAlive(scene, missions.mission->enemies);
                        ui.Text(std::format("Mission en cours : {} ennemi{} restant{}", alive, alive > 1 ? "s" : "", alive > 1 ? "s" : ""));
                    } else {
                        ui.Text("Mission en cours");
                    }
                    ui.TextDisabled("Aux commandes : nez vers son marqueur, J pour le warp.");
                    if (ui.Button("Abandonner")) {
                        Missions::Abandon(engine.GetSimulation(), player);
                        open = false;
                    }
                } else if (missions.mission) {
                    ui.TextDisabled("Une autre mission est déjà en cours.");
                } else {
                    const int count = std::clamp(mission.enemyCount, 1, 50);
                    switch (mission.kind) {
                        case MissionKind::Destroy:
                            ui.Text(std::format("Cible : {} ennemi{}, à {} de la station", count, count > 1 ? "s" : "",
                                                FormatDistance(mission.distance)));
                            break;
                        case MissionKind::Reach:
                            ui.Text(std::format("Point à atteindre : à {} de la station", FormatDistance(mission.distance)));
                            break;
                        case MissionKind::Deliver:
                            ui.Text("Destination : se poser sur " + (mission.destination.empty() ? std::string("?") : mission.destination));
                            break;
                    }
                    if (mission.reward > 0) {
                        ui.Text("Récompense : " + Wallet::Format(mission.reward));
                    }
                    if (ui.Button("Accepter")) {
                        // Un échec est annoncé en haut de l'écran.
                        (void)Missions::Accept(engine.GetSimulation(), player, giver);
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
                missions.window = NullEntity;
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
            float y = 20.0f;
            if (missions.messageSeconds > 0.0) {
                missions.messageSeconds -= deltaSeconds;
                box(missions.message, y, {0.6f, 1.0f, 0.6f, 1.0f});
                y += 44.0f;
            }
            if (!missions.mission) {
                return;
            }
            constexpr Math::LinearColor MissionColor{1.0f, 0.8f, 0.3f, 1.0f};
            const Camera& camera = engine.GetCamera();
            const Math::WorldPosition eye = camera.position;
            // Reconnaissance et livraison : la distance au but et une marque sur lui.
            if (missions.mission->kind != MissionKind::Destroy) {
                const bool deliver = missions.mission->kind == MissionKind::Deliver;
                const Entity planet = missions.mission->destination;
                const Math::WorldPosition goal = deliver && scene.IsValid(planet) ? scene.GetWorldPosition(planet) : missions.mission->area;
                double distance = Math::Length(Math::Delta(eye, goal));
                if (deliver && scene.IsValid(planet)) {
                    distance = std::max(distance - static_cast<double>(scene.Get<PlanetComponent>(planet).radius), 0.0);
                }
                box(std::format("Mission : {}   {}   {}", missions.mission->title, deliver ? "posez-vous" : "atteindre le point",
                                FormatDistance(distance)), y, MissionColor);
                if (const auto point = ScreenProjection(camera, view.min, view.max).ToScreen(Math::Delta(eye, missions.mission->area))) {
                    list.AddCircleOutline(*point, 10.0f, MissionColor, 2.0f);
                }
                return;
            }
            // Destruction : ennemis restants, distance au plus proche, et une marque sur lui à l'écran.
            Entity nearest = NullEntity;
            double nearestDistance = 0.0;
            int alive = 0;
            for (const Entity enemy : missions.mission->enemies) {
                if (!scene.IsValid(enemy)) {
                    continue;
                }
                ++alive;
                const double distance = Math::Length(Math::Delta(eye, scene.GetWorldPosition(enemy)));
                if (nearest == NullEntity || distance < nearestDistance) {
                    nearest = enemy;
                    nearestDistance = distance;
                }
            }
            const int total = static_cast<int>(missions.mission->enemies.size());
            box(std::format("Mission : {}   {}/{} détruits   {}", missions.mission->title, total - alive, total, FormatDistance(nearestDistance)),
                y, MissionColor);
            if (nearest == NullEntity) {
                return;
            }
            const Math::Vector3d offset = Math::Delta(eye, scene.GetWorldPosition(nearest));
            if (const auto point = ScreenProjection(camera, view.min, view.max).ToScreen(offset)) {
                constexpr float Half = 10.0f; // losange
                const Math::Vector2f c = *point;
                list.AddLine({c.x, c.y - Half}, {c.x + Half, c.y}, MissionColor, 2.0f);
                list.AddLine({c.x + Half, c.y}, {c.x, c.y + Half}, MissionColor, 2.0f);
                list.AddLine({c.x, c.y + Half}, {c.x - Half, c.y}, MissionColor, 2.0f);
                list.AddLine({c.x - Half, c.y}, {c.x, c.y - Half}, MissionColor, 2.0f);
            }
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
            DrawWindow(engine, state->missions, player, view);
        }

        constexpr const char* HudSystem = "Missions : affichage";
        constexpr const char* SaveData = "missions";
    }

    void RegisterMissionsHud(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem, [](Engine& e, double dt) { DrawHud(e, dt); });
        // Mission du joueur de cet écran (partie solo).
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
