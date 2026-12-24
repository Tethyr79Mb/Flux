// Simulation sans rendu (Core/Simulation) : ordre des étapes d'un pas, projectiles qui avancent, et tout oublié à
// l'arrêt ou au remplacement de la scène. C'est ce que fera tourner le serveur de jeu.
#include "Check.hpp"

#include "Flux/Core/Simulation.hpp"
#include "Flux/Physics/PhysicsWorld.hpp"
#include "Flux/Scene/Components.hpp"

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
        && CommandBytes() && ReplicatedCharactersAnimate() && ActionsKeepTheirBits();
}
