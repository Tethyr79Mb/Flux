#include "Hud.hpp"

#include "GameSim.hpp"
#include "HoloStyle.hpp"
#include "HudBar.hpp"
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
#include <memory>
#include <string>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr float WindowWidth = 460.0f;

        // Résultat d'un achat en haut de l'écran (même place que les messages des missions).
        void Announce(MissionState& missions, const std::expected<void, std::string>& result, std::string_view done) {
            missions.message = result ? std::string(done) : "Impossible : " + result.error();
            missions.messageSeconds = Missions::MessageSeconds;
        }

        std::string PriceLabel(std::string_view action, std::int32_t price) {
            return std::format("{} · {}", action, Wallet::Format(price));
        }

        void DrawWindow(Engine& engine, PlayerStateComponent& state, Entity player, const HudView& view, const UI::Style& style) {
            Scene& scene = engine.GetScene();
            const Entity terminal = state.terminal;
            if (terminal == NullEntity || !scene.IsValid(terminal) || Terminals::FindTerminal(scene, player) != terminal) {
                state.terminal = NullEntity;
                return;
            }
            bool open = true;
            const float width = WindowWidth * view.GetTextScale();
            UI::Context& ui = engine.GetUi();
            Simulation& simulation = engine.GetSimulation();
            ui.PushStyle(style);
            if (ui.BeginPanel("TERMINAL DE SERVICE###terminal", {view.GetCenter().x - width * 0.5f, view.min.y + view.GetSize().y * 0.2f},
                              width, 0.0f, &open)) {
                ui.BeginCard("crédits", true);
                ui.Stat("Crédits", Wallet::Format(Wallet::GetCredits(scene, player)), HoloStyle::Amber());
                ui.EndCard();
                const Entity ship = Terminals::FindShip(scene, terminal);
                if (ship == NullEntity) {
                    ui.TextDisabled("Aucun vaisseau garé près du terminal.");
                } else {
                    const HealthComponent& health = scene.Get<HealthComponent>(ship);
                    const float maxHealth = GetMaxHealth(health);
                    ui.BeginSection("VAISSEAU");
                    ui.Stat(scene.Get<NameComponent>(ship).name, std::format("{:.0f} / {:.0f}", health.health, maxHealth));
                    ui.ProgressBar(maxHealth > 0.0f ? health.health / maxHealth : 0.0f);
                    if (const std::int32_t cost = Terminals::GetRepairCost(scene, terminal, ship); cost > 0) {
                        if (ui.ActionRow("Coque", "Endommagée", PriceLabel("Réparer", cost), true)) {
                            Announce(state.missions, Terminals::Repair(simulation, player, terminal), "Vaisseau réparé");
                        }
                    } else {
                        ui.TextDisabled("Coque intacte.");
                    }
                    ui.EndSection();
                    ui.BeginSection("ÉQUIPEMENT");
                    if (const std::int32_t cost = Terminals::GetRearmCost(scene, terminal, ship); cost > 0) {
                        if (ui.ActionRow("Missiles", "À recharger", PriceLabel("Réarmer", cost))) {
                            Announce(state.missions, Terminals::Rearm(simulation, player, terminal), "Missiles rechargés");
                        }
                    }
                    for (const auto& [upgrade, name] : {std::pair{Upgrade::Armor, "Blindage"}, std::pair{Upgrade::Guns, "Canons"}}) {
                        const std::int32_t level = Terminals::GetLevel(scene, ship, upgrade);
                        const std::int32_t price = Terminals::GetPrice(scene, terminal, ship, upgrade);
                        const bool maximum = price <= 0;
                        const std::string action = maximum ? "Maximum" : PriceLabel(std::format("Niveau {}", level + 1), price);
                        ui.BeginDisabled(maximum);
                        if (ui.ActionRow(name, std::format("Niveau {}", level), action)) {
                            Announce(state.missions, Terminals::Buy(simulation, player, terminal, upgrade), std::format("{} niveau {}", name, level + 1));
                        }
                        ui.EndDisabled();
                    }
                    ui.EndSection();
                }
            }
            ui.EndPanel();
            ui.PopStyle();
            if (!open) {
                state.terminal = NullEntity;
            }
        }

        void DrawHud(Engine& engine, HoloStyle& holo) {
            const HudView view = engine.GetHudView();
            const UI::Style& style = holo.Get(engine, view.GetTextScale()); // même fenêtre fermée : la police se charge d'avance
            const Entity player = engine.GetPlayer();
            PlayerStateComponent* state = FindPlayerState(engine.GetScene(), player);
            if (!state) {
                return;
            }
            if (state->terminal == NullEntity) {
                // Près d'un terminal, fenêtre fermée : comment s'en servir.
                if (Terminals::FindTerminal(engine.GetScene(), player) != NullEntity) {
                    DrawPrompt(engine.GetRenderer().GetOverlay(), view, "F : utiliser le terminal");
                }
                return;
            }
            DrawWindow(engine, *state, player, view, style);
        }

        constexpr const char* HudSystem = "Terminal de service : affichage";
    }

    void RegisterTerminalHud(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem,
                             [holo = std::make_shared<HoloStyle>()](Engine& e, double) { DrawHud(e, *holo); });
    }

    void UnregisterTerminalHud(Engine& engine) {
        engine.RemoveGameSystem(HudSystem);
    }
}
