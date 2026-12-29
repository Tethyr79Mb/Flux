#include "GameMenu.hpp"

#include "GameSim.hpp"
#include "HoloStyle.hpp"
#include "Hud.hpp"
#include "MenuBar.hpp"
#include "Missions/MissionNodes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Input/InputActions.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/Context.hpp>
#include <Flux/UI/HudText.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* MenuAction = "Menu du jeu";
        constexpr const char* DrawSystem = "Menu du jeu : affichage";
        constexpr const char* KeySystem = "Menu du jeu : touches";
        constexpr const char* RemoteKeySystem = "Menu du jeu : touches, monde répliqué";
        constexpr const char* ResetSystem = "Menu du jeu : fermeture";
        constexpr const char* OptionsWindow = "Options"; // MenuOptions.fluxui, posé dans la scène

        // Cases dans l'ordre des icônes (MenuBar::IconsFile).
        enum Tile : std::size_t { Character, Inventory, MissionList, Ship, Map, Market, Alliance, Options, TileCount };

        struct TileInfo
        {
            const char* label;
            const char* action; // action de sa touche directe ; nullptr : sa fenêtre n'existe pas encore
            Key key;            // par défaut, ou prévue
        };
        // Touches choisies avec Bruno (2026-12-29) ; L était au pilote automatique, passé sur P.
        constexpr std::array<TileInfo, TileCount> Tiles{{
            {"PERSONNAGE", "Personnage", Key::C},
            {"INVENTAIRE", nullptr, Key::I},
            {"MISSIONS", "Missions", Key::L},
            {"VAISSEAU", nullptr, Key::B},
            {"CARTE", nullptr, Key::Semicolon}, // la lettre M d'un clavier AZERTY
            {"MARCHÉ", nullptr, Key::N},
            {"ALLIANCE", nullptr, Key::U},
            {"OPTIONS", "Options du jeu", Key::O},
        }};

        struct GameMenu
        {
            bool open = false;
            HoloStyle holo;
            InputActionId toggle = NoInputAction;
            std::array<InputActionId, TileCount> actions{};
            std::array<std::shared_ptr<bool>, TileCount> windows; // nul : pas une fenêtre du jeu

            bool IsWindowOpen() const {
                return std::ranges::any_of(windows, [](const std::shared_ptr<bool>& window) { return window && *window; });
            }
            void CloseWindows() {
                for (const std::shared_ptr<bool>& window : windows) {
                    if (window) {
                        *window = false;
                    }
                }
            }
            void Close() {
                open = false;
                CloseWindows();
            }
        };

        // Ouvre la fenêtre de la case à la place de celle qui l'est, ou la referme.
        void Activate(Engine& engine, GameMenu& menu, std::size_t tile) {
            if (tile == Options) {
                menu.Close(); // les options mettent le jeu en pause et prennent l'écran
                engine.SetInterfaceWindowOpen(OptionsWindow, true);
                return;
            }
            const std::shared_ptr<bool>& window = menu.windows[tile];
            if (!window) {
                return;
            }
            const bool open = !*window;
            menu.CloseWindows();
            *window = open;
        }

        // Pas pendant une pause : les pas n'y tournent pas.
        void ListenKeys(Engine& engine, GameMenu& menu) {
            const PlayerCommand& command = engine.GetPlayerCommand(engine.GetPlayer());
            if (command.WasPressed(menu.toggle)) {
                if (menu.open) {
                    menu.Close();
                } else {
                    menu.open = true;
                }
            }
            for (std::size_t tile = 0; tile < TileCount; ++tile) {
                if (Tiles[tile].action && command.WasPressed(menu.actions[tile])) {
                    Activate(engine, menu, tile);
                }
            }
        }

        // Mission suivie et ce qu'il y reste à faire.
        void DescribeMissions(Engine& engine, MenuTile& tile) {
            const PlayerStateComponent* state = FindPlayerState(engine.GetScene(), engine.GetPlayer());
            const ActiveMission* mission = state ? state->missions.GetTracked() : nullptr;
            tile.badge = state ? state->missions.active.size() : 0;
            if (!mission) {
                tile.detail = tile.badge == 0 ? "Aucune mission en cours" : "Aucune mission suivie";
                return;
            }
            tile.detail = mission->graph->title;
            for (std::size_t i = 0; i < mission->steps.size(); ++i) {
                if (mission->steps[i].status != MissionStepState::Status::Active) {
                    continue;
                }
                if (const auto objective =
                        mission->graph->steps[i].node->Describe(engine.GetScene(), *mission, mission->steps[i], engine.GetCamera().position);
                    objective && objective->marker) {
                    tile.highlight = "Encore " + FormatDistance(objective->distance);
                    return;
                }
            }
        }

        std::array<MenuTile, TileCount> DescribeTiles(Engine& engine, const GameMenu& menu) {
            std::array<MenuTile, TileCount> tiles;
            for (std::size_t i = 0; i < TileCount; ++i) {
                const TileInfo& info = Tiles[i];
                MenuTile& tile = tiles[i];
                tile.label = info.label;
                tile.available = info.action != nullptr;
                tile.open = menu.windows[i] && *menu.windows[i];
                // La touche que le joueur a choisie, sinon celle prévue.
                const InputAction* action = info.action ? engine.GetInputActions().Find(info.action) : nullptr;
                const Key key = action ? action->keys[0] : info.key;
                tile.key = key != Key::Unknown ? GetKeyName(key) : std::string{};
                if (!tile.available) {
                    tile.detail = "Pas encore dans le jeu";
                }
            }
            tiles[Character].detail = "Attributs et crédits";
            tiles[Character].highlight = Wallet::Format(Wallet::GetCredits(engine.GetScene(), engine.GetPlayer()));
            tiles[Options].detail = "Image, son et touches";
            DescribeMissions(engine, tiles[MissionList]);
            return tiles;
        }

        void Draw(Engine& engine, GameMenu& menu) {
            const UI::Style& style = menu.holo.Get(engine);
            const std::optional<UI::TextureInfo> icons = engine.LoadAssetTexture(MenuBar::IconsFile); // lue d'avance, comme la police
            if (engine.IsInterfacePausing()) {
                return; // les options sont ouvertes
            }
            const Input& input = engine.GetWindow().GetInput();
            // IsCursorHeld : à l'image où le menu s'ouvre, Échap était encore aux interfaces de la scène.
            if (engine.IsCursorHeld() && input.WasKeyPressed(Key::Escape) && !engine.GetUi().WantsKeyboard()) {
                if (menu.IsWindowOpen()) {
                    menu.CloseWindows();
                } else {
                    menu.open = false;
                }
            }
            if (!menu.open) {
                if (menu.IsWindowOpen()) {
                    engine.HoldCursor();
                }
                return;
            }
            const HudView view = engine.GetHudView();
            const MenuBar::Layout layout = MenuBar::Arrange(view.min, view.max, view.scale, TileCount);
            const Math::Vector2f mouse = input.GetMousePosition();
            // Une fenêtre passée par-dessus le menu garde la souris.
            const bool over = engine.IsCursorHeld() && !engine.GetUi().WantsMouse() && layout.Contains(mouse);
            const std::optional<std::size_t> hovered = over ? layout.FindTile(mouse) : std::nullopt;
            if (hovered && input.WasMouseButtonPressed(MouseButton::Left)) {
                Activate(engine, menu, *hovered);
                if (!menu.open) {
                    return;
                }
            }
            engine.HoldCursor(over);
            MenuBar::Draw(engine.GetRenderer().GetOverlay(), style, layout, DescribeTiles(engine, menu), hovered, icons);
        }
    }

    void RegisterGameMenu(Engine& engine) {
        auto menu = std::make_shared<GameMenu>();
        InputActions& actions = engine.GetInputActions();
        menu->toggle = actions.Add(MenuAction, "Partie", Key::F1);
        for (std::size_t tile = 0; tile < TileCount; ++tile) {
            if (Tiles[tile].action) {
                menu->actions[tile] = actions.Add(Tiles[tile].action, "Partie", Tiles[tile].key);
            }
        }
        menu->windows[Character] = RegisterCharacterSheet(engine);
        menu->windows[MissionList] = RegisterMissionLog(engine);
        engine.AddGameSystem(Engine::GameStage::Hud, DrawSystem, [menu](Engine& e, double) { Draw(e, *menu); });
        // Un pas joué ici passe par Interaction, un pas chez le client d'un serveur par Replication : jamais les deux.
        const auto listen = [menu](Engine& e, double) { ListenKeys(e, *menu); };
        engine.AddGameSystem(Engine::GameStage::Interaction, KeySystem, listen);
        engine.AddGameSystem(Engine::GameStage::Replication, RemoteKeySystem, listen);
        engine.AddGameSystem(Engine::GameStage::Reset, ResetSystem, [menu](Engine&, double) { menu->Close(); });
    }

    void UnregisterGameMenu(Engine& engine) {
        for (const char* system : {DrawSystem, KeySystem, RemoteKeySystem, ResetSystem}) {
            engine.RemoveGameSystem(system);
        }
        UnregisterMissionLog(engine);
        UnregisterCharacterSheet(engine);
        InputActions& actions = engine.GetInputActions();
        actions.Remove(MenuAction);
        for (const TileInfo& tile : Tiles) {
            if (tile.action) {
                actions.Remove(tile.action);
            }
        }
    }
}
