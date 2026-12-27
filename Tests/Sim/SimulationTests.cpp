// Simulation sans rendu (Core/Simulation) : ordre des étapes d'un pas, projectiles qui avancent, et tout oublié à
// l'arrêt ou au remplacement de la scène. C'est ce que fera tourner le serveur de jeu.
#include "Check.hpp"

#include "Flux/Core/Simulation.hpp"
#include "Flux/Physics/PhysicsWorld.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Core.hpp"
#include "Flux/Scene/Components/Physics.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Components/Render.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Replication.hpp"
#include "Flux/Scene/SceneSerializer.hpp"
#include "Flux/Scene/Seats.hpp"
#include "Flux/Scene/Ships.hpp"

#include <array>
#include <cmath>
#include <string>
#include <utility>

using namespace Flux;

namespace {
    bool StagesInOrder() {
        Simulation simulation;
        std::string order;
        simulation.AddSystem(Simulation::Stage::AfterPhysics, "après", [&](Simulation&, double) { order += 'A'; });
        simulation.AddSystem(Simulation::Stage::Interaction, "interaction", [&](Simulation&, double) { order += 'I'; });
        simulation.AddSystem(Simulation::Stage::BeforePhysics, "avant", [&](Simulation&, double) { order += 'B'; });
        simulation.AddSystem(Simulation::Stage::Reset, "oubli", [&](Simulation&, double) { order += 'R'; });
        simulation.Start();
        CHECK(simulation.GetPhysics() != nullptr);
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(order == "IBA");
        // Remplacé : un seul système du même nom.
        simulation.AddSystem(Simulation::Stage::Interaction, "interaction", [&](Simulation&, double) { order += 'i'; });
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(order == "IBAiBA");
        simulation.RemoveSystem("avant");
        order.clear();
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(order == "iA");
        order.clear();
        simulation.Stop();
        CHECK(order == "R");
        CHECK(simulation.GetPhysics() == nullptr);
        return true;
    }

    bool ProjectilesMoveAndAreForgotten() {
        Simulation simulation;
        simulation.Start();
        Projectile shot;
        shot.velocity = {0.0f, 0.0f, -100.0f};
        shot.life = 10.0f;
        simulation.GetProjectiles().push_back(shot);
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(simulation.GetProjectiles().size() == 1);
        CHECK(simulation.GetProjectiles()[0].position.offset.z < -1.0);
        // Scène remplacée : les tirs de l'ancienne disparaissent, un nouveau monde physique est prêt.
        simulation.SceneReplaced();
        CHECK(simulation.GetProjectiles().empty());
        CHECK(simulation.GetPhysics() != nullptr);
        simulation.Stop();
        CHECK(simulation.GetProjectiles().empty());
        return true;
    }

    bool InteractionTakenOnce() {
        Simulation simulation;
        const InputActionId interact = simulation.GetActions().GetId(CharacterActions::Interact);
        CHECK(interact != NoInputAction);
        const Entity hero = simulation.GetScene().CreateEntity("Joueur");
        simulation.GetScene().Add<CharacterComponent>(hero);
        PlayerCommand command;
        command.pressed[interact] = true;
        simulation.SetLocalCommand(command);
        int taken = 0;
        simulation.AddSystem(Simulation::Stage::Interaction, "premier",
                             [&](Simulation& s, double) { taken += s.ConsumeInteraction(hero) ? 1 : 0; });
        simulation.AddSystem(Simulation::Stage::Interaction, "second",
                             [&](Simulation& s, double) { taken += s.ConsumeInteraction(hero) ? 10 : 0; });
        simulation.Start();
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(taken == 1);
        return true;
    }

