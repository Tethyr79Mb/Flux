#include "Game.hpp"

#include "Player/CharacterCreation.hpp"
#include "Ship/CockpitScreens.hpp"
#include "Ship/FlightInfo.hpp"
#include "GameSession.hpp"
#include "GameSim.hpp"
#include "Hud.hpp"
#include "MainMenu.hpp"
#include "Missions/MissionEditor.hpp"
#include "PlaceItems.hpp"
#include "ServerConnection.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Input/InputActions.hpp>
#include <Flux/Scene/Scene.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <utility>

// Le jeu sur le client : la simulation du jeu (GameSim), et ce qu'en voit et touche le joueur (touches, affichages,
// interfaces, objets de l'éditeur). La scène de démarrage est choisie par le projet (Game.fluxproject).
namespace {
    using namespace Flux;
    using namespace Game;

    // Environ une année-lumière (9,46e15 m) en secteurs de 1 million de km : la grille lointaine de la démo.
    constexpr std::int64_t FarSectorZ = -9'460'730;
    constexpr const char* JumpAction = "Saut d'une année-lumière";
    constexpr const char* MissionsAction = "Missions";
    constexpr const char* SimulationInfoSystem = "Jeu : infos de la simulation";

    // Touches par défaut des actions de la simulation du jeu (déclarées par GameSim, même bit sur le serveur).
    void BindKeys(InputActions& actions) {
        // Comme Star Citizen : Espace monte, Ctrl descend, X freine ; Maj boost et Tab mode voyage, comme X4.
        // Manette (son bouton à part du clavier) : sticks pour avancer, glisser et tourner ; A/B monter/descendre, LB/RB
        // roulis, X frein, Y mode voyage, LT boost, RT tire, la croix active les groupes d'armes 1 à 4.
        actions.Add(std::string(Piloting::Brake), "Vaisseau", Key::X, Key::Unknown, Key::GamepadX);
        actions.Add(std::string(Piloting::Boost), "Vaisseau", Key::LeftShift, Key::Unknown, Key::GamepadLeftTrigger);
        actions.Add(std::string(Piloting::Travel), "Vaisseau", Key::Tab, Key::Unknown, Key::GamepadY);
        actions.Add(std::string(Piloting::Up), "Vaisseau", Key::Space, Key::Unknown, Key::GamepadA);
        actions.Add(std::string(Piloting::Down), "Vaisseau", Key::LeftControl, Key::Unknown, Key::GamepadB);
        actions.Add(std::string(Piloting::RollLeft), "Vaisseau", Key::Q, Key::Unknown, Key::GamepadLeftShoulder);
        actions.Add(std::string(Piloting::RollRight), "Vaisseau", Key::E, Key::Unknown, Key::GamepadRightShoulder);
        actions.Add(std::string(Piloting::Level), "Vaisseau", Key::H, Key::Unknown, Key::GamepadLeftThumb);
        // Près d'une station : se faire conduire au quai libre le plus proche ; amarré : repartir (choix de Bruno).
        actions.Add(std::string(Navigation::AutopilotAction), "Vaisseau", Key::L);
        // Vers la destination que vise le nez (station, planète, objectif de mission) ; en warp : le couper.
        actions.Add(std::string(Navigation::WarpAction), "Vaisseau", Key::J);
        actions.Add(std::string(LandingGear::Action), "Vaisseau", Key::G);
        constexpr std::array GroupKeys{Key::Digit1, Key::Digit2, Key::Digit3, Key::Digit4, Key::Digit5,
                                       Key::Digit6, Key::Digit7, Key::Digit8, Key::Digit9, Key::Digit0};
        constexpr std::array GroupPadKeys{Key::GamepadUp, Key::GamepadRight, Key::GamepadDown, Key::GamepadLeft};
        actions.Add(std::string(PlayerWeapons::FireAction), "Vaisseau", Key::MouseLeft, Key::Unknown, Key::GamepadRightTrigger);
        for (std::size_t group = 0; group < GroupKeys.size(); ++group) {
            actions.Add(std::string(PlayerWeapons::GroupActions[group]), "Vaisseau", GroupKeys[group], Key::Unknown,
                        group < GroupPadKeys.size() ? GroupPadKeys[group] : Key::Unknown);
        }
        // À pied, comme Star Citizen : 1 sort l'arme (aux commandes, la même touche est le groupe 1), clic droit vise.
        // Manette : Y sort l'arme, LT vise, RT tire.
        actions.Add(std::string(HandWeapons::DrawAction), "À pied", Key::Digit1, Key::Unknown, Key::GamepadY);
        actions.Add(std::string(HandWeapons::AimAction), "À pied", Key::MouseRight, Key::Unknown, Key::GamepadLeftTrigger);
        actions.Add(std::string(HandWeapons::FireAction), "À pied", Key::MouseLeft, Key::Unknown, Key::GamepadRightTrigger);
    }

