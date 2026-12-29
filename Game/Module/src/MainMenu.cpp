#include "MainMenu.hpp"

#include "GameSession.hpp"
#include "MainMenuView.hpp"
#include "Player/PlayerProfile.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Interface/Interface.hpp>
#include <Flux/Platform/Input.hpp>
#include <Flux/Platform/Window.hpp>

#include <chrono>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>

namespace Game {
    namespace {
        using namespace Flux;
        using MainMenuView::Tile;
        using Clock = std::chrono::steady_clock;

        constexpr const char* Drawing = "Menu principal";          // liaison du cadre
        constexpr const char* FrameSystem = "Menu principal : images";
        constexpr const char* OptionsWindow = "Options";           // MenuOptions.fluxui, posé dans la scène du menu
        constexpr const char* ServerScene = "scenes/Selection.scene.json";
        constexpr const char* Faction = "La Concorde";             // la seule qui se joue pour l'instant

        struct MainMenu
        {
            std::uint64_t frame = 0;
            std::optional<std::uint64_t> drawn; // dernière image où le menu était affiché
            bool running = false;               // en jeu à cette image, pas affiché par l'éditeur
            Clock::time_point opened;
            MainMenuView::Content content;
            std::optional<Tile> pressed; // tuile où le clic a commencé
            Math::Vector2f mouse;
        };

        // À l'ouverture seulement : lit la sauvegarde et le profil sur le disque.
        void Open(MainMenu& menu) {
            menu.opened = Clock::now();
            menu.pressed.reset();
            const std::optional<SavedGame> saved = FindSavedGame();
            const std::string name = LoadPlayerProfile().name;
            menu.content.canContinue = saved.has_value();
            menu.content.continueDetail = saved && !saved->credits.empty() ? std::string(Faction) + " · " + saved->credits : Faction;
            menu.content.pilot = name.empty() ? "Nouveau pilote" : name;
            menu.content.faction = Faction;
            menu.content.selected = saved ? Tile::Continue : Tile::NewGame;
        }

        // Appelé pendant le dessin : chaque demande est faite par le moteur à la fin de l'image.
        void Choose(Engine& engine, Tile tile) {
            switch (tile) {
                case Tile::Continue: ContinueGame(engine); break;
                case Tile::NewGame: StartNewGame(engine); break;
                case Tile::JoinServer: engine.RequestScene(ServerScene); break;
                case Tile::Options: engine.SetInterfaceWindowOpen(OptionsWindow, true); break;
                case Tile::Quit: engine.RequestGameQuit(); break;
                case Tile::Count: break;
            }
        }

        void ReadKeys(Engine& engine, MainMenu& menu) {
            const Input& input = engine.GetWindow().GetInput();
            const auto pressed = [&](std::initializer_list<Key> keys) {
                for (const Key key : keys) {
                    if (input.WasKeyPressed(key)) {
                        return true;
                    }
                }
                return false;
            };
            using MainMenuView::Direction;
            Tile& selected = menu.content.selected;
            for (const auto& [key, button, direction] : {std::tuple{Key::Up, Key::GamepadUp, Direction::Up},
                                                         std::tuple{Key::Down, Key::GamepadDown, Direction::Down},
                                                         std::tuple{Key::Left, Key::GamepadLeft, Direction::Left},
                                                         std::tuple{Key::Right, Key::GamepadRight, Direction::Right}}) {
                if (pressed({key, button})) {
                    selected = MainMenuView::Move(selected, direction, menu.content.canContinue);
                }
            }
            if (pressed({Key::Enter, Key::NumpadEnter, Key::GamepadA})) {
                Choose(engine, selected);
            }
        }

        void ReadMouse(Engine& engine, MainMenu& menu, const MainMenuView::Layout& layout) {
            const Input& input = engine.GetWindow().GetInput();
            const Math::Vector2f mouse = input.GetMousePosition();
            std::optional<Tile> hovered = layout.FindTile(mouse);
            if (hovered == Tile::Continue && !menu.content.canContinue) {
                hovered.reset();
            }
            // La souris ne reprend la sélection qu'en bougeant : posée sur une tuile, elle ne gêne pas les flèches.
            if (hovered && (mouse.x != menu.mouse.x || mouse.y != menu.mouse.y)) {
                menu.content.selected = *hovered;
            }
            menu.mouse = mouse;
            if (input.WasMouseButtonPressed(MouseButton::Left)) {
                menu.pressed = hovered;
            }
            if (input.WasMouseButtonReleased(MouseButton::Left)) {
                if (const std::optional<Tile> pressed = std::exchange(menu.pressed, std::nullopt); pressed && pressed == hovered) {
                    menu.content.selected = *pressed;
                    Choose(engine, *pressed);
                }
            }
        }

        void Draw(Engine& engine, MainMenu& menu, UI::DrawList& list, Math::Vector2f min, Math::Vector2f max) {
            const bool running = engine.GetGameState() == GameState::Running;
            if (!menu.drawn || *menu.drawn + 1 < menu.frame || running != menu.running) {
                Open(menu);
            }
            menu.running = running;
            menu.drawn = menu.frame;
            menu.content.seconds = std::chrono::duration<double>(Clock::now() - menu.opened).count();

            const MainMenuView::Layout layout(min, max);
            // Chargées sur d'autres fils : la police de l'interface et des tuiles sans hologramme en attendant.
            const UI::FontRef fallback{&list.GetFont()};
            const MainMenuView::Fonts fonts{engine.LoadAssetFont("Polices/Rajdhani-Bold.ttf").value_or(fallback),
                                            engine.LoadAssetFont("Polices/Rajdhani-Regular.ttf").value_or(fallback)};
            const std::optional<UI::TextureInfo> holograms = engine.LoadAssetTexture(MainMenuView::HologramsFile);

            const Interface::Element* options = engine.FindInterfaceElement(OptionsWindow);
            if (options && options->type == Interface::ElementType::Window && options->visible) {
                menu.pressed.reset();
                MainMenuView::DrawShade(list, layout); // les tuiles laissent la place à la fenêtre
                return;
            }
            if (running) { // pas dans l'éditeur, où le menu n'est qu'une image
                if (!engine.GetUi().WantsKeyboard()) {
                    ReadKeys(engine, menu);
                }
                if (!engine.GetUi().WantsMouse() && !engine.GetWindow().IsCursorLocked()) {
                    ReadMouse(engine, menu, layout);
                }
            }
            MainMenuView::Draw(list, layout, menu.content, fonts, holograms);
        }
    }

    void RegisterMainMenu(Engine& engine) {
        auto menu = std::make_shared<MainMenu>();
        // Compte les images : une où le menu n'était pas dessiné veut dire qu'il vient de revenir (partie quittée).
        engine.AddGameSystem(Engine::GameStage::Hud, FrameSystem, [menu](Engine&, double) { ++menu->frame; });
        engine.BindInterfaceDrawing(Drawing, [menu, &engine](UI::DrawList& list, Math::Vector2f min, Math::Vector2f max, float) {
            Draw(engine, *menu, list, min, max);
        });
    }

    void UnregisterMainMenu(Engine& engine) {
        engine.RemoveGameSystem(FrameSystem);
        engine.UnbindInterfaceValue(Drawing);
    }
}