    // Deux joueurs dans la même scène (un serveur) : chacun sa commande, son Interagir et sa marche.
    bool TwoPlayers() {
        Simulation simulation;
        Scene& scene = simulation.GetScene();
        const Entity floor = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(floor).position = {0.0, -0.5, 0.0};
        scene.Get<TransformComponent>(floor).scale = {100.0f, 1.0f, 100.0f};
        scene.Add<ColliderComponent>(floor);
        const Entity first = scene.CreateEntity("Premier");
        const Entity second = scene.CreateEntity("Second");
        scene.Get<TransformComponent>(second).position = {0.0, 0.0, 10.0};
        scene.Add<CharacterComponent>(first);
        scene.Add<CharacterComponent>(second);
        const Entity bystander = scene.CreateEntity("Passant"); // personnage sans joueur : pas dans GetPlayers
        scene.Get<TransformComponent>(bystander).position = {0.0, 0.0, -10.0};
        scene.Add<CharacterComponent>(bystander).player = false;

        const InputActionId interact = simulation.GetActions().GetId(CharacterActions::Interact);
        std::size_t players = 0;
        bool firstInteracts = true;
        bool secondInteracts = false;
        simulation.AddSystem(Simulation::Stage::Interaction, "joueurs", [&](Simulation& s, double) {
            players = s.GetPlayers().size();
            firstInteracts = s.ConsumeInteraction(first);
            secondInteracts = s.ConsumeInteraction(second);
        });
        simulation.Start();
        for (int step = 0; step < 60; ++step) {
            // Le second marche vers +x et appuie sur Interagir ; le premier ne fait rien.
            PlayerCommand command;
            command.move = {1.0f, 0.0f, 0.0f};
            command.pressed[interact] = true;
            simulation.SetPlayerCommand(second, command);
            simulation.Step(SimulationClock::StepSeconds);
            CHECK(players == 2 && !firstInteracts && secondInteracts);
        }
        CHECK(std::abs(scene.Get<TransformComponent>(first).position.x) < 0.01);
        CHECK(scene.Get<TransformComponent>(second).position.x > 1.0);
        // Une commande ne vaut que pour son pas : sans nouvelle commande, il n'appuie plus.
        simulation.Step(SimulationClock::StepSeconds);
        CHECK(!secondInteracts && simulation.GetPlayerCommand(second).move.x == 0.0f);
        return true;
    }

    // Deux joueurs très loin l'un de l'autre, chacun sur son sol : le second, loin de l'origine du monde physique, marche
    // et tient debout comme le premier (en float, il avançait de 3 m au lieu de 1,8 à 1 000 km, de 0 à 10 000 km). Un
    // vaisseau sans pilote se pose à côté de chacun.
    bool PlayersFarApart() {
        for (const double distance : {1.0e5, 1.0e6, 1.0e7, 1.0e8, 1.5e11}) {
            Simulation simulation;
            Scene& scene = simulation.GetScene();
            std::array<Entity, 2> players{};
            std::array<Entity, 2> ships{};
            for (std::size_t i = 0; i < 2; ++i) {
                const double x = static_cast<double>(i) * distance;
                const Entity floor = scene.CreateEntity("Sol");
                scene.Get<TransformComponent>(floor).position = {x, -0.5, 0.0};
                scene.Get<TransformComponent>(floor).scale = {60.0f, 1.0f, 60.0f};
                scene.Add<ColliderComponent>(floor);
                players[i] = scene.CreateEntity("Joueur");
                scene.Get<TransformComponent>(players[i]).position = {x, 0.0, 0.0};
                scene.Add<CharacterComponent>(players[i]);
                ships[i] = scene.CreateEntity("Vaisseau");
                scene.Get<TransformComponent>(ships[i]).position = {x, 2.0, 15.0};
                scene.Add<ShipComponent>(ships[i]);
                scene.Add<ColliderComponent>(scene.CreateEntity("Coque", ships[i])).size = {6.0f, 1.6f, 8.0f};
            }
            simulation.Start();
            for (int step = 0; step < 120; ++step) {
                for (const Entity player : players) {
                    PlayerCommand command;
                    command.move = {step < 60 ? 1.0f : 0.0f, 0.0f, 0.0f};
                    simulation.SetPlayerCommand(player, command);
                }
                simulation.Step(SimulationClock::StepSeconds);
            }
            const auto place = [&](Entity entity, std::size_t i) {
                const Math::WorldPosition origin{{}, {static_cast<double>(i) * distance, 0.0, 0.0}};
                return Math::Delta(origin, scene.GetWorldPosition(entity));
            };
            // Chacun son monde physique quand ils sont loin : le tri des collisions de Jolt reste en float.
            CHECK(simulation.GetPhysics()->GetRegionCount() == (distance > 2.0e6 ? 2 : 1));
            const Math::Vector3d near = place(players[0], 0);
            const Math::Vector3d far = place(players[1], 1);
            CHECK(near.x > 1.5 && std::abs(near.y) < 0.03);
            CHECK(Math::Length(far - near) < 1.0e-3);
            CHECK(scene.Get<ShipComponent>(ships[0]).grounded && scene.Get<ShipComponent>(ships[1]).grounded);
            CHECK(std::abs(place(ships[0], 0).y - 0.8) < 0.01);
            CHECK(Math::Length(place(ships[1], 1) - place(ships[0], 0)) < 1.0e-3);
        }
        return true;
    }

