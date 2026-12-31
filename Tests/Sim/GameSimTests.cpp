// Le jeu simulé (GameSim), sans moteur ni rendu, comme sur le serveur : mêmes bits d'actions que le client, systèmes
// qui tournent sans joueur, état propre à chaque simulation et rendu au retrait.
#include "Check.hpp"

#include "Player/Appearance.hpp"
#include "Player/Attributes.hpp"
#include "GameSim.hpp"
#include "Combat/CombatAI.hpp"
#include "Combat/GroundCombat.hpp"
#include "Combat/HandWeapons.hpp"
#include "Ship/LandingGear.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/Missions.hpp"
#include "Navigation/Docking.hpp"
#include "Player/Rescue.hpp"
#include "Combat/PlayerWeapons.hpp"
#include "Combat/Weapons.hpp"
#include "Combat/Turrets.hpp"
#include "Player/SpawnPoint.hpp"
#include "Ship/Terminal.hpp"
#include "Player/Wallet.hpp"

#include "Flux/Animation/AnimationGraph.hpp"
#include "Flux/Animation/AnimationLibrary.hpp"
#include "Flux/Core/Project.hpp"
#include "Flux/Core/Simulation.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Physics.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/SceneSerializer.hpp"
#include "Flux/Scene/Seats.hpp"
#include "Flux/Scene/Ships.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <utility>
#include <vector>

using namespace Flux;

namespace {
    // Arrivée d'un joueur sur le serveur : personnage du solo retiré, prefab créé au point d'apparition, dans la
    // station qui le porte.
    bool SpawnPoints() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        const std::filesystem::path assets = std::filesystem::temp_directory_path() / "FluxSpawnTests";
        std::filesystem::create_directories(assets / "Prefabs");
        {
            Scene source;
            const Entity hero = source.CreateEntity("Héros");
            source.Add<CharacterComponent>(hero).player = false;
            const auto prefab = SceneSerializer::SavePrefab(source, simulation.GetComponents(), hero,
                                                            SceneSerializer::PrefabIds::ForInstance);
            CHECK(prefab.has_value());
            std::ofstream(assets / "Prefabs" / "Joueur.prefab.json") << *prefab;
        }
        simulation.SetProject({.name = "test", .file = {}, .assetsDirectory = assets, .startupScene = {}});

        Scene& scene = simulation.GetScene();
        CHECK(!Game::SpawnPoints::Spawn(simulation, "", "Bruno")); // pas de point d'apparition
        const Entity station = scene.CreateEntity("Station");
        scene.Add<ShipComponent>(station);
        const Entity hangar = scene.CreateEntity("Hangar", station);
        scene.Get<TransformComponent>(hangar).position = {100.0, 0.0, 0.0};
        const Entity point = scene.CreateEntity("Apparition", hangar);
        scene.Get<TransformComponent>(point).position = {5.0, 1.0, -2.0};
        scene.Add<Game::SpawnPointComponent>(point).prefab = "Prefabs/Joueur.prefab.json";
        const Entity solo = scene.CreateEntity("Joueur du solo", station);
        scene.Add<CharacterComponent>(solo);

        CHECK(Game::SpawnPoints::RemovePlacedPlayers(scene) == 1 && !scene.IsValid(solo));
        // Un prefab qu'aucun point ne propose : celui du point (un client ne crée pas ce qu'il veut).
        const auto spawned = Game::SpawnPoints::Spawn(simulation, "Prefabs/Autre.prefab.json", "Bruno");
        CHECK(spawned.has_value());
        const Entity character = *spawned;
        CHECK(scene.GetParent(character) == station); // enfant direct de la station : il y marche
        CHECK(scene.Get<CharacterComponent>(character).player);
        CHECK(scene.Get<NameComponent>(character).name == "Joueur : Bruno");
        const Math::Vector3d gap = Math::Delta(scene.GetWorldPosition(point), scene.GetWorldPosition(character));
        CHECK(Math::Length(gap) < 1.0e-6);

        std::filesystem::remove_all(assets);
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Train rentrant : bloqué au sol, rentré en vol (roues sans collision, levier tourné), sorti seul quand le vaisseau
    // se pose sur le ventre, qu'il soulève jusque sur ses roues.
    bool RetractableGear() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity floor = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(floor).position = {0.0, -0.5, 0.0}; // dessus à y = 0
        scene.Get<TransformComponent>(floor).scale = {200.0f, 1.0f, 200.0f};
        scene.Add<ColliderComponent>(floor);
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {0.0, 2.01, 0.0};
        ShipComponent& flight = scene.Add<ShipComponent>(ship);
        flight.fallsWithoutPilot = false;
        const Entity hull = scene.CreateEntity("Coque", ship);
        scene.Add<ColliderComponent>(hull).size = {6.0f, 1.6f, 8.0f}; // ventre à 0,8 m sous l'origine
        const Entity gear = scene.CreateEntity("Train", ship);
        scene.Add<Game::LandingGearComponent>(gear);
        for (const double x : {-2.0, 0.0, 2.0}) { // bas des roues à 2 m sous l'origine
            const Entity wheel = scene.CreateEntity("Roue", gear);
            scene.Get<TransformComponent>(wheel).position = {x, -1.8, x == 0.0 ? -3.0 : 3.0};
            scene.Add<ColliderComponent>(wheel).size = {0.4f, 0.4f, 0.6f};
        }
        const Entity lever = scene.CreateEntity("Levier", ship);
        scene.Add<Game::LandingGearLeverComponent>(lever).angle = -40.0f;
        const Entity seat = scene.CreateEntity("Poste", ship);
        scene.Add<SeatComponent>(seat).pilot = true;
        const Entity pilot = scene.CreateEntity("Pilote", ship);
        scene.Add<CharacterComponent>(pilot).player = true;
        CHECK(Seats::Sit(scene, pilot, seat));

        const auto run = [&](double seconds, bool toggle, float strafe = 0.0f) {
            for (double time = 0.0; time < seconds; time += SimulationClock::StepSeconds) {
                PlayerCommand command;
                command.strafe = strafe;
                if (std::exchange(toggle, false)) {
                    command.pressed.set(state->landingGear);
                }
                simulation.SetLocalCommand(command);
                simulation.Step(SimulationClock::StepSeconds);
            }
        };
        const auto wheelsStop = [&] {
            bool all = true;
            scene.ForEachChild(gear, [&](Entity wheel) { all = all && scene.Get<ColliderComponent>(wheel).enabled; });
            return all;
        };
        const auto& train = scene.Get<Game::LandingGearComponent>(gear);
        const auto height = [&] { return scene.Get<TransformComponent>(ship).position.y; };
        run(0.2, false);
        CHECK(Ships::GetPilotedShip(scene, pilot) == ship && scene.Get<ShipComponent>(ship).grounded && train.progress == 0.0f);
        run(0.2, true);
        CHECK(!train.raised && wheelsStop()); // posé : bloqué