    void UnbindKeys(InputActions& actions) {
        for (const std::string_view name : Piloting::ShipActions) {
            actions.Remove(name);
        }
        actions.Remove(Navigation::AutopilotAction);
        actions.Remove(Navigation::WarpAction);
        actions.Remove(LandingGear::Action);
        for (const std::string_view name : PlayerWeapons::GroupActions) {
            actions.Remove(name);
        }
        actions.Remove(PlayerWeapons::FireAction);
        actions.Remove(HandWeapons::DrawAction);
        actions.Remove(HandWeapons::AimAction);
        actions.Remove(HandWeapons::FireAction);
        actions.Remove(JumpAction);
        actions.Remove(MissionsAction);
    }

    // Lignes et messages que la simulation laisse pour le joueur de cet écran, passés aux infos de vol avant leur
    // dessin.
    void ShowSimulationInfo(Engine& engine, const SimState& state) {
        PlayerStateComponent* player = FindPlayerState(engine.GetScene(), engine.GetPlayer());
        FlightInfo::SetExtra("Navigation", player ? player->navigation.info : std::string{});
        FlightInfo::SetExtra("Armes", state.weapons.info);
        if (!player) {
            return;
        }
        for (std::string& notice : player->notices) {
            FlightInfo::ShowMessage(std::move(notice));
        }
        player->notices.clear();
    }
}

namespace Game {
    void Register(Engine& engine) {
        const std::shared_ptr<SimState> state = RegisterSimulation(engine.GetSimulation());
        BindKeys(engine.GetInputActions());
        // Saut de la caméra (démo) et fenêtre des missions : propres à cet écran, leurs bits sont pris en haut de la commande (InputActions).
        const InputActionId jump = engine.GetInputActions().Add(JumpAction, "Démo", Key::T);
        // La lettre M, à sa place sur un clavier AZERTY puis QWERTY.
        const InputActionId missions = engine.GetInputActions().Add(MissionsAction, "Partie", Key::Semicolon, Key::M);
        engine.SetGameUpdate([jump](Engine& e, double) {
            if (e.GetPlayerCommand(e.GetPlayer()).WasPressed(jump)) {
                Camera& camera = e.GetCamera(); // même point de vue, un autre secteur
                camera.position.sector.z = camera.position.sector.z == 0 ? FarSectorZ : 0;
            }
        });
        engine.AddGameSystem(Engine::GameStage::Hud, SimulationInfoSystem, [state](Engine& e, double) { ShowSimulationInfo(e, *state); });
        RegisterFlightInfo(engine); // avant les autres affichages du jeu : dessinées dessous
        RegisterNavigationHud(engine);
        RegisterCockpitScreens(engine);
        RegisterMissionsHud(engine);
        RegisterMissionLog(engine, missions);
        RegisterAttributesHud(engine);
        RegisterPlayerWeaponsHud(engine);
        RegisterLiftHud(engine);
        RegisterTerminalHud(engine);
        RegisterGameSession(engine);
        RegisterMainMenu(engine);
        RegisterServerConnection(engine);
        RegisterCharacterCreation(engine);
        RegisterPlaceItems(engine.GetEditorExtensions()); // retirés par le moteur au déchargement
        RegisterWeaponMount(engine.GetEditorExtensions());
        RegisterMissionEditor(engine.GetEditorExtensions());
        // Exemple d'action « Fonction C++ » d'un bouton d'interface (cible : « Exemple »).
        engine.RegisterInterfaceFunction("Exemple", [](Engine&) { Log::Info("bouton d'interface : fonction Exemple appelée"); });
        // Exemple de liaison : un curseur lié à « Vitesse de la démo » la change, un texte ou une barre l'affiche.
        engine.BindInterfaceValue(
            "Vitesse de la démo", [state] { return static_cast<double>(state->spinSpeed); },
            [state](double value) { state->spinSpeed = static_cast<float>(value); });
    }

    void Unregister(Engine& engine) {
        engine.SetGameUpdate(nullptr);
        UnregisterSimulation(engine.GetSimulation());
        engine.RemoveGameSystem(SimulationInfoSystem);
        UnregisterNavigationHud(engine);
        UnregisterCockpitScreens(engine);
        UnregisterMissionsHud(engine);
        UnregisterMissionLog(engine);
        UnregisterAttributesHud(engine);
        UnregisterPlayerWeaponsHud(engine);
        UnregisterLiftHud(engine);
        UnregisterTerminalHud(engine);
        UnregisterGameSession(engine);
        UnregisterMainMenu(engine);
        UnregisterServerConnection(engine);
        UnregisterCharacterCreation(engine);
        UnregisterFlightInfo(engine);
        engine.UnregisterInterfaceFunction("Exemple");
        engine.UnbindInterfaceValue("Vitesse de la démo");
        UnbindKeys(engine.GetInputActions());
    }
}
