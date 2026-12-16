// Le jeu simulé (GameSim), sans moteur ni rendu, comme sur le serveur : mêmes bits d'actions que le client, systèmes
// qui tournent sans joueur, état propre à chaque simulation et rendu au retrait.
#include "Check.hpp"

#include "GameSim.hpp"
#include "HandWeapons.hpp"
#include "MissionGiver.hpp"
#include "Missions.hpp"
#include "Docking.hpp"
#include "Rescue.hpp"
#include "Weapons.hpp"
#include "SpawnPoint.hpp"
#include "Wallet.hpp"

#include "Flux/Animation/AnimationGraph.hpp"
#include "Flux/Animation/AnimationLibrary.hpp"
#include "Flux/Core/Project.hpp"
#include "Flux/Core/Simulation.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/SceneSerializer.hpp"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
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
        const Projectile& shot = simulation.GetProjectiles().front();
        CHECK(shot.ship == hero && shot.velocity.z < 0.0f && shot.velocity.y > 0.0f); // vers le point visé, plus haut
        step({actions.fire}); // trop tôt après le premier (4 coups par seconde)
        CHECK(simulation.GetProjectiles().size() == 1 && parameter("fire") == 0.0f && parameter("aiming") == 0.0f);
        // Fin du jeu : de nouveau visible, comme posé dans l'éditeur.
        simulation.Stop();
        CHECK(scene.Get<ModelComponent>(gun).visible);
        Game::UnregisterSimulation(simulation);
        return true;
    }

    // La partie que lance Ars Solaris.exe : on y trouve, près du point d'apparition et dans la même station, un donneur
    // de missions (pas un joueur : il reste quand le serveur retire les personnages posés).
    bool StartupScene() {
        const auto project = ProjectFile::Load(std::filesystem::path(FLUX_GAME_ASSETS).parent_path() / "Game.fluxproject");
        CHECK(project.has_value());
        Simulation simulation;
        const std::shared_ptr<Game::SimState> state = Game::RegisterSimulation(simulation);
        simulation.SetProject(*project);
        Scene& scene = simulation.GetScene();
        CHECK(SceneSerializer::Load(scene, simulation.GetComponents(), project->GetStartupScenePath(), simulation.GetPrefabReader()));

        Entity point = NullEntity;
        for (const auto [entity, spawn] : scene.GetRegistry().view<const Game::SpawnPointComponent>().each()) {
            point = entity;
        }
        CHECK(point != NullEntity);
        // Une mission de chaque sorte, chacune possible : les pirates (prefab armé) apparaissent, la planète existe.
        int givers = 0;
        std::vector<Entity> destroyers;
        for (const auto [giver, mission, character] :
             scene.GetRegistry().view<const Game::MissionGiverComponent, const CharacterComponent>().each()) {
            ++givers;
            CHECK(!character.player);
            CHECK(scene.GetParent(giver) == scene.GetParent(point));
            CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(point), scene.GetWorldPosition(giver))) < 40.0);
            CHECK(Game::Missions::GetObjective(scene, giver).has_value());
            if (mission.kind == Game::MissionKind::Destroy) {
                destroyers.push_back(giver);
            }
        }
        CHECK(givers == 3 && destroyers.size() == 1);
        const auto pirates = Game::Missions::SpawnEnemies(scene, simulation.GetComponents(), simulation.GetPrefabReader(), destroyers.front());
        CHECK(pirates.has_value() && !pirates->empty());
        for (const Entity pirate : *pirates) {
            bool armed = false;
            scene.ForEachChild(pirate, [&](Entity child) { armed = armed || scene.TryGet<Game::HardpointComponent>(child); });
            CHECK(armed && scene.Get<Game::HealthComponent>(pirate).health == 150.0f);
        }
        Game::SpawnPoints::RemovePlacedPlayers(scene);
        CHECK(scene.GetRegistry().view<const Game::MissionGiverComponent>().size() == 3);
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
        const std::vector<Entity> enemies = Game::GetPlayerState(scene, player).missions.mission->enemies;
        CHECK(enemies.size() == 2);
        scene.DestroyEntity(enemies[0]);
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(Game::Wallet::GetCredits(scene, player) == 0); // un ennemi reste
        scene.DestroyEntity(enemies[1]);
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(Game::Wallet::GetCredits(scene, player) == 1500);
        const Game::MissionState& missions = Game::GetPlayerState(scene, player).missions;
        CHECK(!missions.mission && missions.message.find("1\u00a0500\u00a0cr") != std::string::npos);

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

    // Vaisseau d'un joueur à 0 : pas détruit, remorqué sur le quai libre de la station, réparé ; le joueur à bord paie
    // le remorquage et perd sa mission.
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
        const Entity enemy = Game::GetPlayerState(scene, player).missions.mission->enemies.front();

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
        CHECK(Game::Wallet::GetCredits(scene, player) == 3000 - Game::Rescue::TowFee);
        CHECK(!Game::GetPlayerState(scene, player).missions.mission && !scene.IsValid(enemy));
        // Sans assez de crédits : tout ce qu'il a, jamais en dessous de 0.
        Game::Wallet::Add(scene, player, -3000);
        Game::Rescue::Tow(simulation, wrecked);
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
        CHECK(Game::GetPlayerState(scene, player).missions.mission->enemies.empty()); // personne à abattre
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(Game::GetPlayerState(scene, player).missions.mission.has_value());
        // Le personnage à la racine, à 400 m du point : arrivé.
        scene.SetParent(player, NullEntity);
        Math::WorldPosition there = Game::Missions::GetTargetArea(scene, scout);
        there += Math::Vector3d{400.0, 0.0, 0.0};
        scene.Get<TransformComponent>(player).position = there.offset;
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(!Game::GetPlayerState(scene, player).missions.mission && Game::Wallet::GetCredits(scene, player) == 700);
        simulation.Stop();

        // Livraison : planète introuvable, mission refusée ; trouvée, il faut s'y poser.
        const Entity courier = scene.CreateEntity("Intendante", station);
        scene.Add<Game::MissionGiverComponent>(courier, Game::MissionGiverComponent{.kind = Game::MissionKind::Deliver, .destination = "Sol"});
        CHECK(!Game::Missions::GetObjective(scene, courier).has_value());
        const Entity sol = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(sol).position = {0.0, -50000.0, 0.0};
        scene.Add<PlanetComponent>(sol, PlanetComponent{.radius = 20000.0f, .relief = 500.0f});
        CHECK(Game::Missions::FindDestination(scene, scene.Get<Game::MissionGiverComponent>(courier)) == sol);
        const auto objective = Game::Missions::GetObjective(scene, courier);
        CHECK(objective.has_value());
        CHECK(std::abs(Math::Length(Math::Delta(scene.GetWorldPosition(sol), *objective)) - 35500.0) < 1.0); // au-dessus, vers la station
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
}

bool RunGameSimTests() {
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
    return SpawnPoints() && HandWeapon() && StartupScene() && MissionReward() && TowWreck() && OtherMissions();
}