        scene.Get<TransformComponent>(ship).position.y = 20.0;
        run(0.2, false);
        run(1.0, true);
        CHECK(train.raised && train.progress > 0.4f && train.progress < 0.6f && wheelsStop());
        run(1.2, false);
        CHECK(train.progress == 1.0f && !wheelsStop());
        const Math::Vector3f knob = scene.Get<TransformComponent>(lever).rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f});
        CHECK(std::abs(knob.y - std::sin(40.0f * 3.14159265f / 180.0f)) < 1.0e-3f); // relevé

        // Glissement vif train rentré (0,3 fois 100 m/s), doux dès qu'il sort.
        run(3.0, false, 1.0f);
        CHECK(std::abs(flight.velocity.x - 30.0f) < 0.1f);
        run(2.5, true, 1.0f);
        CHECK(!train.raised && std::abs(flight.velocity.x - flight.strafeSpeed) < 0.1f);
        run(2.5, true);
        CHECK(train.raised && std::abs(flight.velocity.x) < 0.1f);
        // Sans train rentrant : la croisière décide (10 % de la vitesse max : doux, 30 % : vif).
        const Game::LandingGearComponent kept = train;
        scene.Remove<Game::LandingGearComponent>(gear);
        run(3.0, false, 1.0f);
        CHECK(std::abs(flight.velocity.x - flight.strafeSpeed) < 0.1f);
        flight.cruiseSpeed = 40.0f;
        run(3.0, false, 1.0f);
        CHECK(std::abs(flight.velocity.x - 30.0f) < 0.1f);
        flight.cruiseSpeed = 0.0f;
        run(5.0, false);
        scene.Add<Game::LandingGearComponent>(gear) = kept;
        scene.Get<TransformComponent>(ship).position.z = 0.0;
        scene.Get<TransformComponent>(ship).position.x = 0.0; // de retour au-dessus du sol

        // Descendu jusque sur le ventre : le train sort seul et le remet sur ses roues, sans le lancer en l'air.
        scene.Get<TransformComponent>(ship).position.y = 1.0;
        scene.Get<ShipComponent>(ship).velocity = {0.0f, -5.0f, 0.0f};
        run(3.0, false);
        CHECK(!train.raised && train.progress == 0.0f && !train.lifting && wheelsStop());
        CHECK(height() > 1.99 && height() < 2.2);
        CHECK(std::abs(scene.Get<TransformComponent>(lever).rotation.x) < 1.0e-3f);

        // Fin du jeu en vol, train rentré : roues et levier comme dans l'éditeur.
        scene.Get<TransformComponent>(ship).position.y = 20.0;
        run(0.2, false);
        run(2.5, true);
        CHECK(!wheelsStop());
        simulation.Stop();
        CHECK(wheelsStop() && std::abs(scene.Get<TransformComponent>(lever).rotation.x) < 1.0e-3f);
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Vaisseau sur pattes, plancher à 3 m du sol percé d'un puits de 2 m où passe la plateforme.
    struct LiftScene
    {
        Entity ship, lift, platform, hatch, seat;
    };
    LiftScene AddLiftShip(Scene& scene, double height) {
        LiftScene out;
        out.ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(out.ship).position = {0.0, height, 0.0};
        scene.Add<ShipComponent>(out.ship);
        const auto box = [&](Math::Vector3d position, Math::Vector3f size) {
            const Entity part = scene.CreateEntity("Coque", out.ship);
            scene.Get<TransformComponent>(part).position = position;
            scene.Add<ColliderComponent>(part).size = size;
        };
        box({0.0, -0.2, -3.0}, {8.0f, 0.4f, 4.0f}); // plancher, autour du puits
        box({0.0, -0.2, 3.0}, {8.0f, 0.4f, 4.0f});
        box({-2.5, -0.2, 0.0}, {3.0f, 0.4f, 2.0f});
        box({2.5, -0.2, 0.0}, {3.0f, 0.4f, 2.0f});
        for (const double x : {-3.8, 3.8}) {
            box({x, -1.5, -4.8}, {0.4f, 3.0f, 0.4f}); // pattes
            box({x, -1.5, 4.8}, {0.4f, 3.0f, 0.4f});
        }
        out.lift = scene.CreateEntity("Ascenseur", out.ship);
        scene.Add<Game::LiftComponent>(out.lift);
        out.platform = scene.CreateEntity("Plateforme", out.lift);
        ColliderComponent& plate = scene.Add<ColliderComponent>(out.platform);
        plate.size = {2.0f, 0.2f, 2.0f};
        plate.center = {0.0f, -0.1f, 0.0f};
        plate.movable = true;
        out.hatch = scene.CreateEntity("Trappe", out.lift);
        scene.Get<TransformComponent>(out.hatch).position = {-1.0, -0.4, 0.0};
        scene.Add<Game::LiftHatchComponent>(out.hatch).angle = -90.0f;
        ColliderComponent& panel = scene.Add<ColliderComponent>(out.hatch);
        panel.size = {1.0f, 0.05f, 2.0f};
        panel.center = {0.5f, 0.0f, 0.0f};
        panel.movable = true;
        out.seat = scene.CreateEntity("Poste", out.ship);
        scene.Get<TransformComponent>(out.seat).position = {0.0, 0.5, -4.0};
        scene.Add<SeatComponent>(out.seat).pilot = true;
        return out;
    }

    Entity AddLiftWalker(Scene& scene, const char* name, Math::Vector3d position) {
        const Entity walker = scene.CreateEntity(name);
        scene.Get<TransformComponent>(walker).position = position;
        scene.Add<CharacterComponent>(walker).player = true;
        return walker;
    }

    // Ascenseur : appelé d'en bas, il descend jusqu'au sol, porte deux joueurs à bord et les redescend ; il ne descend
    // ni en vol, ni avec un pilote, ni sur quelqu'un.
    bool Lift() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        const InputActionId interact = simulation.GetActions().GetId(CharacterActions::Interact);
        Scene& scene = simulation.GetScene();
        const Entity floor = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(floor).position = {0.0, -0.5, 0.0};
        scene.Get<TransformComponent>(floor).scale = {200.0f, 1.0f, 200.0f};
        scene.Add<ColliderComponent>(floor);
        const LiftScene parts = AddLiftShip(scene, 3.05);
        const Entity hero = AddLiftWalker(scene, "Joueur", {0.0, 0.0, 3.0});
        const Entity friendly = AddLiftWalker(scene, "Ami", {0.5, 0.0, 3.4});
        const Game::LiftComponent& lift = scene.Get<Game::LiftComponent>(parts.lift);

        const auto run = [&](double seconds, Entity player = NullEntity, bool press = false, Math::Vector3f move = {}) {
            for (double time = 0.0; time < seconds; time += SimulationClock::StepSeconds) {
                PlayerCommand command;
                command.move = move;
                if (std::exchange(press, false)) {
                    command.pressed.set(interact);
                }
                if (player != NullEntity) {
                    simulation.SetPlayerCommand(player, command);
                }
                simulation.Step(SimulationClock::StepSeconds);
            }
        };
        const auto height = [&](Entity walker) { return scene.GetWorldPosition(walker).offset.y; };
        simulation.Start();
        run(1.0);
        CHECK(scene.Get<ShipComponent>(parts.ship).grounded);
        CHECK(std::abs(scene.Get<TransformComponent>(parts.ship).position.y - 3.0) < 0.05);
        CHECK(Game::Lifts::GetPrompt(scene, hero) == Game::Lifts::Prompt::Call);
        run(1.0, hero, true);
        CHECK(lift.lowered && lift.drop > 0.3f && lift.drop < 1.2f);
        CHECK(scene.GetShip(hero) == NullEntity); // pas de téléportation
        run(4.0);
        CHECK(lift.arrived && std::abs(lift.drop - 2.8f) < 0.05f); // la plateforme, épaisse de 0,2 m, touche le sol
        CHECK(std::abs(scene.Get<TransformComponent>(parts.ship).position.y - 3.0) < 0.05); // elle ne soulève pas le vaisseau
        CHECK(std::abs(scene.Get<Game::LiftHatchComponent>(parts.hatch).turned + 90.0f) < 0.01f);
        CHECK(Game::Lifts::GetPrompt(scene, hero) == Game::Lifts::Prompt::StepOn);

        run(1.4, hero, false, {0.0f, 0.0f, -1.0f});
        run(1.4, friendly, false, {0.0f, 0.0f, -1.0f});
        run(0.3);
        CHECK(scene.GetShip(hero) == parts.ship && scene.GetShip(friendly) == parts.ship);
        CHECK(Game::Lifts::GetPrompt(scene, friendly) == Game::Lifts::Prompt::GoUp);
        run(1.5, friendly, true);
        // En route : portés, pas laissés en l'air ni traversés.
        for (const Entity walker : {hero, friendly}) {
            CHECK(std::abs(height(walker) - (scene.GetWorldPosition(parts.lift).offset.y - lift.drop)) < 0.06);
        }
        run(3.0);
        CHECK(lift.drop == 0.0f && scene.Get<Game::LiftHatchComponent>(parts.hatch).turned == 0.0f);
        CHECK(scene.GetShip(hero) == parts.ship && scene.GetShip(friendly) == parts.ship);
        CHECK(std::abs(height(hero) - 3.0) < 0.05 && std::abs(height(friendly) - 3.0) < 0.05);

        // L'ami quitte la plateforme ; le joueur descend, en marchant vers le bord : il ne tombe pas à travers.
        run(1.0, friendly, false, {0.0f, 0.0f, 1.0f});
        run(4.5, hero, true);
        CHECK(lift.arrived && std::abs(height(hero) - 0.2) < 0.06);
        run(1.5, hero, false, {0.0f, 0.0f, 1.0f});
        CHECK(scene.GetShip(hero) == NullEntity && height(hero) < 0.05 && scene.GetShip(friendly) == parts.ship);
        // D'en haut, l'ami la rappelle ; puis il prend les commandes.
        CHECK(Game::Lifts::GetPrompt(scene, friendly) == Game::Lifts::Prompt::Call);
        run(5.0, friendly, true);
        CHECK(!lift.lowered && lift.drop == 0.0f);
        run(1.0, hero, true);
        CHECK(lift.drop > 0.0f);
        CHECK(Seats::Sit(scene, friendly, parts.seat));
        run(4.0);
        CHECK(!lift.lowered && lift.drop == 0.0f); // remonté seul
        CHECK(Game::Lifts::GetPrompt(scene, hero) == Game::Lifts::Prompt::Locked);
        run(0.5, hero, true);
        CHECK(!lift.lowered && !Game::GetPlayerState(scene, hero).notices.empty());
        Seats::StandUp(scene, friendly);

        // Quelqu'un dessous : elle s'arrête au-dessus de sa tête, puis finit quand il s'écarte.
        run(1.5, hero, false, {0.0f, 0.0f, -1.0f});
        run(4.0, hero, true);
        CHECK(lift.lowered && !lift.arrived && lift.drop > 0.3f && lift.drop < 1.3f && height(hero) > -0.05);
        run(2.0, hero, false, {0.0f, 0.0f, 1.0f});
        run(3.0);
        CHECK(lift.arrived);

        // En vol, elle remonte.
        scene.Get<TransformComponent>(parts.ship).position.y = 60.0;
        scene.Get<ShipComponent>(parts.ship).fallsWithoutPilot = false;
        scene.Get<ShipComponent>(parts.ship).velocity = {0.0f, 0.5f, 0.0f};
        run(5.0);
        CHECK(!lift.lowered && lift.drop == 0.0f);
        simulation.Stop();
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Vaisseau posé sur une pente de 8° : la plateforme s'arrête au premier contact, et on monte quand même à bord.
    bool LiftOnSlope() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        const InputActionId interact = simulation.GetActions().GetId(CharacterActions::Interact);
        Scene& scene = simulation.GetScene();
        const Entity floor = scene.CreateEntity("Pente");
        const Math::Quaternionf tilt = Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, 8.0f * 3.14159265f / 180.0f);
        scene.Get<TransformComponent>(floor).rotation = tilt;
        scene.Get<TransformComponent>(floor).position = Math::Vector3d(tilt.Rotate(Math::Vector3f{0.0f, -0.5f, 0.0f}));
        scene.Get<TransformComponent>(floor).scale = {200.0f, 1.0f, 200.0f};
        scene.Add<ColliderComponent>(floor);
        const LiftScene parts = AddLiftShip(scene, 3.9);
        Entity hero = NullEntity;
        const auto run = [&](double seconds, bool press = false, Math::Vector3f move = {}) {
            for (double time = 0.0; time < seconds; time += SimulationClock::StepSeconds) {
                PlayerCommand command;
                command.move = move;
                if (std::exchange(press, false)) {
                    command.pressed.set(interact);
                }
                if (hero != NullEntity) {
                    simulation.SetPlayerCommand(hero, command);
                }
                simulation.Step(SimulationClock::StepSeconds);
            }
        };
        simulation.Start();
        run(3.0);
        const Game::LiftComponent& lift = scene.Get<Game::LiftComponent>(parts.lift);
        CHECK(scene.Get<ShipComponent>(parts.ship).grounded);
        // Une caisse oubliée dessous : la plateforme s'arrête dessus (le vaisseau, lui, ne bute pas sur les objets).
        const Entity crate = scene.CreateEntity("Caisse");
        scene.Get<TransformComponent>(crate).position = {0.0, 0.16, -0.5};
        ColliderComponent& box = scene.Add<ColliderComponent>(crate);
        box.size = {1.0f, 0.15f, 0.6f};
        box.simulatePhysics = true;
        hero = AddLiftWalker(scene, "Joueur", {-0.4, -0.2, 3.0});
        run(0.2);
        run(5.0, true);
        CHECK(lift.arrived && lift.drop > 2.0f && lift.drop < 2.75f); // la caisse l'arrête avant le sol
        run(1.6, false, {0.0f, 0.0f, -1.0f});
        CHECK(scene.GetShip(hero) == parts.ship);
        run(5.0, true);
        CHECK(lift.drop == 0.0f && scene.GetShip(hero) == parts.ship);
        CHECK(std::abs(scene.Get<TransformComponent>(hero).position.y) < 0.05);
        simulation.Stop();
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Pistolet à pied : 1 le sort (dessiné, armed à 1 sur le graphe), un clic tire un coup vers le centre de la vue
    // (fire à 1 ce pas seulement).
    bool HandWeapon() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        auto graph = ParseAnimationGraph(R"({"parameters": {"armed": 0, "aiming": 0, "fire": 0}, "states": [{"name": "A", "animation": "a"}]})");
        CHECK(graph.has_value());
        Scene& scene = simulation.GetScene();
        const Entity hero = scene.CreateEntity("Héros");
        scene.Add<CharacterComponent>(hero);
        scene.Add<AnimatorComponent>(hero, AnimatorComponent{.graph = "perso.fluxanim"});
        const Entity gun = scene.CreateEntity("Pistolet", hero);
        scene.Get<TransformComponent>(gun).position = {0.3, 1.4, -0.4};
        scene.Add<ModelComponent>(gun).model = "pistolet.glb";
        scene.Add<Game::HandWeaponComponent>(gun);
        simulation.Start();
        simulation.GetAnimations().SetGraph("perso.fluxanim", std::move(*graph)); // après Start, qui vide la bibliothèque
        const Game::HandWeapons::Actions& actions = state->handWeapons;
        CHECK(actions.draw != NoInputAction && actions.fire != NoInputAction && actions.aim != NoInputAction);

        const auto step = [&](std::initializer_list<InputActionId> pressed, std::initializer_list<InputActionId> held = {}) {
            PlayerCommand command;
            command.viewPosition = Math::WorldPosition{};
            command.viewPosition += Math::Vector3d{0.0, 1.6, 0.0};
            command.viewForward = {0.0f, 0.0f, -1.0f};
            for (const InputActionId action : pressed) {
                command.pressed.set(action);
                command.held.set(action);
            }
            for (const InputActionId action : held) {
                command.held.set(action);
            }
            simulation.SetLocalCommand(command);
            simulation.Step(SimulationClock::StepSeconds);
        };
        const AnimationGraph& read = *simulation.GetAnimations().GetGraph("perso.fluxanim");
        const auto parameter = [&](std::string_view name) {
            return scene.Get<AnimatorComponent>(hero).parameters[static_cast<std::size_t>(read.FindParameter(name))];
        };
        step({});
        CHECK(!scene.Get<ModelComponent>(gun).visible && parameter("armed") == 0.0f); // rangé au départ
        CHECK(simulation.GetPlayer() == hero);
        step({actions.fire});
        CHECK(simulation.GetProjectiles().empty()); // rangé : ne tire pas
        step({actions.draw});
        CHECK(scene.Get<ModelComponent>(gun).visible && parameter("armed") == 1.0f);
        step({actions.fire}, {actions.aim});
        CHECK(simulation.GetProjectiles().size() == 1 && parameter("fire") == 1.0f && parameter("aiming") == 1.0f);
        CHECK(scene.Get<Game::HandWeaponComponent>(gun).unheardShots == 1); // à faire entendre par l'affichage
        const Projectile& shot = simulation.GetProjectiles().front();
        CHECK(shot.ship == hero && shot.velocity.z < 0.0f && shot.velocity.y > 0.0f); // vers le point visé, plus haut
        step({actions.fire}); // trop tôt après le premier (4 coups par seconde)
        CHECK(simulation.GetProjectiles().size() == 1 && parameter("fire") == 0.0f && parameter("aiming") == 0.0f);
        // Fin du jeu : de nouveau visible, comme posé dans l'éditeur.
        simulation.Stop();
        CHECK(scene.Get<ModelComponent>(gun).visible && scene.Get<Game::HandWeaponComponent>(gun).unheardShots == 0);
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // La partie que lance « Nouvelle partie » : elle commence à pied dans la citadelle, sur Sol, près du donneur du combat au
    // sol (pas un joueur : il reste quand le serveur retire les personnages posés) ; les trois autres sont à la station.
    bool StartupScene() {
        const auto project = ProjectFile::Load(std::filesystem::path(FLUX_GAME_ASSETS).parent_path() / "Game.fluxproject");
        CHECK(project.has_value());
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        simulation.SetProject(*project);
        Scene& scene = simulation.GetScene();
        // Le projet démarre sur le menu principal ; « Nouvelle partie » mène à Partie.
        CHECK(project->startupScene == std::filesystem::path("scenes") / "Menu.scene.json");
        CHECK(SceneSerializer::Load(scene, simulation.GetComponents(), project->assetsDirectory / "scenes" / "Partie.scene.json",
                                    simulation.GetPrefabReader()));

        Entity point = NullEntity;
        for (const auto [entity, spawn] : scene.GetRegistry().view<const Game::SpawnPointComponent>().each()) {
            point = entity;
        }
        CHECK(point != NullEntity);
        // Une mission de chaque sorte, chacune possible : les pirates (prefab armé) apparaissent, la planète existe.
        int givers = 0;
        int near = 0;
        std::vector<Entity> destroyers;
        Entity raiders = NullEntity;
        for (const auto [giver, mission, character] :
             scene.GetRegistry().view<const Game::MissionGiverComponent, const CharacterComponent>().each()) {
            ++givers;
            CHECK(!character.player);
            const Entity station = scene.GetShip(giver);
            if (scene.GetParent(giver) == scene.GetParent(point)) {
                ++near;
                CHECK(station == NullEntity && !mission.mission.empty());
                CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(point), scene.GetWorldPosition(giver))) < 45.0);
            } else {
                CHECK(station != NullEntity && scene.Get<NameComponent>(station).name == "Station orbitale");
            }
            CHECK(Game::Missions::LoadGraph(simulation, giver).has_value()); // le lieu des pillards existe
            if (mission.kind == Game::MissionKind::Deliver) {
                CHECK(Game::Missions::FindPlanet(scene, mission.destination) != NullEntity);
            } else if (mission.mission.empty() && mission.kind == Game::MissionKind::Destroy) {
                destroyers.push_back(giver);
            }
        }
        CHECK(givers == 4 && near == 1 && destroyers.size() == 1);
        // Joueur, apparition et Manta au sol de Sol, sur la citadelle (à la racine : la physique les y fait marcher et se poser).
        const Entity sol = Game::Missions::FindPlanet(scene, "Sol");
        CHECK(sol != NullEntity && scene.GetParent(point) == NullEntity);
        Entity manta = NullEntity;
        for (const auto [entity, name, ship] : scene.GetRegistry().view<const NameComponent, const ShipComponent>().each()) {
            manta = name.name == "Manta" ? entity : manta;
        }
        CHECK(manta != NullEntity && scene.GetParent(manta) == NullEntity);
        CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(point), scene.GetWorldPosition(manta))) < 200.0);
        const PlanetComponent& body = scene.Get<PlanetComponent>(sol);
        const double altitude = Math::Length(Math::Delta(scene.GetWorldPosition(sol), scene.GetWorldPosition(point))) - body.radius;
        CHECK(std::abs(altitude) < body.relief);
        // Pillards : des personnages non joueurs, menés par l'IA à pied, avec des points de vie.
        raiders = SceneSerializer::Instantiate(scene, simulation.GetComponents(), "Prefabs/Pillard.prefab.json",
                                               simulation.GetPrefabReader()).value_or(NullEntity);
        CHECK(raiders != NullEntity);
        CHECK(scene.TryGet<Game::RaiderComponent>(raiders) && scene.TryGet<Game::HealthComponent>(raiders));
        CHECK(!scene.Get<CharacterComponent>(raiders).player);
        // Le joueur du solo a son pistolet (combat à pied).
        int pistols = 0;
        for (const auto [gun, weapon] : scene.GetRegistry().view<const Game::HandWeaponComponent>().each()) {
            pistols += scene.TryGet<CharacterComponent>(scene.GetParent(gun)) && scene.Get<CharacterComponent>(scene.GetParent(gun)).player;
        }
        CHECK(pistols == 1);
        const Entity station = Game::Missions::GetStation(scene, destroyers.front());
        const auto pirates = Game::Missions::SpawnEnemies(scene, simulation.GetComponents(), simulation.GetPrefabReader(), station,
                                                          {.prefab = scene.Get<Game::MissionGiverComponent>(destroyers.front()).enemyPrefab});
        CHECK(pirates.has_value() && !pirates->empty());
        for (const Entity pirate : *pirates) {
            bool armed = false;
            scene.ForEachChild(pirate, [&](Entity child) { armed = armed || scene.TryGet<Game::HardpointComponent>(child); });
            CHECK(armed && scene.Get<Game::HealthComponent>(pirate).health == 500.0f);
            CHECK(scene.Get<Game::CombatAIComponent>(pirate).fleeHealth == 0.0f); // se bat jusqu'au bout (Bruno)
        }
        // Le terminal du hangar sert le vaisseau garé : aucun au départ, le Manta une fois rentré à la station.
        int terminals = 0;
        for (const auto [terminal, component] : scene.GetRegistry().view<const Game::TerminalComponent>().each()) {
            ++terminals;
            CHECK(Game::Terminals::FindShip(scene, terminal) == NullEntity);
            scene.GetRegistry().remove<SectorComponent>(manta);
            scene.SetParent(manta, scene.GetShip(terminal));
            scene.Get<TransformComponent>(manta).position = {10.4, 1.3, 78.6};
            const Entity ship = Game::Terminals::FindShip(scene, terminal);
            CHECK(ship != NullEntity && scene.Get<NameComponent>(ship).name == "Manta");
        }
        CHECK(terminals == 1);
        Game::SpawnPoints::RemovePlacedPlayers(scene);
        CHECK(scene.GetRegistry().view<const Game::MissionGiverComponent>().size() == 4);
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Mission accomplie : la récompense du donneur va au portefeuille du joueur, créé à la première.
    bool MissionReward() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity station = scene.CreateEntity("Station");
        scene.Add<ShipComponent>(station, ShipComponent{.maxSpeed = 0.0f, .fallsWithoutPilot = false});
        const Entity giver = scene.CreateEntity("Donneur", station);
        scene.Add<Game::MissionGiverComponent>(giver, Game::MissionGiverComponent{.enemyCount = 2, .reward = 1500, .distance = 5000.0f});
        const Entity player = scene.CreateEntity("Joueur", station);
        scene.Add<CharacterComponent>(player);
        CHECK(Game::Wallet::GetCredits(scene, player) == 0 && !scene.TryGet<Game::WalletComponent>(player));

        simulation.Start();
        CHECK(Game::Missions::Accept(simulation, player, giver));
        const std::vector<Entity> enemies = Game::GetPlayerState(scene, player).missions.GetTracked()->groups.front().members;
        CHECK(enemies.size() == 2);
        scene.DestroyEntity(enemies[0]);
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(Game::Wallet::GetCredits(scene, player) == 0); // un ennemi reste
        scene.DestroyEntity(enemies[1]);
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(Game::Wallet::GetCredits(scene, player) == 1500);
        const Game::MissionState& missions = Game::GetPlayerState(scene, player).missions;
        CHECK(!missions.GetTracked() && missions.message.find("1\u00a0500\u00a0cr") != std::string::npos);

        // Le solde ne passe ni sous 0 ni au-delà d'un int32.
        CHECK(Game::Wallet::Add(scene, player, -5000) == 0);
        CHECK(Game::Wallet::Add(scene, player, 2'000'000'000) == 2'000'000'000);
        CHECK(Game::Wallet::Add(scene, player, 2'000'000'000) == std::numeric_limits<std::int32_t>::max());
        CHECK(Game::Wallet::Format(0) == "0\u00a0cr" && Game::Wallet::Format(999) == "999\u00a0cr"
              && Game::Wallet::Format(1234567) == "1\u00a0234\u00a0567\u00a0cr");
        simulation.Stop();
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Attributs : la moyenne ne change rien, l'agilité accélère la course, la force élève le saut, l'endurance l'allonge ;
    // à bout de souffle, le personnage marche puis recourt.
    bool CharacterAttributes() {
        CHECK(Game::Attributes::GetFactor(5.0f) == 1.0f);
        CHECK(std::abs(Game::Attributes::GetFactor(10.0f) - 1.2f) < 1.0e-5f && Game::Attributes::GetFactor(50.0f) == Game::Attributes::GetFactor(10.0f));

        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity ground = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(ground).position = {0.0, -0.5, 0.0};
        scene.Add<ColliderComponent>(ground, ColliderComponent{.size = {1000.0f, 1.0f, 1000.0f}});
        const auto add = [&](const char* name, double z) {
            const Entity entity = scene.CreateEntity(name);
            scene.Get<TransformComponent>(entity).position = {0.0, 0.0, z};
            scene.Add<CharacterComponent>(entity);
            return entity;
        };
        const Entity plain = add("Moyen", 0.0); // sans composant : reçoit les notes moyennes
        const Entity athlete = add("Athlète", 10.0);
        scene.Add<Game::AttributesComponent>(athlete, Game::AttributesComponent{.strength = 10.0f, .agility = 10.0f, .endurance = 10.0f});
        simulation.Start();

        const std::array<Entity, 2> players{plain, athlete};
        const InputActionId run = simulation.GetActions().GetId(CharacterActions::Run);
        const InputActionId jump = simulation.GetActions().GetId(CharacterActions::Jump);
        const auto step = [&](double seconds, bool running, bool jumping = false) {
            for (int i = 0; i < static_cast<int>(std::lround(seconds / SimulationClock::StepSeconds)); ++i) {
                PlayerCommand command;
                command.move = running ? Math::Vector3f{1.0f, 0.0f, 0.0f} : Math::Vector3f{};
                command.held[run] = running;
                command.pressed[jump] = jumping && i == 0;
                simulation.SetLocalCommand(command);
                for (const Entity player : players) {
                    simulation.SetPlayerCommand(player, command);
                }
                simulation.Step(SimulationClock::StepSeconds);
            }
        };
        const auto speed = [&](Entity entity) { return scene.Get<CharacterComponent>(entity).groundSpeed; };
        const auto breath = [&](Entity entity) { return scene.Get<Game::AttributesComponent>(entity).breath; };

        step(1.0, false);
        CHECK(breath(plain) == 1.0f);
        // Haut du saut : mesuré à chaque pas.
        std::array<double, 2> top{};
        step(SimulationClock::StepSeconds, false, true);
        for (int i = 0; i < 60; ++i) {
            step(SimulationClock::StepSeconds, false);
            for (std::size_t p = 0; p < players.size(); ++p) {
                top[p] = std::max(top[p], scene.Get<TransformComponent>(players[p]).position.y);
            }
        }
        CHECK(top[0] > 0.8 && std::abs(top[1] / top[0] - 1.2) < 0.06);

        step(1.0, false);
        step(10.0, true);
        CHECK(std::abs(speed(plain) - 5.0f) < 0.1f && std::abs(speed(athlete) - 6.0f) < 0.1f);
        CHECK(breath(plain) < 0.75f && breath(athlete) > breath(plain));
        step(23.0, true);
        CHECK(std::abs(speed(plain) - 2.0f) < 0.1f && std::abs(speed(athlete) - 6.0f) < 0.1f); // à bout, pas l'athlète
        CHECK(!scene.Get<CharacterComponent>(plain).canRun);
        step(4.0, false);
        step(1.0, true);
        CHECK(std::abs(speed(plain) - 5.0f) < 0.1f); // souffle repris

        simulation.Stop();
        CHECK(scene.Get<CharacterComponent>(athlete).runFactor == 1.0f && scene.Get<CharacterComponent>(plain).canRun);
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Vaisseau d'un joueur à 0 : pas détruit, remorqué sur le quai libre de la station, réparé ; le joueur à bord
    // perd sa mission, sans rien payer.
    bool TowWreck() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity station = scene.CreateEntity("Station");
        scene.Add<ShipComponent>(station, ShipComponent{.maxSpeed = 0.0f, .fallsWithoutPilot = false});
        const Entity dock = scene.CreateEntity("Quai", station);
        scene.Get<TransformComponent>(dock).position = {0.0, 2.0, 50.0};
        scene.Add<Game::DockComponent>(dock);
        const Entity giver = scene.CreateEntity("Donneur", station);
        scene.Add<Game::MissionGiverComponent>(giver, Game::MissionGiverComponent{.enemyCount = 1, .distance = 5000.0f});
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {3000.0, 0.0, 0.0};
        scene.Add<ShipComponent>(ship, ShipComponent{.velocity = {50.0f, 0.0f, 0.0f}});
        scene.Add<Game::HealthComponent>(ship, Game::HealthComponent{.health = 400.0f}); // scène d'avant maxHealth
        const Entity player = scene.CreateEntity("Joueur", ship);
        scene.Add<CharacterComponent>(player);
        simulation.Start();
        simulation.Step(SimulationClock::StepSeconds);
        Game::Wallet::Add(scene, player, 3000);
        CHECK(Game::Missions::Accept(simulation, player, giver));
        const Entity enemy = Game::GetPlayerState(scene, player).missions.GetTracked()->groups.front().members.front();

        // Premier coup : les points de vie du début deviennent le maximum.
        const std::array<ProjectileHit, 1> graze{ProjectileHit{.entity = ship, .damage = 100.0f}};
        std::vector<Entity> wrecked;
        Game::Weapons::ApplyHits(scene, graze, simulation.GetPlayers(), nullptr, &wrecked);
        const Game::HealthComponent& health = scene.Get<Game::HealthComponent>(ship);
        CHECK(health.health == 300.0f && health.maxHealth == 400.0f && wrecked.empty());
        const std::array<ProjectileHit, 2> kill{ProjectileHit{.entity = ship, .damage = 500.0f}, ProjectileHit{.entity = ship, .damage = 5.0f}};
        Game::Weapons::ApplyHits(scene, kill, simulation.GetPlayers(), nullptr, &wrecked);
        CHECK(scene.IsValid(ship) && wrecked.size() == 1 && wrecked.front() == ship); // une fois

        Game::Rescue::Tow(simulation, wrecked);
        CHECK(scene.GetParent(ship) == station && Game::Docking::IsDocked(scene, ship));
        CHECK(scene.Get<Game::HealthComponent>(ship).health == 400.0f);
        CHECK(Math::Length(scene.Get<ShipComponent>(ship).velocity) == 0.0f);
        CHECK(Game::Wallet::GetCredits(scene, player) == 3000);
        CHECK(!Game::GetPlayerState(scene, player).missions.GetTracked() && !scene.IsValid(enemy));
        // Sans un crédit, il est remorqué aussi.
        Game::Wallet::Add(scene, player, -3000);
        scene.Get<Game::HealthComponent>(ship).health = 0.0f;
        Game::Rescue::Tow(simulation, wrecked);
        CHECK(scene.Get<Game::HealthComponent>(ship).health == 400.0f);
        CHECK(Game::Wallet::GetCredits(scene, player) == 0);
        simulation.Stop();
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Reconnaissance : accomplie à moins du rayon d'arrivée du point. Livraison : posé sur la planète nommée.
    bool OtherMissions() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity station = scene.CreateEntity("Station");
        scene.Add<ShipComponent>(station, ShipComponent{.maxSpeed = 0.0f, .fallsWithoutPilot = false});
        const Entity scout = scene.CreateEntity("Officier", station);
        scene.Add<Game::MissionGiverComponent>(scout, Game::MissionGiverComponent{.kind = Game::MissionKind::Reach, .reward = 700,
                                                                                  .distance = 8000.0f, .arrival = 500.0f});
        const Entity player = scene.CreateEntity("Joueur", station);
        scene.Add<CharacterComponent>(player);
        simulation.Start();
        CHECK(Game::Missions::Accept(simulation, player, scout));
        CHECK(Game::GetPlayerState(scene, player).missions.GetTracked()->groups.empty()); // personne à abattre
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(Game::GetPlayerState(scene, player).missions.GetTracked() != nullptr);
        // Le personnage à la racine, à 400 m du point : arrivé.
        scene.SetParent(player, NullEntity);
        Math::WorldPosition there = Game::Missions::GetPointAhead(scene, station, 8000.0f);
        there += Math::Vector3d{400.0, 0.0, 0.0};
        scene.Get<TransformComponent>(player).position = there.offset;
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(!Game::GetPlayerState(scene, player).missions.GetTracked() && Game::Wallet::GetCredits(scene, player) == 700);
        simulation.Stop();

        // Livraison : planète introuvable, mission refusée ; trouvée, il faut s'y poser.
        const Entity courier = scene.CreateEntity("Intendante", station);
        scene.Add<Game::MissionGiverComponent>(courier, Game::MissionGiverComponent{.kind = Game::MissionKind::Deliver, .destination = "Sol"});
        CHECK(!Game::Missions::Accept(simulation, player, courier));
        const Entity sol = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(sol).position = {0.0, -50000.0, 0.0};
        scene.Add<PlanetComponent>(sol, PlanetComponent{.radius = 20000.0f, .relief = 500.0f});
        CHECK(Game::Missions::FindPlanet(scene, "Sol") == sol);
        const Math::WorldPosition objective = Game::Missions::GetApproach(scene, sol, station);
        CHECK(std::abs(Math::Length(Math::Delta(scene.GetWorldPosition(sol), objective)) - 35500.0) < 1.0); // au-dessus, vers la station
        // La marque de l'objectif est au sol, juste dessous.
        const Math::WorldPosition landing = Game::Missions::GetLandingPoint(scene, sol, station);
        const Math::Vector3d fromCenter = Math::Delta(scene.GetWorldPosition(sol), landing);
        CHECK(std::abs(Math::Length(fromCenter) - 20000.0) <= 500.0);
        CHECK(Math::Length(Math::Cross(Math::Normalize(fromCenter), Math::Normalize(Math::Delta(landing, objective)))) < 1.0e-6);
        scene.Get<TransformComponent>(player).position = {0.0, -50000.0 + 21100.0, 0.0};
        CHECK(!Game::Missions::HasLanded(scene, player, sol)); // à plus de 500 m au-dessus des plus hautes montagnes
        scene.Get<TransformComponent>(player).position = {0.0, -50000.0 + 20300.0, 0.0};
        CHECK(Game::Missions::HasLanded(scene, player, sol)); // à pied, au sol
        // Dans un vaisseau : seulement posé.
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {0.0, -50000.0 + 20300.0, 0.0};
        scene.Add<ShipComponent>(ship);
        scene.SetParent(player, ship);
        scene.Get<TransformComponent>(player).position = {};
        CHECK(!Game::Missions::HasLanded(scene, player, sol));
        scene.Get<ShipComponent>(ship).grounded = true;
        CHECK(Game::Missions::HasLanded(scene, player, sol));
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Apparence envoyée par le client : bornée par le serveur. Scène de création : ses zones du visage sont posées sur
    // la tête du personnage et ouvrent une fenêtre.
    bool CharacterAppearance() {
        CHECK(Game::Appearance::Sanitize("Nez long=0.5\nMenton=3\nJoues=-7\n=1\nRien\nFaux=abc\n") ==
              "Nez long=0.5\nMenton=1\nJoues=-1");
        std::string many;
        for (int i = 0; i < 100; ++i) {
            many += std::format("F{}=0.1\n", i);
        }
        CHECK(ParseMorphWeights(Game::Appearance::Sanitize(many)).size() == Game::Appearance::MaxShapes);
        CHECK(Game::Appearance::Sanitize(std::string(Game::Appearance::MaxNameLength + 1, 'a') + "=1").empty());

        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity empty = scene.CreateEntity("Sans modèle");
        CHECK(!Game::Appearance::Apply(scene, empty, "Nez long=1"));
        CHECK(SceneSerializer::Load(scene, simulation.GetComponents(),
                                    std::filesystem::path(FLUX_GAME_ASSETS) / "scenes" / "CharacterCreation.scene.json",
                                    simulation.GetPrefabReader()));
        int zones = 0;
        Entity character = NullEntity;
        for (const auto [zone, face, bone] : scene.GetRegistry().view<const Game::FaceZoneComponent, const BoneAttachmentComponent>().each()) {
            ++zones;
            CHECK(face.window.starts_with("Zone ") && face.radius > 0.0f);
            CHECK(bone.bone == "mixamorig:Head");
            CHECK(character == NullEntity || character == scene.GetParent(zone));
            character = scene.GetParent(zone);
        }
        CHECK(zones == 9 && character != NullEntity);
        CHECK(Game::Appearance::Apply(scene, character, "Nez long=2"));
        CHECK(scene.Get<ModelComponent>(character).morphs == "Nez long=1");
        Game::UnregisterSimulation(simulation);
        return true;
    }
}

namespace {
    // Tourelle : vitesse fixe, canons levés par-dessus la coque, tir retenu tant qu'une partie du vaisseau est devant.
    bool RunTurretTests() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity ship = scene.CreateEntity("Vaisseau");
        ShipComponent& flight = scene.Add<ShipComponent>(ship);
        flight.fallsWithoutPilot = false;
        const Entity hull = scene.CreateEntity("Coque", ship);
        scene.Add<ColliderComponent>(hull).size = {8.0f, 2.0f, 20.0f}; // dessus à y = 1
        const Entity tower = scene.CreateEntity("Tour", ship); // derrière la tourelle : de y = 1 à 9, de z = 2 à 4
        scene.Get<TransformComponent>(tower).position = {0.0, 5.0, 3.0};
        scene.Add<ColliderComponent>(tower).size = {4.0f, 8.0f, 2.0f};
        const Entity mount = scene.CreateEntity("Tourelle", ship);
        scene.Get<TransformComponent>(mount).position = {0.0, 1.0, -2.0};
        scene.Add<Game::TurretComponent>(mount);
        ColliderComponent& body = scene.Add<ColliderComponent>(mount); // la sienne ne la gêne pas
        body.shape = ColliderShape::Sphere;
        body.radius = 1.2f;
        const Entity base = scene.CreateEntity("Socle", mount);
        const Entity hardpoint = scene.CreateEntity("Canons", base);
        scene.Get<TransformComponent>(hardpoint).position = {0.0, 1.0, 0.0};
        scene.Add<Game::HardpointComponent>(hardpoint);
        for (const double x : {-0.5, 0.5}) {
            const Entity gun = scene.CreateEntity("Canon", hardpoint);
            scene.Get<TransformComponent>(gun).position.x = x;
            scene.Add<Game::WeaponComponent>(gun).muzzle = 5.0f;
        }
        const Entity seat = scene.CreateEntity("Poste", ship);
        scene.Get<TransformComponent>(seat).position = {0.0, 3.0, -8.0};
        scene.Add<SeatComponent>(seat).pilot = true;
        const Entity pilot = scene.CreateEntity("Pilote", ship);
        scene.Add<CharacterComponent>(pilot).player = true;
        CHECK(Seats::Sit(scene, pilot, seat));
        const Entity target = scene.CreateEntity("Cible");
        scene.Add<Game::HealthComponent>(target).health = 1.0e9f;
        simulation.Start();
        const auto& turret = scene.Get<Game::TurretComponent>(mount);

        std::size_t shots = 0;
        float fastest = 0.0f;
        bool trigger = true; // clic tenu
        // Armes activées et cible verrouillée au premier pas (touche 1), puis suivie : le regard du pilote reste sur elle.
        const auto run = [&](double seconds, bool fire) {
            shots = 0;
            for (double time = 0.0; time < seconds; time += SimulationClock::StepSeconds) {
                PlayerCommand command;
                command.viewPosition = scene.GetWorldPosition(seat);
                command.viewForward = Math::Vector3f(Math::Normalize(Math::Delta(command.viewPosition, scene.GetWorldPosition(target))));
                if (std::exchange(fire, false)) {
                    command.pressed.set(state->weapons.groupActions[0]);
                }
                command.held.set(state->weapons.fire, trigger);
                simulation.SetLocalCommand(command);
                const float yaw = turret.yaw;
                const float pitch = turret.pitch;
                simulation.GetProjectiles().clear();
                simulation.Step(SimulationClock::StepSeconds);
                shots += simulation.GetProjectiles().size();
                fastest = std::max({fastest, std::abs(std::remainder(turret.yaw - yaw, 360.0f)), std::abs(turret.pitch - pitch)});
            }
        };
        // À gauche, à la hauteur des canons : 90° à 40 °/s, rien ne part avant d'être en face.
        scene.Get<TransformComponent>(target).position = {-1000.0, 2.0, -2.0};
        run(1.0, true);
        CHECK(std::abs(turret.yaw - 40.0f) < 1.0f && shots == 0);
        run(2.0, false);
        CHECK(std::abs(turret.yaw - 90.0f) < 0.1f && turret.aligned && shots > 0);

        // Derrière la tour : les canons se lèvent pour ne pas la traverser et ne tirent pas.
        scene.Get<TransformComponent>(target).position = {0.0, 2.0, 1000.0};
        run(4.0, false);
        CHECK(turret.pitch > 35.0f && !turret.aligned);
        run(1.0, false);
        CHECK(shots == 0);

        // Devant de nouveau : le tir reprend seul. Jamais plus vite que sa vitesse, sur aucun axe.
        scene.Get<TransformComponent>(target).position = {200.0, 100.0, -1000.0};
        run(6.0, false);
        CHECK(turret.aligned && shots > 0);
        CHECK(fastest <= 40.0f * static_cast<float>(SimulationClock::StepSeconds) * 1.01f);

        // Clic relâché : plus de tir, les armes restent activées. Sans cible, elles tirent vers le point regardé.
        trigger = false;
        run(1.0, false);
        CHECK(shots == 0 && Game::PlayerWeapons::FindState(scene, pilot)->activeGroups == 1);
        scene.Get<Game::HealthComponent>(target).health = 0.0f;
        trigger = true;
        run(1.0, false);
        CHECK(Game::PlayerWeapons::FindState(scene, pilot)->lockTarget == NullEntity && shots > 0);
        run(1.0, true); // touche 1 de nouveau : armes rangées
        CHECK(shots == 0);

        // Tir de la tourelle vers la tour, puis vers l'avant.
        const Entity gun = scene.GetRegistry().view<Game::WeaponComponent>().front();
        scene.Get<TransformComponent>(mount).rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, 3.14159265f);
        scene.Get<TransformComponent>(base).rotation = {};
        scene.Get<TransformComponent>(hardpoint).rotation = {};
        CHECK(!Game::Turrets::HasClearShot(scene, gun, hardpoint, *simulation.GetPhysics()));
        scene.Get<TransformComponent>(mount).rotation = {};
        CHECK(Game::Turrets::HasClearShot(scene, gun, hardpoint, *simulation.GetPhysics()));

        simulation.Stop();
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Terminal de service : réparer, réarmer, améliorer le vaisseau garé à côté, payé en crédits.
    bool ServiceTerminal() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity station = scene.CreateEntity("Station");
        scene.Add<ShipComponent>(station, ShipComponent{.maxSpeed = 0.0f, .fallsWithoutPilot = false});
        scene.Add<Game::HealthComponent>(station); // une station n'est pas servie
        const Entity terminal = scene.CreateEntity("Terminal", station);
        scene.Add<Game::TerminalComponent>(terminal);
        const Entity ship = scene.CreateEntity("Vaisseau", station);
        scene.Get<TransformComponent>(ship).position = {0.0, 0.0, 60.0};
        scene.Add<ShipComponent>(ship);
        scene.Add<Game::HealthComponent>(ship, Game::HealthComponent{.health = 200.0f, .maxHealth = 400.0f});
        const Entity mount = scene.CreateEntity("Emport", ship);
        const Entity gun = scene.CreateEntity("Canon", mount);
        scene.Add<Game::WeaponComponent>(gun).damage = 10.0f;
        const Entity launcher = scene.CreateEntity("Lance-missiles", mount);
        Game::WeaponComponent& missiles = scene.Add<Game::WeaponComponent>(launcher);
        missiles.kind = Game::WeaponKind::Missile;
        missiles.ammo = 4;
        missiles.fired = 2;
        missiles.damage = 50.0f;
        const Entity player = scene.CreateEntity("Joueur", station);
        scene.Get<TransformComponent>(player).position = {0.0, 0.0, 1.0};
        scene.Add<CharacterComponent>(player);

        CHECK(Game::Terminals::FindTerminal(scene, player) == terminal && Game::Terminals::FindShip(scene, terminal) == ship);
        CHECK(Game::Terminals::GetRepairCost(scene, terminal, ship) == 1000 && Game::Terminals::GetRearmCost(scene, terminal, ship) == 500);
        CHECK(!Game::Terminals::Repair(simulation, player, terminal)); // sans crédits : rien ne change
        CHECK(scene.Get<Game::HealthComponent>(ship).health == 200.0f);
        Game::Wallet::Add(scene, player, 40000);
        CHECK(Game::Terminals::Repair(simulation, player, terminal) && Game::Terminals::Rearm(simulation, player, terminal));
        CHECK(scene.Get<Game::HealthComponent>(ship).health == 400.0f && scene.Get<Game::WeaponComponent>(launcher).fired == 0);
        CHECK(Game::Wallet::GetCredits(scene, player) == 38500);
        CHECK(!Game::Terminals::Repair(simulation, player, terminal)); // intact

        CHECK(Game::Terminals::Buy(simulation, player, terminal, Game::Upgrade::Armor));
        const Game::HealthComponent& health = scene.Get<Game::HealthComponent>(ship);
        CHECK(health.maxHealth == 500.0f && health.health == 500.0f && Game::Wallet::GetCredits(scene, player) == 32500);
        CHECK(Game::Terminals::GetPrice(scene, terminal, ship, Game::Upgrade::Guns) == 8000);
        CHECK(Game::Terminals::Buy(simulation, player, terminal, Game::Upgrade::Guns));
        CHECK(Game::Terminals::GetPrice(scene, terminal, ship, Game::Upgrade::Guns) == 16000);
        CHECK(Game::Terminals::Buy(simulation, player, terminal, Game::Upgrade::Guns));
        CHECK(std::abs(scene.Get<Game::WeaponComponent>(gun).damage - 14.0f) < 1.0e-3f && std::abs(missiles.damage - 70.0f) < 1.0e-3f);
        CHECK(Game::Wallet::GetCredits(scene, player) == 8500 && Game::Terminals::GetLevel(scene, ship, Game::Upgrade::Guns) == 2);
        CHECK(!Game::Terminals::Buy(simulation, player, terminal, Game::Upgrade::Guns)); // 24 000 cr demandés
        // Trop loin du terminal : refusé.
        scene.Get<TransformComponent>(player).position = {0.0, 0.0, 10.0};
        CHECK(!Game::Terminals::Buy(simulation, player, terminal, Game::Upgrade::Armor));
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Combat à pied : un pillard voit le joueur, s'approche et lui tire dessus ; le joueur reçoit des points de vie,
    // tombé à 0 il est évacué au point d'apparition, gratuitement ; ses coups abattent le pillard.
    bool GroundCombat() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        Scene& scene = simulation.GetScene();
        const Entity floor = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(floor).position = {0.0, -0.5, 0.0};
        scene.Get<TransformComponent>(floor).scale = {400.0f, 1.0f, 400.0f};
        scene.Add<ColliderComponent>(floor);
        const Entity station = scene.CreateEntity("Station");
        scene.Get<TransformComponent>(station).position = {5000.0, 0.0, 0.0};
        scene.Add<ShipComponent>(station, ShipComponent{.maxSpeed = 0.0f, .fallsWithoutPilot = false});
        const Entity deck = scene.CreateEntity("Pont", station);
        scene.Get<TransformComponent>(deck).position = {0.0, -0.5, 0.0};
        scene.Get<TransformComponent>(deck).scale = {20.0f, 1.0f, 20.0f};
        scene.Add<ColliderComponent>(deck);
        const Entity point = scene.CreateEntity("Apparition", station);
        scene.Get<TransformComponent>(point).position = {3.0, 0.0, 0.0};
        scene.Add<Game::SpawnPointComponent>(point).prefab = "Prefabs/Joueur.prefab.json";
        const Entity player = scene.CreateEntity("Joueur");
        scene.Add<CharacterComponent>(player);
        const Entity raider = scene.CreateEntity("Pillard");
        scene.Get<TransformComponent>(raider).position = {0.0, 0.0, -45.0};
        scene.Add<CharacterComponent>(raider).player = false;
        scene.Add<Game::HealthComponent>(raider, Game::HealthComponent{.health = 60.0f, .maxHealth = 60.0f});
        scene.Add<Game::RaiderComponent>(raider);
        const Entity far = scene.CreateEntity("Pillard lointain");
        scene.Get<TransformComponent>(far).position = {0.0, 0.0, 150.0}; // hors de vue (90 m)
        scene.Add<CharacterComponent>(far).player = false;
        scene.Add<Game::RaiderComponent>(far);
        Game::Wallet::Add(scene, player, 5000);
        simulation.Start();
        const auto run = [&](double seconds) {
            for (int step = 0; step < static_cast<int>(seconds / SimulationClock::StepSeconds); ++step) {
                simulation.Step(SimulationClock::StepSeconds);
            }
        };
        run(1.0);
        const auto* health = scene.TryGet<Game::HealthComponent>(player);
        CHECK(health && health->maxHealth == Game::GroundCombat::PlayerHealth);
        CHECK(scene.Get<Game::RaiderComponent>(raider).target == player && scene.Get<Game::RaiderComponent>(far).target == NullEntity);
        // Il court vers le joueur (à 45 m, hors de portée) ; le lointain reste où il est.
        CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(player), scene.GetWorldPosition(raider))) < 44.0);
        CHECK(std::abs(scene.GetWorldPosition(far).offset.z - 150.0) < 0.5);
        run(16.0); // à 2 m/s (à portée de tir, il marche)
        const double distance = Math::Length(Math::Delta(scene.GetWorldPosition(player), scene.GetWorldPosition(raider)));
        CHECK(distance > 13.0 && distance < 17.0); // s'arrête à keepDistance
        CHECK(scene.Get<Game::HealthComponent>(player).health < Game::GroundCombat::PlayerHealth); // touché
        // À bout de forces : le prochain coup l'évacue vers la station, soigné, sa mission perdue.
        scene.Get<Game::HealthComponent>(player).health = 0.5f;
        bool evacuated = false;
        for (int step = 0; step < 600 && !evacuated; ++step) {
            simulation.Step(SimulationClock::StepSeconds);
            evacuated = scene.GetParent(player) == station;
        }
        CHECK(evacuated);
        CHECK(scene.Get<Game::HealthComponent>(player).health == Game::GroundCombat::PlayerHealth);
        CHECK(Game::Wallet::GetCredits(scene, player) == 5000);
        CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(point), scene.GetWorldPosition(player))) < 0.5);
        run(0.5);
        CHECK(scene.Get<Game::RaiderComponent>(raider).target == NullEntity); // trop loin désormais
        CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(point), scene.GetWorldPosition(player))) < 1.5); // refait là
        // Les coups du joueur abattent le pillard (projectiles et dégâts des vaisseaux).
        Math::WorldPosition muzzle = scene.GetWorldPosition(raider);
        muzzle += Math::Vector3d{0.0, 1.0, 5.0};
        for (int shot = 0; shot < 3; ++shot) {
            Projectile projectile;
            projectile.position = muzzle;
            projectile.velocity = {0.0f, 0.0f, -350.0f};
            projectile.life = 1.0f;
            projectile.damage = 25.0f;
            projectile.ship = player;
            simulation.GetProjectiles().push_back(projectile);
            run(0.1);
        }
        CHECK(!scene.IsValid(raider));
        simulation.Stop();
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // Ennemis au sol : rien n'apparaît avant que le joueur arrive au-dessus du lieu ; posés alors sur le relief, ils y
    // tiennent, puis comptent comme les ennemis d'une destruction.
    bool RaidMission() {
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        const std::filesystem::path assets = std::filesystem::temp_directory_path() / "FluxRaidTests";
        std::filesystem::create_directories(assets / "Prefabs");
        {
            Scene source;
            const Entity raider = source.CreateEntity("Pillard");
            source.Add<CharacterComponent>(raider).player = false;
            const auto prefab = SceneSerializer::SavePrefab(source, simulation.GetComponents(), raider,
                                                            SceneSerializer::PrefabIds::ForInstance);
            CHECK(prefab.has_value());
            std::ofstream(assets / "Prefabs" / "Pillard.prefab.json") << *prefab;
            std::ofstream(assets / "Raid.fluxmission") << R"({"format": "flux.mission", "version": 1, "title": "Raid", "steps": [
                {"id": "a", "type": "start", "next": {"done": ["b"]}},
                {"id": "b", "type": "groundSpawn", "next": {"done": ["c"]},
                 "settings": {"group": "g", "prefab": "Prefabs/Pillard.prefab.json", "count": 4, "planet": "Sol", "spread": 20}},
                {"id": "c", "type": "destroy", "settings": {"group": "g"}, "next": {"done": ["d"]}},
                {"id": "d", "type": "pay", "settings": {"reward": 900}, "next": {"done": ["e"]}},
                {"id": "e", "type": "success"}]})";
        }
        simulation.SetProject({.name = "test", .file = {}, .assetsDirectory = assets, .startupScene = {}});
        Scene& scene = simulation.GetScene();
        const Entity station = scene.CreateEntity("Station");
        scene.Add<ShipComponent>(station, ShipComponent{.maxSpeed = 0.0f, .fallsWithoutPilot = false});
        const Entity captain = scene.CreateEntity("Capitaine", station);
        scene.Add<Game::MissionGiverComponent>(captain, Game::MissionGiverComponent{.mission = "Raid.fluxmission"});
        const Entity sol = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(sol).position = {0.0, -50000.0, 0.0};
        scene.Add<PlanetComponent>(sol, PlanetComponent{.radius = 20000.0f, .relief = 300.0f, .ocean = false});
        const Entity player = scene.CreateEntity("Joueur", station);
        scene.Add<CharacterComponent>(player);
        simulation.Start();
        CHECK(Game::Missions::Accept(simulation, player, captain));
        simulation.Step(SimulationClock::StepSeconds);
        const Game::MissionState& missions = Game::GetPlayerState(scene, player).missions;
        CHECK(missions.active.size() == 1 && missions.active[0].groups.empty()); // pas encore là
        const auto objective = missions.active[0].graph->steps[1].node->Describe(scene, missions.active[0], missions.active[0].steps[1],
                                                                                scene.GetWorldPosition(player));
        CHECK(objective && objective->marker);
        // Au-dessus du lieu, à 2 km du relief : ils apparaissent, au sol, autour de la marque.
        scene.SetParent(player, NullEntity);
        scene.Get<TransformComponent>(player).position = {100.0, -50000.0 + 22300.0, 0.0};
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(missions.active.size() == 1 && missions.active[0].groups.size() == 1 && missions.active[0].groups[0].members.size() == 4);
        const std::vector<Entity> raiders = missions.active[0].groups[0].members;
        const auto heightOf = [&](Entity entity) {
            return Math::Length(Math::Delta(scene.GetWorldPosition(sol), scene.GetWorldPosition(entity))) - 20000.0;
        };
        std::vector<double> heights;
        for (const Entity raider : raiders) {
            heights.push_back(heightOf(raider));
            CHECK(heights.back() > -310.0 && heights.back() < 302.0);
            const double aside = Math::Length(Math::Delta(*objective->marker, scene.GetWorldPosition(raider)));
            CHECK(aside > 15.0 && aside < 40.0);
            CHECK(scene.TryGet<Game::RaiderComponent>(raider) && scene.TryGet<Game::HealthComponent>(raider));
            CHECK(!scene.Get<CharacterComponent>(raider).player);
        }
        // Loin du joueur, le sol est là quand même : ils ne tombent pas au travers.
        for (int step = 0; step < 240; ++step) {
            simulation.Step(SimulationClock::StepSeconds);
        }
        for (std::size_t i = 0; i < raiders.size(); ++i) {
            CHECK(std::abs(heightOf(raiders[i]) - heights[i]) < 2.0);
        }
        // Tous abattus : accomplie, payée.
        for (const Entity raider : raiders) {
            scene.DestroyEntity(raider);
        }
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(Game::GetPlayerState(scene, player).missions.active.empty() && Game::Wallet::GetCredits(scene, player) == 900);
        // Avec un lieu : au sol sous ce repère, pas sous la station ; sans ce repère, mission refusée.
        std::ofstream(assets / "Camp.fluxmission") << R"({"format": "flux.mission", "version": 1, "title": "Camp", "steps": [
            {"id": "a", "type": "start", "next": {"done": ["b"]}},
            {"id": "b", "type": "groundSpawn", "next": {"done": ["c"]},
             "settings": {"group": "g", "prefab": "Prefabs/Pillard.prefab.json", "count": 2, "planet": "Sol", "place": "Camp", "spread": 5}},
            {"id": "c", "type": "destroy", "settings": {"group": "g"}, "next": {"done": ["d"]}},
            {"id": "d", "type": "success"}]})";
        scene.Get<Game::MissionGiverComponent>(captain).mission = "Camp.fluxmission";
        scene.Get<TransformComponent>(player).position = {};
        scene.SetParent(player, station);
        CHECK(!Game::Missions::Accept(simulation, player, captain));
        const Entity camp = scene.CreateEntity("Camp");
        scene.Get<TransformComponent>(camp).position = {20400.0, -50000.0, 0.0};
        CHECK(Game::Missions::Accept(simulation, player, captain));
        scene.SetParent(player, NullEntity);
        scene.Get<TransformComponent>(player).position = {20400.0, -50000.0 + 400.0, 0.0};
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(missions.active.size() == 1 && missions.active[0].groups.size() == 1 && missions.active[0].groups[0].members.size() == 2);
        for (const Entity raider : missions.active[0].groups[0].members) {
            CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(camp), scene.GetWorldPosition(raider))) < 710.0);
            CHECK(heightOf(raider) > -310.0 && heightOf(raider) < 302.0);
        }
        simulation.Stop();
        std::filesystem::remove_all(assets);
        Game::UnregisterSimulation(simulation);
        return true;
    }
}

