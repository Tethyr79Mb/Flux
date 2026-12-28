#include "Hud.hpp"

#include "GameSim.hpp"
#include "Ship/Terminal.hpp"
#include "Player/Wallet.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/DrawList.hpp>

#include <expected>
#include <format>
#include <string>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr float WindowWidth = 400.0f;

        // Résultat d'un achat en haut de l'écran (même place que les messages des missions).
        void Announce(MissionState& missions, const std::expected<void, std::string>& result, std::string_view done) {
            missions.message = result ? std::string(done) : "Impossible : " + result.error();
            missions.messageSeconds = Missions::MessageSeconds;
        }

        std::string PriceLabel(std::string_view action, std::int32_t price) {
            return std::format("{} ({})", action, Wallet::Format(price));
        }

        void DrawWindow(Engine& engine, PlayerStateComponent& state, Entity player, const HudView& view) {
            Scene& scene = engine.GetScene();
            const Entity terminal = state.terminal;
            if (terminal == NullEntity || !scene.IsValid(terminal) || Terminals::FindTerminal(scene, player) != terminal) {
                state.terminal = NullEntity;
                return;
            }
            bool open = true;
            UI::Context& ui = engine.GetUi();
            Simulation& simulation = engine.GetSimulation();
            if (ui.BeginPanel("Terminal de service###terminal", {view.GetCenter().x - WindowWidth * 0.5f, view.min.y + view.GetSize().y * 0.25f},
                              WindowWidth, 0.0f, &open)) {
                ui.Text("Crédits : " + Wallet::Format(Wallet::GetCredits(scene, player)));
                ui.Separator();
                const Entity ship = Terminals::FindShip(scene, terminal);
                if (ship == NullEntity) {
                    ui.TextDisabled("Aucun vaisseau garé près du terminal.");
                } else {
                    const HealthComponent& health = scene.Get<HealthComponent>(ship);
                    ui.Text(std::format("{} : coque {:.0f} / {:.0f}", scene.Get<NameComponent>(ship).name, health.health, GetMaxHealth(health)));
                    if (const std::int32_t cost = Terminals::GetRepairCost(scene, terminal, ship); cost > 0) {
                        if (ui.Button(PriceLabel("Réparer", cost))) {
                            Announce(state.missions, Terminals::Repair(simulation, player, terminal), "Vaisseau réparé");
                        }
                    } else {
                        ui.TextDisabled("Coque intacte.");
                    }
                    if (const std::int32_t cost = Terminals::GetRearmCost(scene, terminal, ship); cost > 0) {
                        if (ui.Button(PriceLabel("Réarmer les missiles", cost))) {
                            Announce(state.missions, Terminals::Rearm(simulation, player, terminal), "Missiles rechargés");
                        }
                    }
                    ui.Separator();
                    for (const auto& [upgrade, name] : {std::pair{Upgrade::Armor, "Blindage"}, std::pair{Upgrade::Guns, "Canons"}}) {
                        const std::int32_t level = Terminals::GetLevel(scene, ship, upgrade);
                        const std::int32_t price = Terminals::GetPrice(scene, terminal, ship, upgrade);
                        if (price <= 0) {
                            ui.TextDisabled(std::format("{} : niveau {} (maximum)", name, level));
                        } else if (ui.Button(std::format("{} niveau {} ({})###{}", name, level + 1, Wallet::Format(price), name))) {
                            Announce(state.missions, Terminals::Buy(simulation, player, terminal, upgrade), std::format("{} niveau {}", name, level + 1));
                        }
                    }
                }
                if (ui.Button("Fermer")) {
                    open = false;
                }
            }
            ui.EndPanel();
            if (!open) {
                state.terminal = NullEntity;
            }
        }

        void DrawHud(Engine& engine, double) {
            const Entity player = engine.GetPlayer();
            PlayerStateComponent* state = FindPlayerState(engine.GetScene(), player);
            if (!state) {
                return;
            }
            const HudView view = engine.GetHudView();
            if (state->terminal == NullEntity) {
                // Près d'un terminal, fenêtre fermée : comment s'en servir.
                if (Terminals::FindTerminal(engine.GetScene(), player) != NullEntity) {
                    UI::DrawList& list = engine.GetRenderer().GetOverlay();
                    constexpr float Size = 18.0f;
                    const std::string text = "F : utiliser le terminal";
                    const Math::Vector2f extent = list.MeasureText(text, Size);
                    const Math::Vector2f topLeft{view.GetCenter().x - extent.x * 0.5f, view.min.y + view.GetSize().y * 0.62f};
                    list.AddRoundedRect(topLeft - Math::Vector2f{14.0f, 8.0f}, topLeft + extent + Math::Vector2f{14.0f, 8.0f},
                                        {0.0f, 0.0f, 0.0f, 0.45f}, 8.0f);
                    list.AddText(topLeft, text, Size, {1.0f, 1.0f, 1.0f, 1.0f});
                }
                return;
            }
            DrawWindow(engine, *state, player, view);
        }

        constexpr const char* HudSystem = "Terminal de service : affichage";
    }

    void RegisterTerminalHud(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem, DrawHud);
    }

    void UnregisterTerminalHud(Engine& engine) {
        engine.RemoveGameSystem(HudSystem);
    }
}