    // Régions physiques qui se rejoignent puis se séparent : les objets et les personnages passent d'un monde à l'autre
    // sans perdre leur vitesse, donc tombent tous pareil.
    bool RegionsJoinAndSplit() {
        Simulation simulation;
        Scene& scene = simulation.GetScene();
        const auto add = [&](const char* name, double x, double y) {
            const Entity entity = scene.CreateEntity(name);
            scene.Get<TransformComponent>(entity).position = {x, y, 0.0};
            return entity;
        };
        const auto addBox = [&](double x) {
            const Entity box = add("Caisse", x, 1000.0);
            scene.Add<ColliderComponent>(box).simulatePhysics = true;
            return box;
        };
        const Entity near = add("Près", 0.0, 1000.0);
        const Entity far = add("Loin", 1.8e6, 1000.0);
        const Entity bridge = add("Entre les deux", 4.0e8, 1000.0);
        for (const Entity player : {near, far, bridge}) {
            scene.Add<CharacterComponent>(player);
        }
        const Entity nearBox = addBox(5.0);
        const Entity farBox = addBox(1.8e6 + 5.0);
        const auto height = [&](Entity entity) { return scene.Get<TransformComponent>(entity).position.y; };
        const auto run = [&](int regions) {
            for (int step = 0; step < 30; ++step) {
                simulation.Step(SimulationClock::StepSeconds);
            }
            CHECK(simulation.GetPhysics()->GetRegionCount() == regions);
            CHECK(std::abs(height(farBox) - height(nearBox)) < 1.0e-3);
            CHECK(std::abs(height(far) - height(near)) < 1.0e-3);
            return true;
        };
        simulation.Start();
        CHECK(run(3));
        // À 900 km de chacun, le troisième relie les deux autres.
        scene.Get<TransformComponent>(bridge).position.x = 0.9e6;
        CHECK(run(1));
        // Il repart : 1 800 km, pas encore assez loin pour séparer ceux qui étaient ensemble.
        scene.Get<TransformComponent>(bridge).position.x = 4.0e8;
        CHECK(run(2));
        scene.Get<TransformComponent>(near).position.x = -3.0e5;
        CHECK(run(3));
        // Deux secondes de chute libre : une vitesse perdue en route se verrait en mètres.
        CHECK(height(farBox) < 1000.0 - 18.0 && height(far) < 1000.0 - 18.0);
        // Les deux autres s'en vont : le dernier garde son monde, et sa chute.
        scene.DestroyEntity(near);
        scene.DestroyEntity(bridge);
        const double before = height(far);
        for (int step = 0; step < 30; ++step) {
            simulation.Step(SimulationClock::StepSeconds);
        }
        CHECK(simulation.GetPhysics()->GetRegionCount() == 1 && height(far) < before - 9.0);
        return true;
    }