bool RunGameSimTests() {
    CHECK(RunTurretTests());
    Simulation first;
    std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(first);
    // Les actions du jeu suivent celles du personnage, dans l'ordre de leur déclaration.
    CHECK(state->pilot.forward == first.GetActions().GetId(CharacterActions::Forward));
    CHECK(state->pilot.brake == 7);
    CHECK(state->navigation.warp != NoInputAction && state->weapons.groupActions[9] != NoInputAction);

    // Une seconde simulation (une autre zone) a son propre état et les mêmes bits.
    Simulation second;
    const std::shared_ptr<Game::SimState> other = Game::RegisterSimulation(second);
    CHECK(other != state && other->pilot.level == state->pilot.level);

    // Sans joueur (le serveur avant toute connexion) : les systèmes tournent sans rien casser.
    const Entity cube = first.GetScene().CreateEntity("Cube");
    first.Start();
    for (int step = 0; step < 120; ++step) {
        first.Step(SimulationClock::StepSeconds);
    }
    CHECK(first.GetScene().IsValid(cube));

    // Deux joueurs : chacun son état de jeu, sur son personnage.
    Scene& scene = first.GetScene();
    const Entity one = scene.CreateEntity("Un");
    const Entity two = scene.CreateEntity("Deux");
    scene.Add<CharacterComponent>(one);
    scene.Add<CharacterComponent>(two);
    first.Step(SimulationClock::StepSeconds);
    Game::PlayerStateComponent* oneState = Game::FindPlayerState(scene, one);
    CHECK(oneState && Game::FindPlayerState(scene, two) && oneState != Game::FindPlayerState(scene, two));
    Game::Navigation::SetWarpObjective(oneState->navigation, "Mission : test", Math::WorldPosition{});
    CHECK(!Game::FindPlayerState(scene, two)->navigation.objective);
    // Un serveur n'affiche rien : les messages d'un joueur ne s'entassent pas.
    for (int notice = 0; notice < 100; ++notice) {
        Game::AddNotice(*oneState, "message");
    }
    CHECK(oneState->notices.size() == Game::PlayerStateComponent::MaxNotices);
    CHECK(!Game::Missions::Accept(first, one, NullEntity)); // pas de donneur

    // Oubliés à l'arrêt.
    first.Stop();
    CHECK(!Game::FindPlayerState(scene, one));
    first.Start();

    // Retirés : les systèmes ne gardent plus l'état.
    Game::UnregisterSimulation(first);
    CHECK(state.use_count() == 1);
    return SpawnPoints() && HandWeapon() && StartupScene() && MissionReward() && TowWreck() && RetractableGear() && Lift()
           && LiftOnSlope() && CharacterAppearance() && CharacterAttributes() && OtherMissions() && ServiceTerminal()
           && GroundCombat() && RaidMission();
}