    // Vaisseau et son passager emmenés d'un coup (ou en warp) d'une station à une planète très lointaine : le sol y est
    // avant eux, ils s'y posent au lieu de passer au travers.
    bool ShipArrivesOnFarPlanet() {
        for (const bool warp : {false, true}) {
            Simulation simulation;
            Scene& scene = simulation.GetScene();
            const Entity floor = scene.CreateEntity("Station");
            scene.Get<TransformComponent>(floor).position = {0.0, -0.5, 0.0};
            scene.Get<TransformComponent>(floor).scale = {60.0f, 1.0f, 60.0f};
            scene.Add<ColliderComponent>(floor);
            const Entity planet = scene.CreateEntity("Planète");
            const Math::Vector3d center{2.0e11, 3.0e10, 0.0};
            scene.Get<TransformComponent>(planet).position = center;
            const Planetology::Terrain terrain(scene.Add<PlanetComponent>(planet));
            const Entity ship = scene.CreateEntity("Vaisseau");
            scene.Get<TransformComponent>(ship).position = {0.0, 2.0, 0.0};
            scene.Add<ShipComponent>(ship);
            const Entity hull = scene.CreateEntity("Coque", ship);
            scene.Add<ColliderComponent>(hull).size = {6.0f, 1.0f, 8.0f};
            const Entity player = scene.CreateEntity("Joueur", ship);
            scene.Get<TransformComponent>(player).position = {0.0, 0.5, 0.0};
            scene.Add<CharacterComponent>(player);
            simulation.Start();
            const auto run = [&](int steps) {
                for (int step = 0; step < steps; ++step) {
                    simulation.Step(SimulationClock::StepSeconds);
                }
            };
            run(30);

            const Math::Vector3d up = Math::Normalize(Math::Vector3d{0.4, 1.0, 0.2});
            const double ground = terrain.GetRadius() + terrain.GetHeight(up, terrain.GetOctaves(terrain.GetMaxLevel()));
            if (warp) {
                scene.Get<ShipComponent>(ship).passThrough = true;
                scene.GetRegistry().remove<SectorComponent>(ship);
                scene.Get<TransformComponent>(ship).position = center * 0.5;
                run(1);
            }
            TransformComponent& transform = scene.Get<TransformComponent>(ship);
            scene.GetRegistry().remove<SectorComponent>(ship);
            transform.position = center + up * (ground + 3.0);
            transform.rotation = Math::Quaternionf::FromTo({0.0f, 1.0f, 0.0f}, Math::Vector3f(up));
            if (warp) {
                run(1);
                scene.Get<ShipComponent>(ship).passThrough = false;
            }
            // 5 m par pas : si le sol n'arrive qu'au pas suivant, il est déjà dessous.
            scene.Get<ShipComponent>(ship).velocity = {0.0f, -300.0f, 0.0f};
            run(180);
            const double altitude = Math::Length(Math::Delta(scene.GetWorldPosition(planet), scene.GetWorldPosition(ship))) - ground;
            CHECK(scene.Get<ShipComponent>(ship).grounded);
            CHECK(altitude > 0.0 && altitude < 3.0);
            CHECK(std::abs(scene.Get<TransformComponent>(player).position.y - 0.5) < 0.05);
        }
        return true;
    }

    // Deux joueurs aux commandes de deux vaisseaux, en l'air sous la gravité : aucun ne tombe, chacun ne mène que le
    // sien. Un client les voit assis à leur poste, avec la vitesse de leur vaisseau.
    bool TwoPilots() {
        Simulation server;
        Scene& scene = server.GetScene();
        std::array<Entity, 2> ships{};
        std::array<Entity, 2> seats{};
        std::array<Entity, 2> pilots{};
        for (std::size_t i = 0; i < 2; ++i) {
            ships[i] = scene.CreateEntity("Vaisseau");
            scene.Get<TransformComponent>(ships[i]).position = {static_cast<double>(i) * 200.0, 500.0, 0.0};
            scene.Add<ShipComponent>(ships[i]);
            const Entity hull = scene.CreateEntity("Coque", ships[i]);
            scene.Add<ColliderComponent>(hull).size = {6.0f, 1.6f, 8.0f};
            seats[i] = scene.CreateEntity("Poste", ships[i]);
            scene.Get<TransformComponent>(seats[i]).position = {0.0, 1.0, 0.0};
            scene.Add<SeatComponent>(seats[i]).pilot = true;
            pilots[i] = scene.CreateEntity("Pilote", ships[i]);
            scene.Get<TransformComponent>(pilots[i]).position = {0.0, 1.0, 0.5};
            scene.Add<CharacterComponent>(pilots[i]);
        }
        // Le client a la même scène, personnages debout.
        Simulation client;
        client.SetReplicated(true);
        Scene& seen = client.GetScene();
        for (const Entity ship : ships) {
            CHECK(SceneSerializer::RestoreEntity(seen, client.GetComponents(),
                                                 SceneSerializer::SaveEntity(scene, server.GetComponents(), ship, true)));
        }
        const auto inClient = [&](Entity entity) { return seen.FindById(scene.GetId(entity)); };

        // Seul le second pousse ses moteurs.
        server.AddSystem(Simulation::Stage::Interaction, "gaz", [&](Simulation& s, double) {
            ShipInput input;
            input.thrust = 1.0f;
            s.SetPilotInput(pilots[1], input);
        });
        const InputActionId interact = server.GetActions().GetId(CharacterActions::Interact);
        const auto step = [&](std::array<bool, 2> pressed) {
            for (std::size_t i = 0; i < 2; ++i) {
                PlayerCommand command;
                command.pressed[interact] = pressed[i];
                server.SetPlayerCommand(pilots[i], command);
            }
            server.Step(SimulationClock::StepSeconds);
        };
        Replication::Schema schema;
        schema.Build(server.GetComponents());
        Replication::Capturer capturer;
        Replication::SnapshotHistory history;
        Replication::SnapshotReceiver receiver;
        const auto show = [&]() -> bool { // un instantané, en différences depuis le précédent, affiché tel quel
            const Replication::WorldState* baseline = history.GetLatest();
            Replication::WorldState& state = history.Next(server.GetClock().GetStep());
            capturer.Capture(scene, schema, state);
            ByteWriter writer;
            Replication::Encode(schema, state, baseline, writer);
            ByteReader reader(writer.GetBytes());
            const auto received = receiver.Receive(schema, reader);
            CHECK(received && *received == state.sequence);
            Replication::Apply(seen, schema, *receiver.GetLatest(), *receiver.GetLatest(), 1.0f);
            return true;
        };

        server.Start();
        CHECK(show() && Ships::GetPilotedShip(seen, inClient(pilots[0])) == NullEntity);
        step({true, true});
        const double height = scene.Get<TransformComponent>(ships[0]).position.y;
        for (int i = 0; i < 120; ++i) {
            step({false, false});
        }
        for (std::size_t i = 0; i < 2; ++i) {
            CHECK(Ships::GetPilotedShip(scene, pilots[i]) == ships[i]);
            CHECK(std::abs(scene.Get<TransformComponent>(ships[i]).position.y - height) < 0.01);
        }
        CHECK(std::abs(scene.Get<TransformComponent>(ships[0]).position.z) < 0.01);
        CHECK(scene.Get<TransformComponent>(ships[1]).position.z < -5.0);

        CHECK(show());
        for (std::size_t i = 0; i < 2; ++i) {
            CHECK(Seats::GetPilotSeat(seen, inClient(pilots[i])) == inClient(seats[i]));
            CHECK(Ships::GetPilotedShip(seen, inClient(pilots[i])) == inClient(ships[i]));
        }
        const ShipComponent& flown = seen.Get<ShipComponent>(inClient(ships[1]));
        CHECK(flown.velocity.z < -5.0f && flown.throttle > 0.0f);
        const ShipComponent& served = scene.Get<ShipComponent>(ships[1]);
        CHECK(flown.velocity == served.velocity && flown.throttle == served.throttle);

        // Le premier se lève : son vaisseau tombe, pas l'autre ; le client le voit debout.
        step({true, false});
        for (int i = 0; i < 60; ++i) {
            step({false, false});
        }
        CHECK(scene.Get<TransformComponent>(ships[0]).position.y < height - 1.0);
        CHECK(std::abs(scene.Get<TransformComponent>(ships[1]).position.y - height) < 0.01);
        CHECK(show());
        const CharacterComponent& standing = seen.Get<CharacterComponent>(inClient(pilots[0]));
        CHECK(standing.seat == NullEntity && standing.seatState == SeatState::Standing);
        CHECK(Ships::GetPilotedShip(seen, inClient(pilots[1])) == inClient(ships[1]));

        // Siège que le client n'a pas (vaisseau pas encore reçu) : debout en attendant, sans planter.
        seen.DestroyEntity(inClient(seats[1]));
        CHECK(show() && Ships::GetPilotedShip(seen, inClient(pilots[1])) == NullEntity);
        return true;
    }

    // Commande envoyée par le réseau : relue à l'identique, et ramenée dans ses bornes si elle en sort.
    bool CommandBytes() {
        PlayerCommand command;
        command.step = 1234;
        command.move = {0.6f, 0.0f, 0.8f};
        command.stickYaw = -0.5f;
        command.thrust = 0.75f;
        command.roll = -1.0f;
        command.viewPosition = {{1, -2, 3}, {4.5, 6.0, -7.25}};
        command.viewForward = {0.0f, 1.0f, 0.0f};
        command.held[3] = true;
        command.pressed[100] = true;
        ByteWriter writer;
        WriteCommand(writer, command);
        CHECK(writer.GetBytes().size() == 136);
        ByteReader reader(writer.GetBytes());
        PlayerCommand read;
        CHECK(ReadCommand(reader, read));
        CHECK(read.step == 1234 && read.move == command.move && read.stickYaw == -0.5f);
        CHECK(read.thrust == 0.75f && read.roll == -1.0f && read.strafe == 0.0f && read.lift == 0.0f);
        CHECK(read.viewPosition == command.viewPosition && read.viewForward == command.viewForward);
        CHECK(read.held == command.held && read.pressed == command.pressed);

        // Client modifié : marche trop longue, manche hors bornes, nombre invalide.
        command.move = {30.0f, 0.0f, 40.0f};
        command.stickPitch = 9.0f;
        command.stickYaw = std::nanf("");
        command.lift = -3.0f;
        command.viewForward = {};
        writer.Clear();
        WriteCommand(writer, command);
        ByteReader cheated(writer.GetBytes());
        CHECK(ReadCommand(cheated, read));
        CHECK(std::abs(Math::Length(read.move) - 1.0f) < 1.0e-5f && read.stickPitch == 1.0f && read.stickYaw == 0.0f);
        CHECK(read.lift == -1.0f);
        CHECK(std::abs(Math::Length(read.viewForward) - 1.0f) < 1.0e-5f);

        // Tronquée : refusée, la commande d'avant reste.
        ByteReader truncated(std::span(writer.GetBytes()).first(50));
        const PlayerCommand before = read;
        CHECK(!ReadCommand(truncated, read) && read.move == before.move);
        return true;
    }

    // Monde répliqué : les personnages déplacés par le serveur (ici à la main) marchent, puis tombent, à l'écran.
    bool ReplicatedCharactersAnimate() {
        Simulation simulation;
        simulation.SetReplicated(true);
        Scene& scene = simulation.GetScene();
        // Le graphe du personnage du jeu, sur un squelette sans courbes : seules les durées comptent.
        AnimationLibrary& animations = simulation.GetAnimations();
        animations.SetAssetsDirectory(FLUX_GAME_ASSETS);
        const AnimationGraph* graph = animations.GetGraph(DefaultCharacterGraph);
        CHECK(graph != nullptr);
        ModelSkeleton skeleton;
        skeleton.nodes.push_back({"hanches", -1, {}, {}, {1, 1, 1}});
        for (const char* name : {"Repos", "Marche", "Course", "Chute"}) {
            skeleton.animations.push_back({name, 1.0f, {}});
        }
        animations.SetSkeleton("marcheur.glb", std::move(skeleton));
        const Entity walker = scene.CreateEntity("Marcheur");
        scene.Add<ModelComponent>(walker).model = "marcheur.glb";
        scene.Add<CharacterComponent>(walker);
        AnimatorComponent& animator = scene.Add<AnimatorComponent>(walker);
        animator.graph = std::string(DefaultCharacterGraph);
        // État du graphe joué en dernier (celui qui prend le dessus).
        const auto playing = [&] {
            const AnimatorLayer& body = animator.layers[0];
            return graph->layers[0].states[static_cast<std::size_t>(body.fades[body.fadeCount - 1].state)].name;
        };
        const double step = SimulationClock::StepSeconds;
        simulation.Step(step);
        CHECK(playing() == "Repos");
        for (int i = 0; i < 10; ++i) {
            scene.Get<TransformComponent>(walker).position.x += 2.0 * step; // 2 m/s
            simulation.Step(step);
        }
        CHECK(std::abs(scene.Get<CharacterComponent>(walker).groundSpeed - 2.0f) < 0.01f);
        CHECK(playing() == "Marche et course");
        // Saut sur place (4,5 m/s, 9,81 m/s²) : en l'air jusqu'à la retombée, haut du saut compris.
        double vertical = 4.5;
        bool airborneAtTop = false;
        while (true) {
            double& y = scene.Get<TransformComponent>(walker).position.y;
            vertical -= 9.81 * step;
            y += vertical * step;
            if (y <= 0.0) {
                y = 0.0;
                simulation.Step(step);
                break;
            }
            simulation.Step(step);
            if (std::abs(vertical) < 0.5) {
                airborneAtTop = playing() == "En l'air";
            }
        }
        CHECK(airborneAtTop);
        simulation.Step(step);
        CHECK(playing() == "Repos");
        return true;
    }

    // Bits des actions : ceux du personnage d'abord, dans l'ordre, puis ceux du jeu ; un nom garde le sien.
    bool ActionsKeepTheirBits() {
        Simulation simulation;
        CommandActions& actions = simulation.GetActions();
        CHECK(actions.GetId(CharacterActions::Forward) == 0 && actions.GetId(CharacterActions::Interact) == 6);
        const InputActionId warp = actions.Declare("Warp");
        CHECK(warp == 7 && actions.Declare("Warp") == warp && actions.GetCount() == 8);
        CHECK(actions.GetId("Inconnue") == NoInputAction);
        return true;
    }
}

namespace {
    // Infos de vol (HUD) : nord vers le pôle de la planète, normale du sol mesurée seulement près du sol.
    bool FlightStateNorthAndGround() {
        Simulation simulation;
        Scene& scene = simulation.GetScene();
        const Entity planet = scene.CreateEntity("Planète");
        PlanetComponent& component = scene.Add<PlanetComponent>(planet);
        component.radius = 100000.0f;
        component.relief = 0.0f; // sol lisse : la normale est la verticale
        component.ocean = false;
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {100050.0, 0.0, 0.0}; // à l'équateur, 50 m au-dessus du sol
        FlightState flight = simulation.GetFlightState(ship);
        CHECK(flight.nearPlanet && std::abs(flight.altitude - 50.0) < 1.0e-3);
        CHECK(std::abs(flight.north.y - 1.0) < 1.0e-9 && std::abs(flight.north.x) < 1.0e-9);
        CHECK(Math::Dot(flight.groundNormal, flight.up) > 1.0 - 1.0e-6);
        scene.Get<TransformComponent>(ship).position = {0.0, 100050.0, 0.0}; // sur le pôle : pas de nord
        flight = simulation.GetFlightState(ship);
        CHECK(Math::Length(flight.north) == 0.0);

        // Avec du relief : une normale unitaire, tournée vers le haut, qui n'est plus tout à fait la verticale.
        component.relief = 3000.0f;
        double tilt = 0.0;
        for (int i = 0; i < 8; ++i) {
            const double angle = 0.3 * i;
            const Math::Vector3d direction{std::cos(angle), 0.0, std::sin(angle)};
            scene.Get<TransformComponent>(ship).position = direction * 104000.0;
            flight = simulation.GetFlightState(ship);
            if (flight.altitude >= FlightState::GroundNormalAltitude) {
                // Trop haut : la position est ramenée juste au-dessus du sol.
                scene.Get<TransformComponent>(ship).position = direction * (104000.0 - flight.altitude + 20.0);
                flight = simulation.GetFlightState(ship);
            }
            CHECK(std::abs(Math::Length(flight.groundNormal) - 1.0) < 1.0e-6 && Math::Dot(flight.groundNormal, flight.up) > 0.5);
            tilt = std::max(tilt, 1.0 - Math::Dot(flight.groundNormal, flight.up));
        }
        CHECK(tilt > 1.0e-5);
        return true;
    }
}

bool RunSimulationTests() {
    return FlightStateNorthAndGround() && StagesInOrder() && ProjectilesMoveAndAreForgotten() && InteractionTakenOnce() && TwoPlayers()
        && TwoPilots() && PlayersFarApart() && RegionsJoinAndSplit() && ShipArrivesOnFarPlanet() && CommandBytes() && ReplicatedCharactersAnimate() && ActionsKeepTheirBits();
}
