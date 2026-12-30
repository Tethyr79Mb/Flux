// Physique (Jolt) : chute sur un sol, personnage qui marche et bute contre un mur, entités ajoutées et retirées.
#include "Check.hpp"

#include "Flux/Planetology/Planet.hpp"
#include "Flux/Physics/PhysicsContext.hpp"
#include "Flux/Physics/PhysicsWorld.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Physics.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Components/Ship.hpp"
#include "Flux/Scene/Components/Sky.hpp"
#include "Flux/Scene/Scene.hpp"
#include "Flux/Scene/Seats.hpp"
#include "Flux/Scene/Ships.hpp"
#include "Planetology/TreeSowing.hpp"
#include "Planetology/VegetationLibrary.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace Flux;

namespace {
    constexpr double Frame = 1.0 / 60.0;

    // Dalle de 20 x 0,2 x 20 m dont le dessus est à y = 0 : un cube unité mis à l'échelle.
    Entity AddFloor(Scene& scene) {
        const Entity floor = scene.CreateEntity("Sol");
        TransformComponent& transform = scene.Get<TransformComponent>(floor);
        transform.position = {0.0, -0.1, 0.0};
        transform.scale = {20.0f, 0.2f, 20.0f};
        scene.Add<ColliderComponent>(floor);
        return floor;
    }

    void Run(PhysicsWorld& world, Scene& scene, double seconds, const CharacterInput& input = {}) {
        for (int frame = 0; frame < static_cast<int>(std::lround(seconds / Frame)); ++frame) {
            world.Update(scene, Frame, input);
        }
    }

    CharacterInput Walk(float x, bool run = false) {
        CharacterInput input;
        input.move = {x, 0.0f, 0.0f};
        input.run = run;
        return input;
    }

    bool RunFallTests() {
        Scene scene;
        AddFloor(scene);
        const Entity box = scene.CreateEntity("Caisse");
        scene.Get<TransformComponent>(box).position = {0.0, 5.0, 0.0};
        scene.Add<ColliderComponent>(box).simulatePhysics = true;

        PhysicsWorld world;
        world.Update(scene, 0.0, {});
        CHECK(world.GetBodyCount() == 2);
        Run(world, scene, 3.0);
        // Posée sur le sol : son centre une demi-hauteur au-dessus de y = 0.
        CHECK(std::abs(scene.Get<TransformComponent>(box).position.y - 0.5) < 0.03);

        // Retirer la collision retire le corps ; détruire l'entité aussi.
        scene.Remove<ColliderComponent>(box);
        world.Update(scene, 0.0, {});
        CHECK(world.GetBodyCount() == 1);
        const Entity ball = scene.CreateEntity("Balle");
        scene.Get<TransformComponent>(ball).position = {3.0, 2.0, 0.0};
        ColliderComponent& ballCollider = scene.Add<ColliderComponent>(ball);
        ballCollider.shape = ColliderShape::Sphere;
        ballCollider.simulatePhysics = true;
        world.Update(scene, 0.0, {});
        CHECK(world.GetBodyCount() == 2);
        scene.DestroyEntity(ball);
        world.Update(scene, 0.0, {});
        CHECK(world.GetBodyCount() == 1);

        // Sans gravité (l'espace), un corps reste où il est.
        const Entity drifting = scene.CreateEntity("Débris");
        scene.Get<TransformComponent>(drifting).position = {-3.0, 4.0, 0.0};
        ColliderComponent& driftingCollider = scene.Add<ColliderComponent>(drifting);
        driftingCollider.simulatePhysics = true;
        driftingCollider.gravityFactor = 0.0f;
        Run(world, scene, 1.0);
        CHECK(std::abs(scene.Get<TransformComponent>(drifting).position.y - 4.0) < 1.0e-3);
        return true;
    }

    // Réglages du monde (WorldComponent) : gravité nulle, puis air qui plafonne la chute des objets et des personnages.
    bool RunWorldTests() {
        Scene scene;
        WorldComponent& settings = scene.Add<WorldComponent>(scene.CreateEntity("Monde"));
        settings.gravity = 0.0f;
        const Entity box = scene.CreateEntity("Caisse");
        scene.Get<TransformComponent>(box).position = {0.0, 5.0, 0.0};
        scene.Add<ColliderComponent>(box).simulatePhysics = true;
        const Entity character = scene.CreateEntity("Personnage");
        scene.Get<TransformComponent>(character).position = {10.0, 5.0, 0.0};
        scene.Add<CharacterComponent>(character).player = false;

        PhysicsWorld world;
        Run(world, scene, 1.0);
        CHECK(std::abs(scene.Get<TransformComponent>(box).position.y - 5.0) < 1.0e-3);
        CHECK(std::abs(scene.Get<TransformComponent>(character).position.y - 5.0) < 1.0e-3);
        CHECK(std::abs(world.GetOutsideAir(scene, box)) < 1.0e-6f);

        // Air comme sur Terre, chute limitée à 20 m/s : atteinte en quelques secondes, jamais dépassée. La caisse,
        // endormie en apesanteur, se réveille quand la gravité revient.
        settings.gravity = 9.81f;
        settings.air = 1.0f;
        settings.terminalSpeed = 20.0f;
        Run(world, scene, 8.0);
        const double boxBefore = scene.Get<TransformComponent>(box).position.y;
        const double characterBefore = scene.Get<TransformComponent>(character).position.y;
        Run(world, scene, 1.0);
        const double boxSpeed = boxBefore - scene.Get<TransformComponent>(box).position.y;
        const double characterSpeed = characterBefore - scene.Get<TransformComponent>(character).position.y;
        CHECK(boxSpeed > 18.5 && boxSpeed < 20.1); // un peu moins : Jolt amortit aussi (mLinearDamping)
        CHECK(characterSpeed > 19.0 && characterSpeed < 20.1);
        CHECK(std::abs(world.GetOutsideAir(scene, box) - 1.0f) < 1.0e-6f);
        return true;
    }

    // Chasseur garé dans le hangar d'une station penchée de 30° sur la gravité du dehors : son « dehors » est le pont
    // de la station (l'aide au pilotage et la caméra le suivent), pas la planète. Sinon, assis aux commandes, le
    // chasseur roulait sur lui-même et la station semblait s'incliner.
    bool RunCarriedOutsideGravityTests() {
        Scene scene;
        const Entity station = scene.CreateEntity("Station");
        scene.Add<ShipComponent>(station).fallsWithoutPilot = false;
        scene.Get<TransformComponent>(station).rotation =
            Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, std::numbers::pi_v<float> / 6.0f);
        const Entity fighter = scene.CreateEntity("Chasseur");
        scene.Add<ShipComponent>(fighter);
        scene.SetParent(fighter, station);

        PhysicsWorld world;
        Run(world, scene, 0.1);
        const Math::Vector3f deck = scene.GetWorldRotation(station).Rotate(Math::Vector3f{0.0f, -9.81f, 0.0f});
        CHECK(Math::Length(world.GetOutsideGravity(scene, fighter) - deck) < 1.0e-3f);
        // La station elle-même garde la gravité du monde.
        CHECK(Math::Length(world.GetOutsideGravity(scene, station) - Math::Vector3f{0.0f, -9.81f, 0.0f}) < 1.0e-3f);
        // Pont en apesanteur : pas de verticale, l'aide au pilotage ne redresse rien.
        scene.Get<ShipComponent>(station).gravity = 0.0f;
        CHECK(Math::Length(world.GetOutsideGravity(scene, fighter)) < 1.0e-6f);
        return true;
    }

    // Revenu à la main dans le hangar d'une station, loin au-dessus d'une planète qui tire sur le côté : le chasseur
    // redevient l'enfant de la station, et le personnage qui en sort se tient sur le pont. Resté à la racine, il
    // cherchait le sol vers la planète et passait à travers le pont.
    bool RunCarrierReturnTests() {
        for (const bool landed : {true, false}) { // sorti posé, ou encore en l'air
            Scene scene;
            const Entity planet = scene.CreateEntity("Planète");
            scene.Get<TransformComponent>(planet).position = {-1.3 * static_cast<double>(scene.Add<PlanetComponent>(planet).radius), 0.0, 0.0};
            const Entity station = scene.CreateEntity("Station");
            scene.Add<ShipComponent>(station).fallsWithoutPilot = false;
            for (const double height : {-0.1, 20.0}) { // pont (dessus à y = 0) et plafond : la boîte du hangar
                const Entity slab = scene.CreateEntity("Dalle", station);
                scene.Get<TransformComponent>(slab).position = {0.0, height, 0.0};
                scene.Get<TransformComponent>(slab).scale = {60.0f, 0.2f, 60.0f};
                scene.Add<ColliderComponent>(slab);
            }
            const Entity fighter = scene.CreateEntity("Chasseur");
            scene.Get<TransformComponent>(fighter).position = {0.0, 3.0, 0.0};
            scene.Add<ShipComponent>(fighter);
            const Entity hull = scene.CreateEntity("Coque", fighter);
            scene.Get<TransformComponent>(hull).scale = {4.0f, 2.0f, 6.0f};
            scene.Add<ColliderComponent>(hull);
            const Entity seat = scene.CreateEntity("Siège", fighter);
            SeatComponent& settings = scene.Add<SeatComponent>(seat);
            settings.pilot = true;
            settings.exit = {-3.0f, -1.0f, 0.0f};
            const Entity hero = scene.CreateEntity("Joueur", fighter);
            scene.Add<CharacterComponent>(hero);
            PhysicsWorld world;
            world.Prepare(scene);
            CHECK(Seats::Sit(scene, hero, seat));
            Run(world, scene, 0.5);
            CHECK(scene.GetParent(fighter) == NullEntity); // en vol dans le hangar : à la racine
            if (landed) {
                scene.Get<ShipComponent>(fighter).velocity = {0.0f, -4.0f, 0.0f};
                Run(world, scene, 1.0);
                CHECK(scene.Get<ShipComponent>(fighter).grounded);
                CHECK(scene.GetParent(fighter) == station);
            }
            Seats::StandUp(scene, hero);
            Run(world, scene, 3.0);
            CHECK(scene.GetParent(fighter) == station && scene.GetParent(hero) == station);
            const Math::Vector3d feet = scene.Get<TransformComponent>(hero).position;
            CHECK(std::abs(feet.y) < 0.05 && std::abs(feet.x + 3.0) < 0.5);
            CHECK(std::abs(scene.Get<TransformComponent>(fighter).position.y - 1.0) < 0.05);
        }
        // Posé sur le sol du monde, sous l'aile d'un grand vaisseau : ce n'est pas son pont, il reste à la racine.
        Scene scene;
        AddFloor(scene);
        const Entity large = scene.CreateEntity("Grand vaisseau");
        scene.Add<ShipComponent>(large).fallsWithoutPilot = false;
        for (const Math::Vector3d& place : {Math::Vector3d{0.0, 6.0, 0.0}, Math::Vector3d{8.0, 0.5, 0.0}}) { // aile, pied
            const Entity part = scene.CreateEntity("Pièce", large);
            scene.Get<TransformComponent>(part).position = place;
            scene.Get<TransformComponent>(part).scale = {place.x == 0.0 ? 18.0f : 1.0f, 1.0f, 18.0f};
            scene.Add<ColliderComponent>(part);
        }
        const Entity small = scene.CreateEntity("Petit vaisseau");
        scene.Get<TransformComponent>(small).position = {0.0, 2.0, 0.0};
        scene.Add<ShipComponent>(small);
        const Entity hull = scene.CreateEntity("Coque", small);
        scene.Get<TransformComponent>(hull).scale = {2.0f, 2.0f, 2.0f};
        scene.Add<ColliderComponent>(hull);
        PhysicsWorld world;
        Run(world, scene, 2.0);
        CHECK(scene.Get<ShipComponent>(small).grounded && scene.GetParent(small) == NullEntity);
        return true;
    }

    // Réglages absurdes (tailles nulles, rotation nulle, rebond parfait) : la simulation reste finie.
    bool RunDegenerateTests() {
        Scene scene;
        AddFloor(scene);
        for (int i = 0; i < 4; ++i) {
            const Entity entity = scene.CreateEntity("Poussière");
            TransformComponent& transform = scene.Get<TransformComponent>(entity);
            transform.position = {0.4 * i, 1.0 + i, 0.0};
            if (i == 3) {
                transform.rotation = Math::Quaternionf{0.0f, 0.0f, 0.0f, 0.0f};
            }
            ColliderComponent& collider = scene.Add<ColliderComponent>(entity);
            collider.shape = i % 2 ? ColliderShape::Sphere : ColliderShape::Box;
            collider.size = {0.0f, 0.5f, 0.0f};
            collider.radius = 0.0f;
            collider.center = {1.0f, 1.0f, 1.0f};
            collider.simulatePhysics = true;
            collider.restitution = 1.0f;
            collider.mass = i == 0 ? 2.0f : 0.0f;
        }
        PhysicsWorld world;
        Run(world, scene, 5.0);
        CHECK(world.GetBodyCount() == 5);
        for (const auto [entity, transform] : scene.GetRegistry().view<const TransformComponent>().each()) {
            CHECK(std::isfinite(transform.position.x) && std::isfinite(transform.position.y) && std::isfinite(transform.position.z));
        }
        return true;
    }

    bool RunCharacterTests() {
        Scene scene;
        AddFloor(scene);
        // Mur de 1 m d'épaisseur centré sur x = 3 : sa face avant est à x = 2,5.
        const Entity wall = scene.CreateEntity("Mur");
        TransformComponent& wallTransform = scene.Get<TransformComponent>(wall);
        wallTransform.position = {3.0, 1.0, 0.0};
        wallTransform.scale = {1.0f, 2.0f, 10.0f};
        scene.Add<ColliderComponent>(wall);

        const Entity hero = scene.CreateEntity("Joueur");
        scene.Get<TransformComponent>(hero).position = {0.0, 0.5, 0.0}; // lâché un peu au-dessus du sol
        scene.Add<CharacterComponent>(hero);

        PhysicsWorld world;
        Run(world, scene, 1.0);
        CHECK(world.GetPlayer() == hero);
        // Retombé sur le sol : les pieds à y = 0.
        CHECK(std::abs(scene.Get<TransformComponent>(hero).position.y) < 0.05);

        // Appui bref (0,1 s) : à 10 m/s², il n'atteint que 1 m/s, puis freine aussi vite : 10 cm parcourus.
        Run(world, scene, 0.1, Walk(1.0f));
        const float tapped = scene.Get<CharacterComponent>(hero).groundSpeed;
        CHECK(tapped > 0.8f && tapped < 1.2f);
        Run(world, scene, 0.3);
        CHECK(scene.Get<CharacterComponent>(hero).groundSpeed < 0.01f);
        const double tap = scene.Get<TransformComponent>(hero).position.x;
        CHECK(tap > 0.07 && tap < 0.13);

        // Marche vers +x (2 m/s, atteints en 0,2 s, pendant 0,5 s), puis court jusqu'au mur : il s'arrête contre
        // (rayon 0,3 m).
        Run(world, scene, 0.5, Walk(1.0f));
        const double walked = scene.Get<TransformComponent>(hero).position.x;
        CHECK(walked > 0.8 && walked < 1.1);
        Run(world, scene, 3.0, Walk(1.0f, true));
        const double stopped = scene.Get<TransformComponent>(hero).position.x;
        CHECK(stopped > 2.1 && stopped < 2.25);
        // Il s'est tourné vers sa marche : son +z (l'avant d'un modèle glTF) pointe vers +x.
        const Math::Vector3f facing = scene.Get<TransformComponent>(hero).rotation.Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f});
        CHECK(facing.x > 0.95f);

        // Saut : il monte d'environ 1 m, puis retombe au sol.
        CharacterInput jump;
        jump.jump = true;
        world.Update(scene, Frame, jump);
        double highest = 0.0;
        float longestAir = 0.0f;
        for (int frame = 0; frame < 120; ++frame) {
            world.Update(scene, Frame, {});
            highest = std::max(highest, scene.Get<TransformComponent>(hero).position.y);
            longestAir = std::max(longestAir, scene.Get<CharacterComponent>(hero).airTime);
        }
        CHECK(highest > 0.8 && highest < 1.3);
        // Environ 0,9 s en l'air (4,5 m/s vers le haut, gravité 9,81), puis de nouveau au sol.
        CHECK(longestAir > 0.7f && longestAir < 1.1f && scene.Get<CharacterComponent>(hero).airTime == 0.0f);
        CHECK(std::abs(scene.Get<TransformComponent>(hero).position.y) < 0.05);

        // Même saut quelle que soit la cadence : à 300 images/s, l'appui tombe le plus souvent sur une image sans pas
        // de physique (il était perdu), d'où les cinq places de l'appui parmi les images d'un pas ; à 20 images/s, trois
        // pas par image (il ne doit pas compter trois fois).
        for (const auto& [frameSeconds, phase] : {std::pair{1.0 / 300.0, 0}, std::pair{1.0 / 300.0, 1}, std::pair{1.0 / 300.0, 2},
                                                 std::pair{1.0 / 300.0, 3}, std::pair{1.0 / 300.0, 4}, std::pair{1.0 / 20.0, 0}}) {
            for (int frame = 0; frame < 150 + phase; ++frame) {
                world.Update(scene, frameSeconds, {});
            }
            world.Update(scene, frameSeconds, jump);
            double top = 0.0;
            for (double t = 0.0; t < 1.5; t += frameSeconds) {
                world.Update(scene, frameSeconds, {});
                top = std::max(top, scene.Get<TransformComponent>(hero).position.y);
            }
            CHECK(top > 0.8 && top < 1.3);
        }
        return true;
    }

    // Deux personnages : ni l'un ni l'autre ne décolle, qu'ils soient côte à côte, l'un dans l'autre, ou que le joueur
    // marche droit sur l'autre.
    // Immobile sur une pente douce (10° et 30°), il ne glisse pas ; au-delà de la pente maximale (60°), il glisse.
    bool RunSlopeTests() {
        for (const float degrees : {10.0f, 30.0f, 60.0f}) {
            Scene scene;
            const Entity ramp = AddFloor(scene);
            TransformComponent& rampTransform = scene.Get<TransformComponent>(ramp);
            rampTransform.position = {0.0, 0.0, 0.0};
            rampTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, degrees * std::numbers::pi_v<float> / 180.0f);
            const Entity hero = scene.CreateEntity("Joueur");
            scene.Get<TransformComponent>(hero).position = {0.0, 0.5, 0.0};
            scene.Add<CharacterComponent>(hero);

            PhysicsWorld world;
            Run(world, scene, 1.0); // posé
            const Math::Vector3d start = scene.Get<TransformComponent>(hero).position;
            Run(world, scene, 3.0);
            const double drift = Math::Length(scene.Get<TransformComponent>(hero).position - start);
            CHECK(degrees > 50.0f ? drift > 1.0 : drift < 0.01);
        }
        return true;
    }

    bool RunTwoCharactersTests() {
        for (const double gap : {1.0, 0.2, 0.0}) {
            Scene scene;
            AddFloor(scene);
            const Entity hero = scene.CreateEntity("Joueur");
            scene.Add<CharacterComponent>(hero);
            const Entity other = scene.CreateEntity("Autre");
            scene.Get<TransformComponent>(other).position = {gap, 0.0, 0.0};
            scene.Add<CharacterComponent>(other);

            PhysicsWorld world;
            double highest = 0.0;
            for (int frame = 0; frame < 300; ++frame) {
                world.Update(scene, Frame, frame < 150 ? Walk(1.0f) : CharacterInput{});
                highest = std::max({highest, scene.Get<TransformComponent>(hero).position.y,
                                    scene.Get<TransformComponent>(other).position.y});
            }
            std::printf("  écart %.1f : plus haut %.3f, joueur y=%.3f, autre y=%.3f\n", gap, highest,
                        scene.Get<TransformComponent>(hero).position.y, scene.Get<TransformComponent>(other).position.y);
            CHECK(highest < 0.3);
        }
        return true;
    }

    // Vaisseau qui avance et vire, sans sol dans le monde : à bord, le joueur, un PNJ et une caisse restent posés
    // sur le pont, et le joueur y marche normalement.
    bool RunShipTests() {
        Scene scene;
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {100.0, 50.0, -30.0};
        // Personne aux commandes : sans fallsWithoutPilot décoché, il tomberait (RunShipFallTests).
        scene.Add<ShipComponent>(ship, ShipComponent{.velocity = {0.0f, 0.0f, -20.0f}, .angularVelocity = {0.0f, 30.0f, 0.0f},
                                                     .fallsWithoutPilot = false});
        const Entity deck = scene.CreateEntity("Pont", ship);
        TransformComponent& deckTransform = scene.Get<TransformComponent>(deck);
        deckTransform.position = {0.0, -0.1, 0.0};
        deckTransform.scale = {10.0f, 0.2f, 20.0f};
        scene.Add<ColliderComponent>(deck);
        const Entity hero = scene.CreateEntity("Joueur", ship);
        scene.Get<TransformComponent>(hero).position = {0.0, 0.3, 0.0};
        scene.Add<CharacterComponent>(hero);
        const Entity crew = scene.CreateEntity("PNJ", ship);
        scene.Get<TransformComponent>(crew).position = {-2.0, 0.0, 3.0};
        scene.Add<CharacterComponent>(crew).player = false;
        const Entity crate = scene.CreateEntity("Caisse", ship);
        scene.Get<TransformComponent>(crate).position = {2.0, 1.0, 0.0};
        scene.Add<ColliderComponent>(crate).simulatePhysics = true;

        PhysicsWorld world;
        Run(world, scene, 5.0);
        CHECK(world.GetBodyCount() == 2 && world.GetPlayer() == hero);
        // Le vaisseau a bien bougé (20 m/s pendant 5 s, en virant) et tourné (30°/s).
        const Math::WorldPosition shipPosition = scene.GetWorldPosition(ship);
        const double travelled = Math::Length(Math::Delta(Math::WorldPosition{{}, {100.0, 50.0, -30.0}}, shipPosition));
        CHECK(travelled > 50.0 && travelled < 101.0);
        // À bord, rien n'a glissé ni décollé (positions dans le repère du vaisseau).
        const Math::Vector3d heroLocal = scene.Get<TransformComponent>(hero).position;
        CHECK(std::abs(heroLocal.y) < 0.05 && std::abs(heroLocal.x) < 0.05 && std::abs(heroLocal.z) < 0.05);
        const Math::Vector3d crewLocal = scene.Get<TransformComponent>(crew).position;
        CHECK(std::abs(crewLocal.y) < 0.05 && std::abs(crewLocal.x + 2.0) < 0.05 && std::abs(crewLocal.z - 3.0) < 0.05);
        CHECK(std::abs(scene.Get<TransformComponent>(crate).position.y - 0.5) < 0.05);
        // Dans le monde, le joueur a suivi le vaisseau.
        CHECK(Math::Length(Math::Delta(shipPosition, scene.GetWorldPosition(hero))) < 0.1);

        // Il marche (vers +x du monde, 2 m/s pendant 1 s) : 2 m sur le pont, dans le repère du vaisseau.
        Run(world, scene, 1.0, Walk(1.0f));
        const Math::Vector3d walked = scene.Get<TransformComponent>(hero).position;
        CHECK(std::abs(walked.y) < 0.05);
        const double distance = std::sqrt(walked.x * walked.x + walked.z * walked.z);
        CHECK(distance > 1.7 && distance < 2.2);

        // La caisse sort du vaisseau (plus d'enfant) : son corps passe dans le monde de la scène.
        scene.SetParent(crate, NullEntity);
        world.Update(scene, Frame, {});
        CHECK(world.GetBodyCount() == 2);
        // Le vaisseau disparaît : son monde avec lui.
        scene.DestroyEntity(ship);
        world.Update(scene, Frame, {});
        CHECK(world.GetBodyCount() == 1 && world.GetPlayer() == NullEntity);
        return true;
    }

    // Vaisseau posé (tourné d'un quart de tour) avec un pont 20 cm au-dessus du sol : le joueur descend du pont et
    // marche sur le sol du monde sans le traverser, puis remonte à bord. Il change de parent à chaque fois.
    bool RunBoardingTests() {
        Scene scene;
        AddFloor(scene);
        const Entity ship = scene.CreateEntity("Vaisseau");
        TransformComponent& shipTransform = scene.Get<TransformComponent>(ship);
        shipTransform.position = {5.0, 0.0, 0.0};
        shipTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, std::numbers::pi_v<float> / 2.0f);
        scene.Add<ShipComponent>(ship);
        const Entity deck = scene.CreateEntity("Pont", ship);
        TransformComponent& deckTransform = scene.Get<TransformComponent>(deck);
        deckTransform.position = {0.0, 0.1, 0.0};
        deckTransform.scale = {4.0f, 0.2f, 4.0f}; // x de 3 à 7 dans le monde
        scene.Add<ColliderComponent>(deck);
        const Entity hero = scene.CreateEntity("Joueur", ship);
        scene.Get<TransformComponent>(hero).position = {0.0, 0.2, 0.0};
        scene.Add<CharacterComponent>(hero);

        PhysicsWorld world;
        Run(world, scene, 0.5);
        CHECK(scene.GetParent(hero) == ship);
        CHECK(std::abs(scene.Get<TransformComponent>(hero).position.y - 0.2) < 0.05);

        // Il descend vers +x (2 m/s) : sorti du vaisseau, debout sur le sol.
        Run(world, scene, 1.8, Walk(1.0f));
        Run(world, scene, 0.5);
        CHECK(scene.GetParent(hero) == NullEntity);
        const Math::Vector3d outside = scene.GetWorldPosition(hero).offset;
        CHECK(std::abs(outside.y) < 0.05 && outside.x > 7.5);
        // Du dehors, le pont est solide (copie dans le monde) : pas de corps en plus comptés.
        CHECK(world.GetBodyCount() == 2);

        // Il revient (vers -x) : il monte sur le pont et repasse à bord.
        Run(world, scene, 2.0, Walk(-1.0f));
        Run(world, scene, 0.5);
        CHECK(scene.GetParent(hero) == ship);
        const Math::Vector3d aboard = scene.GetWorldPosition(hero).offset;
        CHECK(std::abs(aboard.y - 0.2) < 0.05 && aboard.x > 3.0 && aboard.x < 7.0);
        return true;
    }

    // Plateforme mobile (ColliderComponent::movable) hors de tout vaisseau : déplacée par le jeu, elle porte celui qui
    // est dessus dans tous les sens, et ne garde pas sa vitesse une fois arrêtée.
    bool RunMovablePlatformTests() {
        Scene scene;
        AddFloor(scene);
        const Entity platform = scene.CreateEntity("Plateforme");
        scene.Get<TransformComponent>(platform).position = {0.0, 0.1, 0.0};
        ColliderComponent& collider = scene.Add<ColliderComponent>(platform);
        collider.size = {2.0f, 0.2f, 2.0f};
        collider.movable = true;
        const Entity hero = scene.CreateEntity("Joueur");
        scene.Get<TransformComponent>(hero).position = {0.5, 0.2, 0.0};
        scene.Add<CharacterComponent>(hero);
        PhysicsWorld world;
        Run(world, scene, 0.5);
        const auto carry = [&](Math::Vector3d speed) {
            for (int frame = 0; frame < 120; ++frame) {
                scene.Get<TransformComponent>(platform).position += speed * Frame;
                world.Update(scene, Frame, {});
            }
            Run(world, scene, 0.5);
            const Math::Vector3d gap = scene.Get<TransformComponent>(hero).position - scene.Get<TransformComponent>(platform).position;
            return std::abs(gap.x - 0.5) < 0.05 && std::abs(gap.y - 0.1) < 0.05 && std::abs(gap.z) < 0.05;
        };
        CHECK(carry({0.0, 1.5, 0.0}));
        CHECK(carry({1.0, 0.0, -0.5}));
        CHECK(carry({0.0, -1.5, 0.0}));
        return true;
    }

    // Caméra qui suit le joueur : les murs et les coques l'arrêtent, pas les caisses, les personnages ni la coque
    // du vaisseau où il se trouve.
    bool RunCameraTests() {
        const auto addBox = [](Scene& scene, const char* name, Entity parent, Math::Vector3d position, Math::Vector3f scale) {
            const Entity entity = scene.CreateEntity(name, parent);
            TransformComponent& transform = scene.Get<TransformComponent>(entity);
            transform.position = position;
            transform.scale = scale;
            scene.Add<ColliderComponent>(entity);
            return entity;
        };
        constexpr float Radius = 0.2f;
        const Math::Vector3f forward{0.0f, 0.0f, 1.0f};

        Scene scene;
        AddFloor(scene);
        const Entity hero = scene.CreateEntity("Joueur");
        scene.Add<CharacterComponent>(hero);
        addBox(scene, "Mur", NullEntity, {0.0, 2.5, 5.0}, {10.0f, 5.0f, 0.2f}); // face avant à z = 4,9
        const Entity crate = addBox(scene, "Caisse", NullEntity, {0.0, 1.6, 2.0}, {1.0f, 1.0f, 1.0f});
        scene.Get<ColliderComponent>(crate).simulatePhysics = true;
        const Entity crew = scene.CreateEntity("PNJ");
        scene.Get<TransformComponent>(crew).position = {0.0, 0.0, 3.0};
        scene.Add<CharacterComponent>(crew).player = false;

        PhysicsWorld world;
        world.Update(scene, 0.0, {}); // corps créés, rien n'a bougé
        const Math::WorldPosition eye{{}, {0.0, 1.6, 0.0}};
        CHECK(std::abs(world.CastCamera(scene, hero, eye, forward, 10.0f, Radius) - 4.7f) < 0.05f);
        CHECK(world.CastCamera(scene, hero, eye, forward, 3.0f, Radius) == 3.0f);
        CHECK(world.CastCamera(scene, hero, eye, forward * -1.0f, 3.0f, Radius) == 3.0f);

        // Un vaisseau (coque pleine de 6 x 4 x 6 m) au loin derrière : sa coque arrête la caméra.
        const Entity ship = addBox(scene, "Vaisseau", NullEntity, {0.0, 2.0, -10.0}, {6.0f, 4.0f, 6.0f});
        scene.Add<ShipComponent>(ship);
        world.Update(scene, 0.0, {});
        CHECK(std::abs(world.CastCamera(scene, hero, eye, forward * -1.0f, 20.0f, Radius) - 6.8f) < 0.05f);

        // Le joueur monte à bord (le vaisseau tourné d'un quart de tour) : la coque ne gêne plus, la cloison
        // intérieure si, dans le repère du vaisseau.
        TransformComponent& shipTransform = scene.Get<TransformComponent>(ship);
        shipTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, std::numbers::pi_v<float> / 2.0f);
        shipTransform.scale = {1.0f, 1.0f, 1.0f};
        scene.Get<ColliderComponent>(ship).size = {6.0f, 4.0f, 6.0f};
        addBox(scene, "Cloison", ship, {0.0, 0.0, 2.0}, {6.0f, 4.0f, 0.2f}); // locale +z : +x dans le monde
        scene.SetParent(hero, ship);
        scene.Get<TransformComponent>(hero).position = {0.0, -2.0, 0.0};
        world.Update(scene, 0.0, {});
        const Math::WorldPosition inside{{}, {0.0, 1.6, -10.0}};
        CHECK(std::abs(world.CastCamera(scene, hero, inside, {1.0f, 0.0f, 0.0f}, 10.0f, Radius) - 1.7f) < 0.05f);
        CHECK(world.CastCamera(scene, hero, inside, {-1.0f, 0.0f, 0.0f}, 2.5f, Radius) == 2.5f);

        // Vue extérieure du vaisseau piloté : ni sa coque, ni son décor de bord (la cloison, ni sa copie dans le monde
        // extérieur) n'arrêtent la caméra ; le mur, si.
        CHECK(world.CastCamera(scene, hero, inside, {1.0f, 0.0f, 0.0f}, 10.0f, Radius, ship) == 10.0f);
        CHECK(std::abs(world.CastCamera(scene, hero, inside, forward, 30.0f, Radius, ship) - 14.7f) < 0.05f);
        return true;
    }

    // Poste de pilotage : le joueur s'y assoit (E), y reste posé pendant que le vaisseau accélère et vire sous ses
    // commandes, puis se relève devant le siège.
    // Seats::Sit (outils de l'éditeur) : assis tout de suite, loin du siège et hors du vaisseau ; il y monte et le
    // pilote. Un siège pris est refusé ; StandUp le relève à bord.
    bool RunSeatSitTests() {
        Scene scene;
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Add<ShipComponent>(ship).velocity = {0.0f, 0.0f, -5.0f};
        const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
        scene.Get<TransformComponent>(seat).position = {0.0, 0.0, -3.0};
        scene.Add<SeatComponent>(seat).pilot = true;
        const Entity hero = scene.CreateEntity("Joueur");
        scene.Get<TransformComponent>(hero).position = {50.0, 0.0, 0.0};
        scene.Add<CharacterComponent>(hero);
        const Entity other = scene.CreateEntity("Passager");
        scene.Add<CharacterComponent>(other).player = false;

        CHECK(Seats::Sit(scene, hero, seat));
        const CharacterComponent& character = scene.Get<CharacterComponent>(hero);
        CHECK(character.seat == seat && character.seatState == SeatState::Seated);
        CHECK(scene.GetParent(hero) == ship);
        CHECK(Ships::GetPilotedShip(scene, hero) == ship);
        CHECK(std::abs(scene.Get<ShipComponent>(ship).cruiseSpeed - 5.0f) < 1.0e-4f); // garde sa vitesse vers l'avant
        CHECK(!Seats::Sit(scene, other, seat));
        CHECK(!Seats::Sit(scene, hero, ship)); // pas un siège
        Seats::StandUp(scene, hero);
        CHECK(character.seat == NullEntity && character.seatState == SeatState::Standing);
        CHECK(scene.GetParent(hero) == ship);
        return true;
    }

    bool RunSeatTests() {
        Scene scene;
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {0.0, 10.0, 0.0};
        scene.Add<ShipComponent>(ship);
        const Entity deck = scene.CreateEntity("Pont", ship);
        TransformComponent& deckTransform = scene.Get<TransformComponent>(deck);
        deckTransform.position = {0.0, -0.1, 0.0};
        deckTransform.scale = {10.0f, 0.2f, 20.0f};
        scene.Add<ColliderComponent>(deck);
        const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
        scene.Get<TransformComponent>(seat).position = {0.0, 0.0, -3.0};
        scene.Add<SeatComponent>(seat).pilot = true;
        const Entity hero = scene.CreateEntity("Joueur", ship);
        scene.Get<TransformComponent>(hero).position = {3.0, 0.0, -2.0};
        scene.Add<CharacterComponent>(hero);

        PhysicsWorld world;
        const Seats::DurationsFunction durations = [](Entity) { return Seats::Durations{1.0f, 1.0f}; };
        const auto frames = [&](double seconds, const ShipInput& input, bool interact = false) {
            for (int frame = 0; frame < static_cast<int>(std::lround(seconds / Frame)); ++frame) {
                Seats::Update(scene, world.GetPlayer(), Frame, {.interact = interact}, durations);
                Ships::Update(scene, Ships::GetPilotedShip(scene, world.GetPlayer()), Frame, input);
                world.Update(scene, Frame, {});
            }
        };
        frames(0.5, {});
        // Trop loin (plus de 1,5 m) : rien.
        frames(Frame, {}, true);
        const CharacterComponent& character = scene.Get<CharacterComponent>(hero);
        CHECK(character.seat == NullEntity && character.seatState == SeatState::Standing);

        // Il s'approche (vers -x, 1,4 s à 2 m/s), puis s'assoit, posé sur le siège dès le début de l'animation.
        Run(world, scene, 1.4, Walk(-1.0f));
        frames(0.3, {});
        frames(Frame, {}, true);
        CHECK(character.seat == seat && character.seatState == SeatState::SittingDown);
        frames(0.5, {});
        const Math::Vector3d onSeat = scene.Get<TransformComponent>(hero).position;
        CHECK(std::abs(onSeat.x) < 0.01 && std::abs(onSeat.z + 3.0) < 0.01);
        CHECK(Seats::GetPilotSeat(scene, hero) == NullEntity); // pas encore assis
        frames(0.6, {});
        CHECK(character.seatState == SeatState::Seated && Seats::GetPilotSeat(scene, hero) == seat);

        // Aux commandes : 2 s de poussée à 10 m/s² (vitesse de croisière 20 m/s, suivie à 10 m/s² près), puis le
        // vaisseau roule à droite tant que E est tenue, sa vitesse de rotation atteinte à 360 °/s².
        frames(2.0, {.thrust = 1.0f});
        ShipComponent& shipComponent = scene.Get<ShipComponent>(ship);
        CHECK(std::abs(shipComponent.velocity.z + 20.0f) < 0.5f && std::abs(shipComponent.cruiseSpeed - 20.0f) < 0.5f);
        shipComponent.turnRate = {30.0f, 30.0f, 30.0f};
        shipComponent.turnAcceleration = {360.0f, 360.0f, 360.0f};
        frames(Frame, {.roll = 1.0f});
        CHECK(std::abs(shipComponent.angularVelocity.z + 6.0f) < 1.0e-3f); // 360 °/s² pendant 1/60 s
        frames(0.25, {.roll = 1.0f});
        CHECK(shipComponent.angularVelocity.z == -shipComponent.turnRate.z && std::abs(shipComponent.velocity.z + 20.0f) < 0.5f);
        frames(0.25, {});
        CHECK(shipComponent.angularVelocity == Math::Vector3f{});
        // Manche à mi-course (nez vers le haut) : la moitié de la vitesse de tangage, prise à son accélération, et
        // gardée tant que le manche reste incliné ; ramené au centre, le vaisseau cesse de tourner.
        frames(Frame, {.stickPitch = 0.5f});
        CHECK(std::abs(shipComponent.angularVelocity.x - 6.0f) < 1.0e-3f && shipComponent.angularVelocity.y == 0.0f);
        frames(0.5, {.stickPitch = 0.5f});
        CHECK(shipComponent.angularVelocity.x == 15.0f);
        frames(0.25, {});
        CHECK(shipComponent.angularVelocity == Math::Vector3f{});
        // Lacet lourd (60 °/s²) : au bout d'une demi-seconde à fond, il n'a pris que 30 °/s des 90 demandés.
        shipComponent.turnRate = {90.0f, 90.0f, 90.0f};
        shipComponent.turnAcceleration.y = 60.0f;
        frames(0.5, {.stickYaw = 1.0f});
        CHECK(std::abs(shipComponent.angularVelocity.y - 30.0f) < 1.0e-3f);
        // Virage serré (90 °/s pendant 0,5 s, bien plus vite que ses propulseurs ne corrigent).
        shipComponent.turnAcceleration.y = 360.0f;
        frames(0.5, {.stickYaw = 1.0f});
        CHECK(shipComponent.angularVelocity.y == shipComponent.turnRate.y);
        // Inertie : il a tourné à gauche, sa vitesse va encore vers l'ancienne direction (sa droite), puis les
        // propulseurs le remettent dans l'axe à la vitesse de croisière.
        CHECK(shipComponent.velocity.x > 5.0f);
        shipComponent.turnRate = {30.0f, 30.0f, 30.0f};
        frames(3.0, {});
        CHECK(shipComponent.angularVelocity == Math::Vector3f{} && std::abs(shipComponent.velocity.x) < 1.0e-3f
              && std::abs(shipComponent.velocity.z + 20.0f) < 0.5f);
        // Glissement et montée : il prend sa vitesse de glissement (10 m/s, 1 s à 10 m/s²) tant que les touches sont
        // tenues, puis revient à l'arrêt sur ces axes ; la vitesse de croisière reste.
        frames(1.0, {.strafe = 1.0f, .lift = 1.0f});
        CHECK(std::abs(shipComponent.velocity.x - shipComponent.strafeSpeed) < 1.0e-3f
              && std::abs(shipComponent.velocity.y - shipComponent.strafeSpeed) < 1.0e-3f);
        frames(1.0, {});
        CHECK(std::abs(shipComponent.velocity.x) < 1.0e-3f && std::abs(shipComponent.velocity.y) < 1.0e-3f
              && std::abs(shipComponent.velocity.z + 20.0f) < 0.5f);
        // Glissement vif : 0,3 fois la vitesse max (100 m/s), pris et perdu deux fois plus vite.
        frames(0.5, {.strafe = 1.0f, .agile = 1.0f});
        CHECK(std::abs(shipComponent.velocity.x - 10.0f) < 1.0e-2f);
        frames(1.2, {.strafe = 1.0f, .agile = 1.0f});
        CHECK(std::abs(shipComponent.velocity.x - 30.0f) < 1.0e-2f && std::abs(shipComponent.velocity.z + 20.0f) < 0.5f);
        // Retour au doux, touche toujours tenue : il ralentit jusqu'au glissement doux.
        frames(2.1, {.strafe = 1.0f});
        CHECK(std::abs(shipComponent.velocity.x - shipComponent.strafeSpeed) < 1.0e-3f);
        frames(1.1, {});
        // Espace : il freine jusqu'à l'arrêt (20 m/s, rétrofusées à 30 m/s² : 0,67 s), et ne repart pas.
        frames(0.5, {.brake = true});
        CHECK(std::abs(shipComponent.velocity.z + 5.0f) < 0.5f);
        frames(0.5, {.brake = true});
        frames(0.5, {});
        CHECK(shipComponent.velocity == Math::Vector3f{} && shipComponent.cruiseSpeed == 0.0f);
        // Il a suivi le vaisseau sans bouger de son siège.
        const Math::Vector3d still = scene.Get<TransformComponent>(hero).position;
        CHECK(std::abs(still.x) < 0.01 && std::abs(still.z + 3.0) < 0.01 && std::abs(still.y) < 0.01);
        CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(seat), scene.GetWorldPosition(hero))) < 0.01);

        // Il se relève : toujours posé pendant l'animation, puis debout un demi-mètre devant le siège.
        frames(Frame, {}, true);
        CHECK(character.seatState == SeatState::StandingUp);
        frames(1.1, {});
        CHECK(character.seat == NullEntity && character.seatState == SeatState::Standing);
        frames(0.5, {});
        const Math::Vector3d stood = scene.Get<TransformComponent>(hero).position;
        CHECK(std::abs(stood.x) < 0.05 && std::abs(stood.z + 3.5) < 0.05 && std::abs(stood.y) < 0.05);

        // Sortie réglée derrière le siège (cockpit étroit) : il se relève 1,2 m derrière.
        scene.Get<SeatComponent>(seat).exit = {0.0f, 0.0f, 1.2f};
        frames(Frame, {}, true);
        frames(1.1, {});
        CHECK(character.seatState == SeatState::Seated);
        frames(Frame, {}, true);
        frames(1.6, {});
        const Math::Vector3d behind = scene.Get<TransformComponent>(hero).position;
        CHECK(character.seatState == SeatState::Standing);
        CHECK(std::abs(behind.x) < 0.05 && std::abs(behind.z + 1.8) < 0.05 && std::abs(behind.y) < 0.05);
        return true;
    }

    // Vaisseau posé le nez sur une butte : la sortie du siège, prévue au ras d'un sol plat, tombe sous la surface du
    // relief. Le joueur se relève sur la butte, pas dessous. La butte est plus basse que l'œil, puis le cache.
    bool RunSeatMoundTests() {
        for (const float top : {1.5f, 5.0f}) {
            Scene scene;
            AddFloor(scene);
            const Entity mound = scene.CreateEntity("Butte");
            TransformComponent& moundTransform = scene.Get<TransformComponent>(mound);
            moundTransform.position = {0.0, top * 0.5, -8.0};
            moundTransform.scale = {10.0f, top, 6.0f}; // de z = -11 à -5
            scene.Add<ColliderComponent>(mound);
            const Entity ship = scene.CreateEntity("Chasseur");
            scene.Get<TransformComponent>(ship).position = {0.0, 1.66, 0.0};
            scene.Add<ShipComponent>(ship).fallsWithoutPilot = false;
            const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
            SeatComponent& component = scene.Add<SeatComponent>(seat);
            component.pilot = true;
            component.exit = {-1.0f, -1.66f, -6.0f}; // devant le nez, dans la butte
            const Entity hero = scene.CreateEntity("Joueur");
            scene.Add<CharacterComponent>(hero);

            PhysicsWorld world;
            const auto frames = [&](double seconds) {
                for (int frame = 0; frame < static_cast<int>(std::lround(seconds / Frame)); ++frame) {
                    world.Update(scene, Frame, {});
                }
            };
            CHECK(Seats::Sit(scene, hero, seat));
            frames(0.2);
            Seats::StandUp(scene, hero);
            frames(1.0);
            CHECK(scene.GetParent(hero) == NullEntity);
            const Math::Vector3d feet = Math::Delta({}, scene.GetWorldPosition(hero));
            CHECK(std::abs(feet.x + 1.0) < 0.05 && std::abs(feet.y - top) < 0.05 && std::abs(feet.z + 6.0) < 0.05);
        }
        return true;
    }

    // Siège à grande portée (chasseur) : du dehors, E monte à bord, droit sur le siège ; en se relevant, le joueur
    // sort au sol à côté du vaisseau et repasse dans le monde du dehors.
    bool RunSeatBoardingTests() {
        Scene scene;
        AddFloor(scene);
        const Entity ship = scene.CreateEntity("Chasseur");
        scene.Get<TransformComponent>(ship).position = {0.0, 2.3, 0.0};
        scene.Add<ShipComponent>(ship).fallsWithoutPilot = false; // sans train : tenu à 2,3 m comme sur ses roues
        const Entity deck = scene.CreateEntity("Plancher", ship);
        TransformComponent& deckTransform = scene.Get<TransformComponent>(deck);
        deckTransform.position = {0.0, -0.1, 0.0};
        deckTransform.scale = {3.0f, 0.2f, 6.0f};
        scene.Add<ColliderComponent>(deck);
        const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
        scene.Get<TransformComponent>(seat).position = {0.0, 0.0, -1.0};
        SeatComponent& component = scene.Add<SeatComponent>(seat);
        component.pilot = true;
        component.reach = 8.0f;
        component.exit = {-3.0f, -2.3f, 0.0f}; // au sol, à gauche du vaisseau
        const Entity hero = scene.CreateEntity("Joueur");
        scene.Get<TransformComponent>(hero).position = {5.0, 0.0, 0.0};
        scene.Add<CharacterComponent>(hero);

        PhysicsWorld world;
        const auto frames = [&](double seconds, const ShipInput& input, bool interact = false) {
            for (int frame = 0; frame < static_cast<int>(std::lround(seconds / Frame)); ++frame) {
                Seats::Update(scene, world.GetPlayer(), Frame, {.interact = interact}, {});
                Ships::Update(scene, Ships::GetPilotedShip(scene, world.GetPlayer()), Frame, input);
                world.Update(scene, Frame, {});
            }
        };
        frames(0.5, {});
        const CharacterComponent& character = scene.Get<CharacterComponent>(hero);
        // A 5,6 m du siège, dehors : E le met aux commandes, à bord du chasseur.
        frames(Frame, {}, true);
        CHECK(character.seat == seat && character.seatState == SeatState::Seated);
        CHECK(scene.GetParent(hero) == ship);
        frames(0.2, {});
        CHECK(Math::Length(Math::Delta(scene.GetWorldPosition(seat), scene.GetWorldPosition(hero))) < 0.01);
        CHECK(Seats::GetPilotSeat(scene, hero) == seat);

        // Il se relève : au sol à côté du vaisseau, puis rendu au monde du dehors.
        frames(Frame, {}, true);
        CHECK(character.seat == NullEntity && character.seatState == SeatState::Standing);
        frames(1.0, {});
        CHECK(scene.GetParent(hero) == NullEntity);
        const Math::Vector3d outside = Math::Delta({}, scene.GetWorldPosition(hero));
        CHECK(std::abs(outside.x + 3.0) < 0.05 && std::abs(outside.y) < 0.05 && std::abs(outside.z + 1.0) < 0.05);

        // Remonte aux commandes. Stabilisation à plat : décolle, s'incline à droite, lâche le roulis ; les ailes reviennent à plat (sans
        // l'aide, l'inclinaison reste).
        frames(Frame, {}, true);
        CHECK(Seats::GetPilotSeat(scene, hero) == seat);
        const Math::Vector3f up{0.0f, 1.0f, 0.0f};
        const auto bank = [&] {
            const Math::Vector3f local = scene.GetWorldRotation(ship).Conjugate().Rotate(up);
            return std::atan2(local.x, local.y) * 180.0f / std::numbers::pi_v<float>;
        };
        ShipComponent& flight = scene.Get<ShipComponent>(ship);
        flight.levelAssist = true; // éteinte par défaut
        frames(1.0, {.lift = 1.0f, .up = up});
        frames(0.5, {.roll = 1.0f, .up = up});
        const float banked = bank();
        CHECK(banked < -8.0f);
        frames(3.0, {.up = up});
        CHECK(std::abs(bank()) < 1.0f);
        flight.levelAssist = false;
        frames(0.5, {.roll = 1.0f, .up = up});
        frames(0.5, {.up = up}); // le roulis s'arrête (100 °/s² par défaut)
        const float kept = bank();
        frames(1.0, {.up = up});
        CHECK(kept < -8.0f && std::abs(bank() - kept) < 1.0f);
        flight.levelAssist = true;
        frames(3.0, {.up = up});
        CHECK(std::abs(bank()) < 1.0f);
        // En orbite (level nul), l'aide s'efface : l'inclinaison reste, comme sans elle. Entière jusqu'à 2 km au-dessus
        // de l'atmosphère, nulle à 10 km.
        frames(0.5, {.roll = 1.0f, .up = up, .level = 0.0f});
        frames(0.5, {.up = up, .level = 0.0f});
        const float orbit = bank();
        frames(1.0, {.up = up, .level = 0.0f});
        CHECK(orbit < -8.0f && std::abs(bank() - orbit) < 1.0f);
        frames(3.0, {.up = up});
        CHECK(std::abs(bank()) < 1.0f);
        CHECK(Ships::GetLevelWeight(0.0) == 1.0f && Ships::GetLevelWeight(2000.0) == 1.0f);
        CHECK(std::abs(Ships::GetLevelWeight(6000.0) - 0.5f) < 0.001f && Ships::GetLevelWeight(213000.0) == 0.0f);

        // Dans l'air, la vitesse se range derrière le nez : un glissement de côté de 150 m/s fond en une seconde
        // (dans l'espace, les propulseurs n'en retirent que 10 m/s). La vitesse max y est la même que dans l'espace.
        flight.maxSpeed = 1000.0f;
        flight.velocity = {150.0f, 0.0f, -100.0f};
        flight.cruiseSpeed = 100.0f;
        frames(1.0, {.up = up});
        CHECK(flight.velocity.x > 135.0f);
        flight.velocity = {150.0f, 0.0f, -100.0f};
        frames(1.0, {.up = up, .air = 1.0f});
        CHECK(flight.velocity.x < 25.0f && std::abs(flight.velocity.z + 100.0f) < 1.0f);
        flight.cruiseSpeed = 1000.0f;
        frames(Frame, {.thrust = 1.0f, .up = up, .air = 1.0f});
        CHECK(std::abs(flight.cruiseSpeed - 1000.0f) < 0.01f);
        // Boost (x2) : la vitesse max double tant qu'il est tenu, puis revient.
        flight.acceleration = 2000.0f;
        frames(1.0, {.boost = true, .up = up, .air = 1.0f});
        CHECK(std::abs(flight.cruiseSpeed - 2000.0f) < 0.01f);
        CHECK(flight.throttle > 0.99f); // flammes à fond
        CHECK(Ships::GetSurge(flight) > 0.99f);
        frames(Frame, {.up = up, .air = 1.0f});
        CHECK(std::abs(flight.cruiseSpeed - 1000.0f) < 0.01f);

        // Mode voyage (x10 en 3 s) dans l'espace : à mi-régime, à peine plus que la vitesse max ; en régime, dix
        // fois ; le frein le coupe.
        flight.acceleration = 500.0f;
        flight.velocity = {0.0f, 0.0f, -1000.0f};
        flight.cruiseSpeed = 1000.0f;
        frames(Frame, {.travel = true, .up = up});
        CHECK(flight.travel);
        frames(1.5, {.up = up});
        CHECK(std::abs(flight.travelLevel - 0.5f) < 0.02f && flight.cruiseSpeed > 1000.0f && flight.cruiseSpeed < 5500.0f);
        frames(20.0, {.up = up});
        CHECK(flight.travelLevel == 1.0f && std::abs(flight.cruiseSpeed - 10000.0f) < 1.0f);
        frames(Frame, {.brake = true, .up = up});
        CHECK(!flight.travel && flight.cruiseSpeed == 0.0f);
        frames(3.0, {.up = up});
        CHECK(flight.travelLevel == 0.0f);
        // Pas dans l'air épais : Tab ne l'allume pas.
        frames(Frame, {.travel = true, .up = up, .air = 0.5f});
        CHECK(!flight.travel);

        // Arrêt du voyage (Tab) dans l'espace : la vitesse fond en douceur (moitié de l'excès en 3,5 s) au lieu de
        // fondre à 10 m/s² (la vitesse normale : 1 000 m/s, 2 000 en boost). Dans l'air, bien plus vite.
        const auto enterTravel = [&] {
            flight.acceleration = 500.0f;
            frames(Frame, {.travel = true, .up = up});
            frames(25.0, {.up = up});
            flight.acceleration = 10.0f;
            return flight.travelLevel == 1.0f && Math::Length(flight.velocity) > 9000.0f;
        };
        CHECK(enterTravel());
        frames(Frame, {.travel = true, .up = up});
        frames(3.0, {.up = up});
        CHECK(!flight.travel && Math::Length(flight.velocity) > 5000.0f);
        frames(30.0, {.up = up});
        CHECK(Math::Length(flight.velocity) < 2050.0f);
        // Dans l'air : entier en haute atmosphère (0,01), bridé de moitié à mi-chemin (0,135 : x5,5 au lieu de x10),
        // coupé dans l'air épais (0,5), où l'excès fond vite.
        CHECK(enterTravel());
        frames(3.0, {.up = up, .air = 0.01f});
        CHECK(flight.travel && flight.travelLevel == 1.0f && Math::Length(flight.velocity) > 9000.0f);
        frames(Frame, {.up = up, .air = 0.135f});
        CHECK(flight.travel && std::abs(flight.cruiseSpeed - 5500.0f) < 1.0f);
        frames(3.0, {.up = up, .air = 0.5f});
        CHECK(!flight.travel && flight.travelLevel == 0.0f && Math::Length(flight.velocity) < 5000.0f);
        frames(5.0, {.up = up, .air = 0.5f});
        CHECK(Math::Length(flight.velocity) < 2050.0f);

        // S ralentit trois fois plus fort que Z n'accélère : de 1 000 à 0 m/s en un peu plus de 33 s (10 m/s²).
        flight.velocity = {0.0f, 0.0f, -1000.0f};
        flight.cruiseSpeed = 1000.0f;
        frames(10.0, {.thrust = -1.0f, .up = up});
        CHECK(flight.cruiseSpeed < 710.0f && flight.velocity.z > -710.0f);
        CHECK(flight.throttle == 0.0f); // moteurs principaux coupés pour ralentir

        // Vers une planète, en voyage, la vitesse d'approche est bornée par la distance qui reste divisée par 3 s : à
        // 60 km, 20 km/s au plus ; à 1 km, la vitesse normale. Le nez droit sur elle.
        flight.acceleration = 5000.0f;
        flight.travelFactor = 50.0f;
        frames(Frame, {.travel = true, .up = up});
        frames(10.0, {.up = up});
        CHECK(flight.travelLevel == 1.0f && Math::Length(flight.velocity) > 49000.0f);
        const Math::Vector3f nose = scene.GetWorldRotation(ship).Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f});
        const Math::Vector3f planetUp = nose * -1.0f; // la planète droit devant
        frames(Frame, {.planetUp = planetUp, .planetDistance = 60000.0f});
        const auto closing = [&] { return -Math::Dot(scene.GetWorldRotation(ship).Rotate(flight.velocity), planetUp); };
        CHECK(closing() < 20001.0f && closing() > 19000.0f);
        frames(Frame, {.planetUp = planetUp, .planetDistance = 1000.0f});
        CHECK(closing() < 2001.0f);

        // Sans pilote, les moteurs se coupent (de 1 à 0 en 0,4 s).
        CHECK(flight.throttle > 0.99f);
        Ships::Update(scene, NullEntity, 0.2, {});
        CHECK(std::abs(flight.throttle - 0.5f) < 0.01f);
        CHECK(Ships::GetSurge(flight) < 0.05f); // vitesse tenue : flammes au rythme normal
        Ships::Update(scene, NullEntity, 0.5, {});
        CHECK(flight.throttle == 0.0f);

        // A plat à 5 km/s au-dessus d'une planète de 600 km : l'assiette et la vitesse suivent la courbure, l'altitude
        // reste la même sur 100 km (en ligne droite, elle monterait de 8 km ; le nez fixe finissait par piquer).
        flight.travel = false;
        flight.travelLevel = 0.0f;
        flight.maxSpeed = 6000.0f;
        flight.cruiseSpeed = 5000.0f;
        flight.velocity = {0.0f, 0.0f, -5000.0f};
        flight.angularVelocity = {};
        scene.Get<TransformComponent>(ship).rotation = {};
        scene.Get<TransformComponent>(ship).position = {0.0, 5000.0, 0.0};
        constexpr double Radius = 600000.0;
        const Math::Vector3d center{0.0, 5000.0 - Radius, 0.0};
        const auto altitude = [&] { return Math::Length((Math::Delta({}, scene.GetWorldPosition(ship)) - center)) - Radius; };
        for (int frame = 0; frame < static_cast<int>(std::lround(20.0 / Frame)); ++frame) {
            const Math::Vector3d offset = (Math::Delta({}, scene.GetWorldPosition(ship)) - center);
            const Math::Vector3f local = Math::Vector3f(Math::Normalize(offset));
            Ships::Update(scene, Ships::GetPilotedShip(scene, world.GetPlayer()), Frame,
                          {.up = local, .planetUp = local, .planetCenter = static_cast<float>(Math::Length(offset))});
            world.Update(scene, Frame, {});
        }
        CHECK(std::abs(altitude()) < 20.0);
        const Math::Vector3f localUp = Math::Vector3f(Math::Normalize((Math::Delta({}, scene.GetWorldPosition(ship)) - center)));
        CHECK(std::abs(Math::Dot(scene.GetWorldRotation(ship).Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f}), localUp)) < 0.01f);
        return true;
    }

    // Sol en maillage (ColliderShape::Mesh) : un carré de 10 m en deux triangles, dans un .gltf à côté de son .bin.
    void WriteMeshFloor(const std::filesystem::path& directory) {
        const float positions[] = {-5.0f, 0.0f, -5.0f, 5.0f, 0.0f, -5.0f, 5.0f, 0.0f, 5.0f, -5.0f, 0.0f, 5.0f};
        const std::uint32_t indices[] = {0, 2, 1, 0, 3, 2}; // antihoraires vus du dessus
        std::vector<char> buffer(sizeof(positions) + sizeof(indices));
        std::memcpy(buffer.data(), positions, sizeof(positions));
        std::memcpy(buffer.data() + sizeof(positions), indices, sizeof(indices));
        std::ofstream(directory / "sol.bin", std::ios::binary).write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::string json = R"({"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
            "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
            "accessors": [{"bufferView": 0, "componentType": 5126, "count": 4, "type": "VEC3", "min": [-5, 0, -5], "max": [5, 0, 5]},
                          {"bufferView": 1, "componentType": 5125, "count": 6, "type": "SCALAR"}],
            "bufferViews": [{"buffer": 0, "byteLength": 48}, {"buffer": 0, "byteOffset": 48, "byteLength": 24}],
            "buffers": [{"byteLength": 72, "uri": "sol.bin"}]})";
        std::ofstream(directory / "sol.gltf", std::ios::binary) << json;
    }

    bool RunMeshTests() {
        const std::filesystem::path directory = std::filesystem::temp_directory_path() / "FluxPhysicsTests";
        std::error_code error;
        std::filesystem::remove_all(directory, error);
        std::filesystem::create_directories(directory);
        WriteMeshFloor(directory);

        Scene scene;
        // Le carré agrandi 2 fois (20 m) : un personnage lâché à 8 m du centre, hors du carré d'origine, s'y pose.
        const Entity floor = scene.CreateEntity("Sol");
        scene.Get<TransformComponent>(floor).scale = {2.0f, 1.0f, 2.0f};
        ColliderComponent& collider = scene.Add<ColliderComponent>(floor);
        collider.shape = ColliderShape::Mesh;
        collider.mesh = "sol.gltf";
        collider.simulatePhysics = true; // impossible pour un maillage : reste immobile
        const Entity hero = scene.CreateEntity("Joueur");
        scene.Get<TransformComponent>(hero).position = {8.0, 2.0, 8.0};
        scene.Add<CharacterComponent>(hero);
        // Le même carré à 1,2 m, qui n'arrête que la caméra (une verrière) : le personnage le traverse en tombant.
        const Entity glass = scene.CreateEntity("Verrière");
        TransformComponent& glassTransform = scene.Get<TransformComponent>(glass);
        glassTransform.position = {0.0, 1.2, 0.0};
        glassTransform.scale = {2.0f, 1.0f, 2.0f};
        ColliderComponent& glassCollider = scene.Add<ColliderComponent>(glass);
        glassCollider.shape = ColliderShape::Mesh;
        glassCollider.mesh = "sol.gltf";
        glassCollider.cameraOnly = true;
        // Sans fichier (ni maillage, ni modèle) : pas de collision, sans planter.
        const Entity empty = scene.CreateEntity("Vide");
        scene.Get<TransformComponent>(empty).position = {0.0, -50.0, 0.0};
        scene.Add<ColliderComponent>(empty).shape = ColliderShape::Mesh;
        // Fichier absent : de même.
        const Entity missing = scene.CreateEntity("Absent");
        scene.Get<TransformComponent>(missing).position = {0.0, -60.0, 0.0};
        ColliderComponent& missingCollider = scene.Add<ColliderComponent>(missing);
        missingCollider.shape = ColliderShape::Mesh;
        missingCollider.mesh = "absent.glb";

        PhysicsWorld world;
        world.SetAssetsDirectory(directory);
        Run(world, scene, 1.5);
        const Math::Vector3d landed = scene.Get<TransformComponent>(hero).position;
        CHECK(std::abs(landed.y) < 0.05 && std::abs(landed.x - 8.0) < 0.05);
        CHECK(scene.Get<TransformComponent>(floor).position == Math::Vector3d{});
        CHECK(world.GetBodyCount() == 2);
        // La caméra s'y arrête, par-dessus comme par-dessous (envers des faces, vu d'un cockpit).
        constexpr float Radius = 0.2f;
        const Math::WorldPosition above{{}, {8.0, 3.0, 8.0}};
        const Math::WorldPosition below{{}, {8.0, 0.5, 8.0}};
        CHECK(std::abs(world.CastCamera(scene, hero, above, {0.0f, -1.0f, 0.0f}, 5.0f, Radius) - 1.6f) < 0.05f);
        CHECK(std::abs(world.CastCamera(scene, hero, below, {0.0f, 1.0f, 0.0f}, 5.0f, Radius) - 0.5f) < 0.05f);

        // Contexte partagé (celui du moteur) : Prepare crée les corps sans avancer la simulation ; un second monde
        // (changement de scène, nouveau lancement) reprend les maillages déjà lus au lieu de les relire.
        const auto context = std::make_shared<PhysicsContext>();
        context->SetAssetsDirectory(directory);
        scene.Get<TransformComponent>(hero).position = {8.0, 2.0, 8.0};
        {
            PhysicsWorld first(context);
            first.Prepare(scene);
            CHECK(first.GetBodyCount() == 2 && first.GetPlayer() == hero);
            CHECK(scene.Get<TransformComponent>(hero).position.y == 2.0); // rien n'a bougé
        }
        CHECK(context->GetMeshCount() == 2); // sol.gltf et absent.glb (illisible, gardé pour ne pas le relire)
        PhysicsWorld second(context);
        second.Prepare(scene);
        CHECK(second.GetBodyCount() == 2 && context->GetMeshCount() == 2);
        Run(second, scene, 1.5);
        CHECK(std::abs(scene.Get<TransformComponent>(hero).position.y) < 0.05);
        std::filesystem::remove_all(directory, error);
        return true;
    }
}

namespace {
    // Vaisseau et décor : il se pose sur le sol au lieu de le traverser, glisse le long, ne pique pas du nez dedans,
    // et repart vers le haut. Sans collision à lui, il passe partout.
    bool RunShipCollisionTests() {
        Scene scene;
        AddFloor(scene); // dessus à y = 0
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {0.0, 5.0, 0.0};
        ShipComponent& component = scene.Add<ShipComponent>(ship);
        component.fallsWithoutPilot = false; // vitesses imposées comme par un pilote
        const Entity hull = scene.CreateEntity("Coque", ship);
        scene.Get<TransformComponent>(hull).scale = {4.0f, 2.0f, 6.0f}; // dessous à 1 m sous l'origine
        scene.Add<ColliderComponent>(hull);
        const Entity ghost = scene.CreateEntity("Fantôme");
        scene.Get<TransformComponent>(ghost).position = {30.0, 5.0, 0.0};
        scene.Add<ShipComponent>(ghost).velocity = {0.0f, -10.0f, 0.0f};

        PhysicsWorld world;
        world.Update(scene, Frame, {}); // corps créés
        component.velocity = {0.0f, -10.0f, 0.0f};
        Run(world, scene, 1.0);
        const Math::Vector3d landed = scene.Get<TransformComponent>(ship).position;
        CHECK(std::abs(landed.y - 1.0) < 0.05 && std::abs(component.velocity.y) < 1.0e-3f);
        CHECK(scene.Get<TransformComponent>(ghost).position.y < -4.0);

        // En avançant tout en poussant vers le bas : il roule sur le sol.
        component.velocity = {0.0f, -5.0f, -10.0f};
        Run(world, scene, 0.5);
        const Math::Vector3d rolled = scene.Get<TransformComponent>(ship).position;
        CHECK(std::abs(rolled.y - 1.0) < 0.05 && std::abs(rolled.z + 5.0) < 0.1);

        // Nez vers le sol, posé : la rotation est refusée.
        component.velocity = {};
        component.angularVelocity = {-30.0f, 0.0f, 0.0f};
        Run(world, scene, 0.5);
        const Math::Vector3f nose = scene.Get<TransformComponent>(ship).rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f});
        CHECK(nose.y > -0.02f);

        // Posé, il ne vire pas non plus.
        const Math::Quaternionf parked = scene.Get<TransformComponent>(ship).rotation;
        component.angularVelocity = {0.0f, 30.0f, 0.0f};
        Run(world, scene, 0.5);
        CHECK(component.grounded && scene.Get<TransformComponent>(ship).rotation == parked);

        // Vers le haut : il décolle.
        component.angularVelocity = {};
        component.velocity = {0.0f, 5.0f, 0.0f};
        Run(world, scene, 1.0);
        CHECK(scene.Get<TransformComponent>(ship).position.y > 5.5 && !component.grounded);

        // Stabilisateur : penché de 20° sur le côté, il se remet à plat en approchant du sol et se pose bien à plat.
        scene.Get<TransformComponent>(ship).rotation = Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, 20.0f * std::numbers::pi_v<float> / 180.0f);
        component.velocity = {0.0f, -2.0f, 0.0f};
        Run(world, scene, 4.0);
        const Math::Vector3f up = scene.Get<TransformComponent>(ship).rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f});
        CHECK(up.y > 0.9999f && std::abs(scene.Get<TransformComponent>(ship).position.y - 1.0) < 0.05 && component.grounded);
        return true;
    }
}

namespace {
    // Vaisseau sans pilote : il tombe et se pose sur le sol ; décoché « Tombe sans pilote », il reste en l'air ; loin
    // d'une planète (dans l'espace), il ne tombe pas.
    bool RunShipFallTests() {
        Scene scene;
        AddFloor(scene); // dessus à y = 0
        const auto addShip = [&](const char* name, Math::Vector3d position) {
            const Entity ship = scene.CreateEntity(name);
            scene.Get<TransformComponent>(ship).position = position;
            scene.Add<ShipComponent>(ship);
            const Entity hull = scene.CreateEntity("Coque", ship);
            scene.Get<TransformComponent>(hull).scale = {4.0f, 2.0f, 6.0f}; // dessous à 1 m sous l'origine
            scene.Add<ColliderComponent>(hull);
            return ship;
        };
        const Entity falling = addShip("Chasseur", {0.0, 20.0, 0.0});
        const Entity station = addShip("Station", {30.0, 20.0, 0.0});
        scene.Get<ShipComponent>(station).fallsWithoutPilot = false;
        PhysicsWorld world;
        Run(world, scene, 0.5);
        CHECK(scene.Get<TransformComponent>(falling).position.y < 19.0 && scene.Get<ShipComponent>(falling).velocity.y < -3.0f);
        Run(world, scene, 3.0);
        CHECK(std::abs(scene.Get<TransformComponent>(falling).position.y - 1.0) < 0.05 && scene.Get<ShipComponent>(falling).grounded);
        CHECK(scene.Get<TransformComponent>(station).position.y == 20.0);

        // Garé un peu haut dans le hangar d'une station penchée (enfant de la station, sans amarrage) : il tombe sur le
        // pont, s'y pose, et ne tourne plus au manche (avant, sans collision, il tournait sur place dès qu'on
        // s'asseyait aux commandes et la station semblait s'incliner).
        Scene hangar;
        const Entity carrier = hangar.CreateEntity("Porte-vaisseaux");
        TransformComponent& carrierTransform = hangar.Get<TransformComponent>(carrier);
        carrierTransform.position = {0.0, 50.0, 0.0};
        carrierTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, std::numbers::pi_v<float> / 6.0f);
        hangar.Add<ShipComponent>(carrier).fallsWithoutPilot = false;
        const Entity deck = hangar.CreateEntity("Pont", carrier);
        TransformComponent& deckTransform = hangar.Get<TransformComponent>(deck);
        deckTransform.position = {0.0, -0.1, 0.0};
        deckTransform.scale = {60.0f, 0.2f, 60.0f};
        hangar.Add<ColliderComponent>(deck);
        const Entity parked = hangar.CreateEntity("Garé", carrier);
        hangar.Get<TransformComponent>(parked).position = {0.0, 3.0, 0.0};
        hangar.Add<ShipComponent>(parked);
        const Entity parkedHull = hangar.CreateEntity("Coque", parked);
        hangar.Get<TransformComponent>(parkedHull).scale = {4.0f, 2.0f, 6.0f};
        hangar.Add<ColliderComponent>(parkedHull);
        PhysicsWorld hangarWorld;
        Run(hangarWorld, hangar, 3.0);
        const TransformComponent& parkedTransform = hangar.Get<TransformComponent>(parked);
        CHECK(std::abs(parkedTransform.position.y - 1.0) < 0.05 && hangar.Get<ShipComponent>(parked).grounded);
        const Math::Quaternionf parkedRotation = parkedTransform.rotation;
        for (int frame = 0; frame < 60; ++frame) {
            Ships::Update(hangar, parked, Frame, ShipInput{.roll = 1.0f, .stickYaw = 1.0f, .stickPitch = 1.0f});
            hangarWorld.Update(hangar, Frame, {});
        }
        CHECK(std::abs(Math::Dot(parkedTransform.rotation, parkedRotation)) > 0.99999f);
        CHECK(carrierTransform.position.y == 50.0);

        // Une planète dans la scène : sa gravité s'arrête à deux rayons de son centre ; au-delà, l'espace.
        Scene space;
        const Entity planet = space.CreateEntity("Planète");
        const float radius = space.Add<PlanetComponent>(planet).radius;
        const Entity drifting = space.CreateEntity("Chasseur");
        space.Get<TransformComponent>(drifting).position = {0.0, 3.0 * radius, 0.0};
        space.Add<ShipComponent>(drifting);
        const Entity driftingHull = space.CreateEntity("Coque", drifting);
        space.Add<ColliderComponent>(driftingHull);
        PhysicsWorld spaceWorld;
        Run(spaceWorld, space, 1.0);
        CHECK(Math::Length(space.Get<ShipComponent>(drifting).velocity) < 1.0e-4f);
        CHECK(space.Get<TransformComponent>(drifting).position.y == 3.0 * radius);
        return true;
    }
}

namespace {
    // Sur une planète : on se tient debout sur son sol, vers son centre, on y marche ; une caisse tombe vers son
    // centre et s'y pose ; un vaisseau s'y pose. Tout ça à 60 km de l'origine (le monde se recentre sur le joueur).
    bool RunPlanetSurfaceTests() {
        Scene scene;
        const Entity planet = scene.CreateEntity("Planète");
        const PlanetComponent& planetComponent = scene.Add<PlanetComponent>(planet);
        const Planetology::Terrain terrain(planetComponent);
        const std::uint32_t octaves = terrain.GetOctaves(terrain.GetMaxLevel());
        const auto ground = [&](const Math::Vector3d& direction) {
            return terrain.GetRadius() + terrain.GetHeight(direction, octaves);
        };
        // Un endroit presque plat (moins de 5 cm de dénivelé sur 3 m), pour que rien n'y glisse.
        Math::Vector3d up{1.0, 0.0, 0.0};
        for (int i = 0; i < 200; ++i) {
            const double angle = i * 0.01;
            const Math::Vector3d candidate = Math::Normalize(Math::Vector3d{std::cos(angle), 0.3 * std::sin(3.0 * angle), std::sin(angle)});
            const Math::Vector3d side = Math::Normalize(Math::Cross(candidate, Math::Vector3d{0.0, 1.0, 0.0}));
            const Math::Vector3d along = Math::Cross(side, candidate);
            const double h = ground(candidate);
            bool flat = true;
            for (const Math::Vector3d& offset : {side * 1.5, side * -1.5, along * 1.5, along * -1.5}) {
                flat = flat && std::abs(ground(Math::Normalize(candidate * h + offset)) - h) < 0.05;
            }
            if (flat && h > 0.0) {
                up = candidate;
                break;
            }
        }
        const Math::Vector3d east = Math::Normalize(Math::Cross(up, Math::Vector3d{0.0, 1.0, 0.0}));
        const Math::Vector3d north = Math::Cross(east, up);
        const auto altitude = [&](Entity entity) {
            const Math::Vector3d position = scene.Get<TransformComponent>(entity).position;
            return Math::Length(position) - ground(Math::Normalize(position));
        };

        const Entity hero = scene.CreateEntity("Joueur");
        scene.Get<TransformComponent>(hero).position = up * (ground(up) + 1.0);
        scene.Add<CharacterComponent>(hero);
        const Entity box = scene.CreateEntity("Caisse");
        const Math::Vector3d boxDirection = Math::Normalize(up * ground(up) + north * 3.0);
        scene.Get<TransformComponent>(box).position = boxDirection * (ground(boxDirection) + 3.0);
        scene.Add<ColliderComponent>(box).simulatePhysics = true;

        PhysicsWorld world;
        world.Prepare(scene); // sol fait autour du joueur et de la caisse
        Run(world, scene, 2.0);
        // Debout sur le sol, tourné selon la verticale de l'endroit.
        CHECK(std::abs(altitude(hero)) < 0.1);
        const Math::Vector3f heroUp = scene.Get<TransformComponent>(hero).rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f});
        CHECK(Math::Dot(heroUp, Math::Vector3f(up)) > 0.999f);
        CHECK(Math::Dot(world.GetUp(scene, hero), Math::Vector3f(up)) > 0.999f);
        // La caisse est tombée vers le centre et s'est posée (son centre à une demi-hauteur du sol).
        CHECK(std::abs(altitude(box) - 0.5) < 0.15);

        // Il marche vers l'est (2 m/s pendant 2 s) en restant sur le sol.
        const Math::Vector3d start = scene.Get<TransformComponent>(hero).position;
        Run(world, scene, 2.0, CharacterInput{Math::Vector3f(east), false, false});
        const Math::Vector3d walked = scene.Get<TransformComponent>(hero).position - start;
        CHECK(Math::Dot(walked, east) > 3.5 && Math::Dot(walked, east) < 4.2);
        CHECK(std::abs(altitude(hero)) < 0.1);

        // Un vaisseau 200 m plus loin, à plat sur la planète, descend et se pose (dessous de sa coque à 1 m sous lui).
        const Math::Vector3d shipDirection = Math::Normalize(up * ground(up) + east * 200.0);
        const Entity ship = scene.CreateEntity("Vaisseau");
        TransformComponent& shipTransform = scene.Get<TransformComponent>(ship);
        shipTransform.position = shipDirection * (ground(shipDirection) + 6.0);
        shipTransform.rotation = Math::Quaternionf::FromTo({0.0f, 1.0f, 0.0f}, Math::Vector3f(shipDirection));
        ShipComponent& shipComponent = scene.Add<ShipComponent>(ship);
        const Entity hull = scene.CreateEntity("Coque", ship);
        scene.Get<TransformComponent>(hull).scale = {4.0f, 2.0f, 6.0f};
        scene.Add<ColliderComponent>(hull);
        world.Update(scene, Frame, {});
        shipComponent.velocity = {0.0f, -5.0f, 0.0f};
        Run(world, scene, 2.0);
        CHECK(shipComponent.grounded);
        const double shipAltitude = altitude(ship);
        CHECK(shipAltitude > 0.9 && shipAltitude < 1.5);

        // Très vite au ras du sol (2 km/s à 100 m) : le sol n'est préparé que près de lui et sur son chemin, pas sur
        // un disque de 2 km (5 000 tuiles ; à 15 km/s, des centaines de milliers : l'éditeur se figeait).
        {
            Scene fast;
            const Entity fastPlanet = fast.CreateEntity("Planète");
            fast.Add<PlanetComponent>(fastPlanet);
            const Entity racer = fast.CreateEntity("Bolide");
            TransformComponent& racerTransform = fast.Get<TransformComponent>(racer);
            racerTransform.position = up * (ground(up) + 100.0);
            racerTransform.rotation = Math::Quaternionf::FromTo({0.0f, 1.0f, 0.0f}, Math::Vector3f(up));
            fast.Add<ShipComponent>(racer).velocity = {0.0f, 0.0f, -2000.0f};
            const Entity racerHull = fast.CreateEntity("Coque", racer);
            fast.Get<TransformComponent>(racerHull).scale = {4.0f, 2.0f, 6.0f};
            fast.Add<ColliderComponent>(racerHull);
            PhysicsWorld fastWorld;
            fastWorld.Prepare(fast); // toutes les tuiles voulues, faites tout de suite
            CHECK(fastWorld.GetGroundTileCount() > 10 && fastWorld.GetGroundTileCount() < 2000);
        }

        // Sol plat de la scène à 1,98 rayon d'une planète : la gravité du monde l'emporte encore presque entière (le
        // joueur reste debout dessus) ; elle se fond dans celle de la planète en s'en approchant.
        {
            Scene flat;
            AddFloor(flat);
            const Entity far = flat.CreateEntity("Planète");
            const double radius = flat.Add<PlanetComponent>(far).radius;
            flat.Get<TransformComponent>(far).position = {radius * 1.98, 0.0, 0.0};
            const Entity walker = flat.CreateEntity("Joueur");
            flat.Get<TransformComponent>(walker).position = {0.0, 1.0, 0.0};
            flat.Add<CharacterComponent>(walker);
            PhysicsWorld flatWorld;
            Run(flatWorld, flat, 1.0);
            CHECK(Math::Dot(flatWorld.GetUp(flat, walker), Math::Vector3f{0.0f, 1.0f, 0.0f}) > 0.999f);
            CHECK(std::abs(flat.Get<TransformComponent>(walker).position.y) < 0.1);
            const Entity marker = flat.CreateEntity("Repère");
            flat.Get<TransformComponent>(marker).position = {radius * 0.25, 1.0, 0.0}; // à 1,73 rayon : à moitié
            const Math::Vector3f halfway = flatWorld.GetUp(flat, marker);
            CHECK(halfway.x < -0.3f && halfway.y > 0.3f);
        }
        return true;
    }

    // Planète en orbite à 340 000 km du coin de son secteur : le sol fait au chargement est précis au millimètre (le
    // monde physique partait du coin du secteur ; les floats y perdaient des mètres, et le personnage s'enfonçait
    // puis tombait dans la planète).
    bool RunFarPlanetTests() {
        Scene scene;
        const Math::Vector3d center{3.2e8, 1.0e7, 1.1e8};
        const Entity planet = scene.CreateEntity("Planète");
        scene.Get<TransformComponent>(planet).position = center;
        PlanetComponent& planetComponent = scene.Add<PlanetComponent>(planet);
        // Sinon le personnage naît sur une falaise de plateau (40°), où sa capsule repose 20 cm au-dessus du point visé.
        planetComponent.landscapes = 0.0f;
        const Planetology::Terrain terrain(planetComponent);
        const std::uint32_t octaves = terrain.GetOctaves(terrain.GetMaxLevel());
        const auto ground = [&](const Math::Vector3d& direction) {
            return terrain.GetRadius() + terrain.GetHeight(direction, octaves);
        };
        const Math::Vector3d up = Math::Normalize(Math::Vector3d{1.0, 0.3, 0.2});
        const Entity hero = scene.CreateEntity("Joueur");
        scene.Get<TransformComponent>(hero).position = center + up * (ground(up) + 0.1);
        scene.Add<CharacterComponent>(hero);
        const auto altitude = [&] {
            const Math::Vector3d position = Math::Delta(scene.GetWorldPosition(planet), scene.GetWorldPosition(hero));
            return Math::Length(position) - ground(Math::Normalize(position));
        };

        PhysicsWorld world;
        world.Prepare(scene);
        Run(world, scene, 1.0);
        CHECK(std::abs(altitude()) < 0.15);
        const Math::Vector3d east = Math::Normalize(Math::Cross(up, Math::Vector3d{0.0, 1.0, 0.0}));
        Run(world, scene, 5.0, CharacterInput{Math::Vector3f(east), false, false});
        CHECK(std::abs(altitude()) < 0.15);
        return true;
    }

    // Vaisseau posé sur une planète, rampe dont le bout entre d'un mètre dans le sol : le personnage qui la descend
    // passe dehors au ras du sol et marche dessus (il suivait la rampe sous le sol, qui n'existe pas dans le monde du
    // vaisseau, puis tombait dans la planète) ; il remonte à bord par la même rampe.
    bool RunPlanetRampTests() {
        Scene scene;
        const Entity planet = scene.CreateEntity("Planète");
        PlanetComponent& planetComponent = scene.Add<PlanetComponent>(planet);
        planetComponent.landscapes = 0.0f; // de même : le vaisseau serait posé sur la falaise
        const Planetology::Terrain terrain(planetComponent);
        const std::uint32_t octaves = terrain.GetOctaves(terrain.GetMaxLevel());
        const auto ground = [&](const Math::Vector3d& direction) {
            return terrain.GetRadius() + terrain.GetHeight(direction, octaves);
        };
        const Math::Vector3d up = Math::Normalize(Math::Vector3d{1.0, 0.3, 0.2});
        const Math::Quaternionf rotation = Math::Quaternionf::FromTo({0.0f, 1.0f, 0.0f}, Math::Vector3f(up));
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = up * ground(up);
        scene.Get<TransformComponent>(ship).rotation = rotation;
        // Tenu en place : posé par la physique, il reposerait sur le bout de sa rampe, qui n'entrerait plus dans le sol.
        scene.Add<ShipComponent>(ship).fallsWithoutPilot = false;
        const Entity deck = scene.CreateEntity("Pont", ship);
        scene.Get<TransformComponent>(deck).position = {0.0, 2.2, 0.0};
        scene.Get<TransformComponent>(deck).scale = {4.0f, 0.2f, 4.0f}; // dessus à 2,3 m
        scene.Add<ColliderComponent>(deck);
        // Du bord du pont (x = 2), 20° vers le bas jusqu'à 1 m sous le sol.
        const double slope = 20.0 * std::numbers::pi / 180.0;
        const double length = 3.3 / std::sin(slope);
        const Entity ramp = scene.CreateEntity("Rampe", ship);
        TransformComponent& rampTransform = scene.Get<TransformComponent>(ramp);
        rampTransform.position = {2.0 + 0.5 * length * std::cos(slope), 2.3 - 0.5 * length * std::sin(slope) - 0.1, 0.0};
        rampTransform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, -static_cast<float>(slope));
        rampTransform.scale = {static_cast<float>(length), 0.2f, 3.0f};
        scene.Add<ColliderComponent>(ramp);
        const Entity hero = scene.CreateEntity("Joueur", ship);
        scene.Get<TransformComponent>(hero).position = {0.0, 2.4, 0.0};
        scene.Add<CharacterComponent>(hero);
        const auto altitude = [&] {
            const Math::Vector3d position = Math::Delta(scene.GetWorldPosition(planet), scene.GetWorldPosition(hero));
            return Math::Length(position) - ground(Math::Normalize(position));
        };

        PhysicsWorld world;
        world.Prepare(scene);
        const Math::Vector3f outward = rotation.Rotate(Math::Vector3f{1.0f, 0.0f, 0.0f});
        Run(world, scene, 0.5);
        Run(world, scene, 8.0, CharacterInput{outward, false, false});
        CHECK(scene.GetParent(hero) == NullEntity);
        CHECK(std::abs(altitude()) < 0.2);
        Run(world, scene, 8.5, CharacterInput{outward * -1.0f, false, false});
        CHECK(scene.GetParent(hero) == ship);
        // De retour sur le pont : mesuré dans le vaisseau (le sol bosselé sous lui ne compte pas).
        const Math::Vector3d aboard = scene.Get<TransformComponent>(hero).position;
        CHECK(std::abs(aboard.x) < 2.0 && std::abs(aboard.y - 2.3) < 0.05);
        return true;
    }

    // Même chose que RunSeatMoundTests sur le vrai sol d'une planète, une surface sans épaisseur : sorti 1,5 m
    // dessous, le personnage tombait jusqu'au centre.
    bool RunPlanetSeatTests() {
        Scene scene;
        const Entity planet = scene.CreateEntity("Planète");
        const Planetology::Terrain terrain(scene.Add<PlanetComponent>(planet));
        const std::uint32_t octaves = terrain.GetOctaves(terrain.GetMaxLevel());
        const auto ground = [&](const Math::Vector3d& direction) {
            return terrain.GetRadius() + terrain.GetHeight(direction, octaves);
        };
        // Un endroit en pente douce : sur une paroi, le personnage glisserait.
        Math::Vector3d up{1.0, 0.0, 0.0};
        for (int i = 0; i < 1000; ++i) {
            up = Math::Normalize(Math::Vector3d{std::cos(i * 0.01), 0.3, std::sin(i * 0.01)});
            const Math::Vector3d side = Math::Normalize(Math::Cross(up, Math::Vector3d{0.0, 1.0, 0.0}));
            const Math::Vector3d along = Math::Cross(side, up);
            const double height = ground(up);
            if (std::ranges::all_of(std::array{side * 6.0, side * -6.0, along * 6.0, along * -6.0}, [&](const Math::Vector3d& offset) {
                    return std::abs(ground(Math::Normalize(up * height + offset)) - height) < 1.0;
                })) {
                break;
            }
        }
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = up * ground(up);
        scene.Get<TransformComponent>(ship).rotation = Math::Quaternionf::FromTo({0.0f, 1.0f, 0.0f}, Math::Vector3f(up));
        scene.Add<ShipComponent>(ship).fallsWithoutPilot = false;
        const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
        scene.Get<TransformComponent>(seat).position = {0.0, 1.5, 0.0};
        scene.Add<SeatComponent>(seat).exit = {-1.0f, -3.0f, -4.5f};
        const Entity hero = scene.CreateEntity("Joueur", ship);
        scene.Add<CharacterComponent>(hero);

        PhysicsWorld world;
        world.Prepare(scene);
        CHECK(Seats::Sit(scene, hero, seat));
        Run(world, scene, 0.5);
        Seats::StandUp(scene, hero);
        Run(world, scene, 1.0);
        CHECK(scene.GetParent(hero) == NullEntity);
        const Math::Vector3d position = Math::Delta(scene.GetWorldPosition(planet), scene.GetWorldPosition(hero));
        CHECK(std::abs(Math::Length(position) - ground(Math::Normalize(position))) < 0.2);
        return true;
    }
}

namespace {
    // Le pilote sort, le nez planté dans une longue pente, vers le bas : le vaisseau bascule sur ses roues, le nez presque en
    // place, et ne bouge plus (il restait sur le nez et dévalait la pente, sans frottement).
    bool RunShipNoseTests() {
        constexpr float Degree = std::numbers::pi_v<float> / 180.0f;
        for (const float slope : {0.0f, 20.0f, 35.0f}) {
            for (const float nose : {50.0f, 85.0f}) {
                Scene scene;
                const Entity slab = scene.CreateEntity("Pente");
                const Math::Quaternionf tilt = Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, -slope * Degree); // descend vers -z
                scene.Get<TransformComponent>(slab).rotation = tilt;
                scene.Get<TransformComponent>(slab).scale = {400.0f, 2.0f, 400.0f};
                scene.Add<ColliderComponent>(slab);
                const Math::Vector3f normal = tilt.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f});
                const Entity ship = scene.CreateEntity("Chasseur");
                scene.Add<ShipComponent>(ship);
                const Entity hull = scene.CreateEntity("Coque", ship);
                scene.Get<TransformComponent>(hull).scale = {8.0f, 2.0f, 14.0f};
                scene.Add<ColliderComponent>(hull);
                const Entity seat = scene.CreateEntity("Poste de pilotage", ship);
                scene.Get<TransformComponent>(seat).position = {0.0, 0.0, -4.0};
                scene.Add<SeatComponent>(seat).pilot = true;
                scene.Get<SeatComponent>(seat).exit = {-1.0f, -1.66f, -4.5f}; // devant le nez, comme le Manta
                const Entity hero = scene.CreateEntity("Joueur");
                scene.Add<CharacterComponent>(hero);
                TransformComponent& transform = scene.Get<TransformComponent>(ship);
                transform.rotation = Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, -nose * Degree);
                // Le bas du nez à 10 cm de la pente (dessus à 1 m de l'origine).
                const Math::Vector3f tip = transform.rotation.Rotate(Math::Vector3f{0.0f, -1.0f, -7.0f});
                transform.position = Math::Vector3d(normal) * (1.1 - Math::Dot(tip, normal));
                PhysicsWorld world;
                CHECK(Seats::Sit(scene, hero, seat));
                Run(world, scene, 0.2);
                const Math::Vector3d touched = transform.position;
                Seats::StandUp(scene, hero);
                Run(world, scene, 6.0);
                // Le personnage n'est ni poussé sous le sol, ni emporté par le vaisseau qui bascule.
                CHECK(scene.GetParent(hero) == NullEntity);
                const double feet = Math::Dot(Math::Delta({}, scene.GetWorldPosition(hero)), Math::Vector3d(normal)) - 1.0;
                CHECK(feet > -0.05 && feet < 0.15);
                // Ni coincé sous son ventre : il s'en va en marchant.
                Run(world, scene, 5.0, CharacterInput{{-1.0f, 0.0f, 0.0f}, false, false});
                CHECK(scene.Get<TransformComponent>(hero).position.x < -5.0);
                const Math::Vector3d rested = transform.position;
                const Math::Quaternionf rotation = transform.rotation;
                Run(world, scene, 2.0);
                CHECK(transform.position == rested && transform.rotation == rotation);
                CHECK(scene.Get<ShipComponent>(ship).grounded);
                CHECK(Math::Length(rested - touched) < 10.0);
                CHECK(Math::Dot(rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f}), normal) > 0.999f);
                CHECK(std::abs(Math::Dot(rested, Math::Vector3d(normal)) - 2.0) < 0.05); // le ventre sur la pente
            }
        }
        return true;
    }

    // Posé à cheval sur deux pentes (6° d'un côté, 3° de l'autre), sur trois roues : il se met dans la pente
    // moyenne et ne bouge plus (il basculait de 1° à chaque image d'une pente à l'autre).
    bool RunShipRestingTests() {
        Scene scene;
        constexpr float Degree = std::numbers::pi_v<float> / 180.0f;
        const auto slope = [&](double x, float degrees) {
            const Entity slab = scene.CreateEntity("Pente");
            TransformComponent& transform = scene.Get<TransformComponent>(slab);
            transform.position = {x, -0.1, 0.0};
            transform.scale = {10.0f, 0.2f, 20.0f};
            transform.rotation = Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, degrees * Degree);
            scene.Add<ColliderComponent>(slab);
        };
        slope(5.0, 6.0f);
        slope(-5.0, -3.0f);
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = {0.3, 3.0, 0.0};
        ShipComponent& component = scene.Add<ShipComponent>(ship);
        const auto part = [&](Math::Vector3d position, Math::Vector3f scale) {
            const Entity entity = scene.CreateEntity("Pièce", ship);
            scene.Get<TransformComponent>(entity).position = position;
            scene.Get<TransformComponent>(entity).scale = scale;
            scene.Add<ColliderComponent>(entity);
        };
        part({0.0, 0.5, 0.0}, {6.0f, 1.0f, 10.0f}); // fuselage
        part({0.0, -0.2, -4.0}, {0.4f, 0.4f, 0.4f}); // roues
        part({-2.5, -0.2, 3.0}, {0.4f, 0.4f, 0.4f});
        part({2.5, -0.2, 3.0}, {0.4f, 0.4f, 0.4f});

        PhysicsWorld world;
        world.Update(scene, Frame, {});
        component.velocity = {0.0f, -2.0f, 0.0f};
        Run(world, scene, 3.0);
        component.velocity = {};
        const TransformComponent& transform = scene.Get<TransformComponent>(ship);
        const Math::Quaternionf rested = transform.rotation;
        const Math::Vector3d position = transform.position;
        for (int frame = 0; frame < 120; ++frame) {
            world.Update(scene, Frame, {});
            CHECK(transform.rotation == rested && transform.position == position && component.grounded);
        }
        const Math::Vector3f up = rested.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f});
        CHECK(std::abs(up.x) < std::sin(6.0f * Degree)); // entre les deux pentes
        return true;
    }
}

namespace {
    // Arbres d'une planète (VegetationComponent) : semés par le CPU près de ce qui peut les toucher, leur tronc arrête
    // un tir (et tout le reste) ; sans dossier des assets, pas d'arbre.
    bool RunPlanetTreeTests() {
        const std::filesystem::path assets = std::filesystem::temp_directory_path() / "FluxTreeTests";
        std::filesystem::create_directories(assets / "Vegetation");
        std::ofstream(assets / "Vegetation" / "Foret.biome.json")
            << R"({"cover": 1, "density": 0.03, "species": [{"species": "Vegetation/Arbre.espece.json", "share": 1}]})";
        std::ofstream(assets / "Vegetation" / "Arbre.espece.json")
            << R"({"variants": [{"model": "a.glb"}], "minScale": 1, "maxScale": 1, "maxSlope": 90, "widthVariation": 0.3, "lean": 10, "trunkRadius": 0.5, "trunkHeight": 12})";

        Scene scene;
        const Entity planet = scene.CreateEntity("Planète");
        const PlanetComponent& planetComponent = scene.Add<PlanetComponent>(planet);
        VegetationComponent& vegetation = scene.Add<VegetationComponent>(planet);
        vegetation = VegetationComponent{};
        vegetation.biome1 = "Vegetation/Foret.biome.json";
        vegetation.biome2 = vegetation.biome3 = vegetation.biome4 = vegetation.biome5 = vegetation.biome6 = "";
        const Planetology::Terrain terrain(planetComponent);
        Planetology::VegetationLibrary library;
        const Planetology::VegetationSet& set = library.Get(assets, vegetation);
        CHECK(set.biomes.size() == 1 && set.species.size() == 1 && set.species[0].trunkRadius == 0.5f);

        // Un arbre penché à plus de 8 m de tout autre, sur une plaine qui en a.
        const std::uint32_t level = Planetology::GetPlainLevel(terrain);
        std::vector<Planetology::SownTree> trees;
        std::optional<Planetology::SownTree> lonely;
        for (int i = 0; i < 64 && !lonely; ++i) {
            const double a = i * 2.399963;
            const double y = 0.9 - 1.8 * (i + 0.5) / 64.0;
            const double r = std::sqrt(1.0 - y * y);
            const Planetology::TileKey plain = Planetology::FindTile(Math::Vector3d{r * std::cos(a), y, r * std::sin(a)}, level);
            Planetology::SowPlain(terrain, Planetology::GetSowSettings(terrain, planetComponent), set, plain, trees);
            for (const Planetology::SownTree& tree : trees) {
                const bool alone = std::ranges::none_of(trees, [&](const Planetology::SownTree& other) {
                    return &other != &tree && Math::Length(other.position - tree.position) < 8.0;
                });
                if (alone && Planetology::GetTreeShape(set.species[0], tree.angle).trunk.y < 0.995f) {
                    lonely = tree;
                    break;
                }
            }
        }
        CHECK(lonely.has_value());
        const Math::Vector3d up = Math::Normalize(lonely->position);
        const Math::Vector3d side = Math::Normalize(Math::Cross(up, Math::Vector3d{0.0, 1.0, 0.0}));

        // Le tronc penché, en haut duquel on tire (il y est à plus d'un mètre de la verticale du pied) : la plus courte
        // rotation qui amène +y sur le haut de la planète (Align, shaders/Vegetation.slang).
        const Planetology::TreeShape shape = Planetology::GetTreeShape(set.species[0], lonely->angle);
        const Math::Vector3d leaned{shape.trunk.x, shape.trunk.y, shape.trunk.z};
        const Math::Vector3d turn = Math::Cross(Math::Vector3d{0.0, 1.0, 0.0}, up);
        const Math::Vector3d turned = Math::Cross(turn, leaned);
        const Math::Vector3d trunk = leaned + turned + Math::Cross(turn, turned) * (1.0 / (1.0 + up.y));

        // Un vaisseau (sans coque) 30 m au-dessus : le sol et les arbres autour de lui.
        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = lonely->position + up * 30.0;
        scene.Add<ShipComponent>(ship);
        const auto shoot = [&](PhysicsWorld& world) {
            Math::WorldPosition from{};
            from += lonely->position + trunk * 10.0 + side * 6.0;
            return world.CastRay(scene, from, Math::Vector3f(side * -12.0));
        };
        {
            PhysicsWorld world;
            world.SetAssetsDirectory(assets);
            world.Prepare(scene);
            CHECK(world.GetGroundTreeCount() > 0);
            const auto hit = shoot(world);
            CHECK(hit && hit->entity == planet);
            // Le tronc (0,5 m de rayon, x sa largeur) à 6 m.
            CHECK(std::abs(hit->fraction * 12.0f - (6.0f - 0.5f * shape.width)) < 0.05f);
        }
        {
            PhysicsWorld world;
            world.Prepare(scene);
            CHECK(world.GetGroundTreeCount() == 0 && !shoot(world));
        }
        std::filesystem::remove_all(assets);
        return true;
    }
}

namespace {
    // Tronc couché (TreeSpecies::lying, bois mort) : la capsule (10 m de long, 0,5 m de rayon) est à plat sur le sol,
    // le long de l'axe x du modèle.
    bool RunPlanetLogTests() {
        const std::filesystem::path assets = std::filesystem::temp_directory_path() / "FluxLogTests";
        std::filesystem::create_directories(assets / "Vegetation");
        std::ofstream(assets / "Vegetation" / "Foret.biome.json")
            << R"({"cover": 1, "density": 0.03, "species": [{"species": "Vegetation/Tronc.espece.json", "share": 1}]})";
        std::ofstream(assets / "Vegetation" / "Tronc.espece.json")
            << R"({"variants": [{"model": "a.glb"}], "minScale": 1, "maxScale": 1, "maxSlope": 3, "trunkRadius": 0.5,
                  "trunkHeight": 10, "lying": true})";

        Scene scene;
        const Entity planet = scene.CreateEntity("Planète");
        const PlanetComponent& planetComponent = scene.Add<PlanetComponent>(planet);
        VegetationComponent& vegetation = scene.Add<VegetationComponent>(planet);
        vegetation = VegetationComponent{};
        vegetation.biome1 = "Vegetation/Foret.biome.json";
        vegetation.biome2 = vegetation.biome3 = vegetation.biome4 = vegetation.biome5 = vegetation.biome6 = "";
        const Planetology::Terrain terrain(planetComponent);
        Planetology::VegetationLibrary library;
        const Planetology::VegetationSet& set = library.Get(assets, vegetation);
        CHECK(set.species.size() == 1 && set.species[0].lying);

        const std::uint32_t level = Planetology::GetPlainLevel(terrain);
        std::vector<Planetology::SownTree> trees;
        std::optional<Planetology::SownTree> lonely;
        for (int i = 0; i < 64 && !lonely; ++i) {
            const double a = i * 2.399963;
            const double y = 0.9 - 1.8 * (i + 0.5) / 64.0;
            const double r = std::sqrt(1.0 - y * y);
            const Planetology::TileKey plain = Planetology::FindTile(Math::Vector3d{r * std::cos(a), y, r * std::sin(a)}, level);
            Planetology::SowPlain(terrain, Planetology::GetSowSettings(terrain, planetComponent), set, plain, trees);
            for (const Planetology::SownTree& tree : trees) {
                const bool alone = std::ranges::none_of(trees, [&](const Planetology::SownTree& other) {
                    return &other != &tree && Math::Length(other.position - tree.position) < 14.0;
                });
                if (alone) {
                    lonely = tree;
                    break;
                }
            }
        }
        CHECK(lonely.has_value());
        const Math::Vector3d up = Math::Normalize(lonely->position);
        const Math::Vector3d east = Math::Normalize(Math::Cross(up, Math::Vector3d{0.0, 1.0, 0.0}));
        const Math::Vector3d north = Math::Cross(east, up);

        const Entity ship = scene.CreateEntity("Vaisseau");
        scene.Get<TransformComponent>(ship).position = lonely->position + up * 30.0;
        scene.Add<ShipComponent>(ship);
        PhysicsWorld world;
        world.SetAssetsDirectory(assets);
        world.Prepare(scene);
        CHECK(world.GetGroundTreeCount() > 0);
        // Tirs vers le bas, de 3 m au-dessus, sur un cercle de 3 m autour de son milieu : seuls ceux au-dessus du tronc
        // (deux arcs de 19° environ, le long de son axe) l'atteignent, à 2 m ; les autres vont au sol, vers 3 m.
        int onLog = 0;
        float nearest = 100.0f, farthest = 0.0f;
        for (int k = 0; k < 64; ++k) {
            const double a = 2.0 * std::numbers::pi * k / 64.0;
            Math::WorldPosition from{};
            from += lonely->position + up * 3.0 + (east * std::cos(a) + north * std::sin(a)) * 3.0;
            const auto hit = world.CastRay(scene, from, Math::Vector3f(up * -6.0));
            CHECK(hit && hit->entity == planet);
            const float distance = hit->fraction * 6.0f;
            nearest = std::min(nearest, distance);
            farthest = std::max(farthest, distance);
            onLog += distance < 2.5f ? 1 : 0;
        }
        CHECK(std::abs(nearest - 2.0f) < 0.15f && farthest > 2.7f);
        CHECK(onLog >= 4 && onLog <= 10);
        std::filesystem::remove_all(assets);
        return true;
    }

    // Poussée montrée par les flammes : franche en accélérant, même doucement (la Bulwark prend 7 m/s²), à mi-régime une
    // fois la vitesse tenue, coupée en ralentissant.
    bool RunEngineThrottleTests() {
        for (const float acceleration : {7.0f, 30.0f, 200.0f}) {
            Scene scene;
            const Entity entity = scene.CreateEntity("Vaisseau");
            ShipComponent& ship = scene.Add<ShipComponent>(entity);
            ship.acceleration = acceleration;
            ship.maxSpeed = 100.0f;
            const auto fly = [&](double seconds, const ShipInput& input) {
                for (int frame = 0; frame < static_cast<int>(std::lround(seconds * 60.0)); ++frame) {
                    Ships::Update(scene, entity, 1.0 / 60.0, input);
                }
            };
            CHECK(Ships::GetSurge(ship) == 0.0f);
            fly(0.45, {.thrust = 1.0f});
            CHECK(ship.throttle > 0.7f && Ships::GetSurge(ship) > 0.9f);
            fly(20.0, {.thrust = 1.0f}); // Z toujours tenu, vitesse max atteinte
            CHECK(std::abs(ship.throttle - 0.5f) < 0.01f && Ships::GetSurge(ship) < 0.05f);
            fly(0.5, {.boost = true});
            CHECK(ship.throttle > 0.99f && Ships::GetSurge(ship) > 0.99f);
            fly(0.5, {.brake = true});
            CHECK(ship.throttle == 0.0f && Ships::GetSurge(ship) == 0.0f);
        }
        return true;
    }
}

bool RunPhysicsTests() {
    return RunFallTests() && RunDegenerateTests() && RunCharacterTests() && RunSlopeTests() && RunTwoCharactersTests() && RunShipTests()
        && RunBoardingTests() && RunCameraTests() && RunSeatTests() && RunSeatSitTests() && RunSeatBoardingTests() && RunSeatMoundTests()
        && RunMeshTests() && RunShipCollisionTests() && RunShipFallTests() && RunShipNoseTests() && RunShipRestingTests() && RunPlanetSurfaceTests()
        && RunPlanetRampTests() && RunPlanetSeatTests() && RunFarPlanetTests() && RunPlanetTreeTests() && RunPlanetLogTests() && RunWorldTests()
        && RunCarriedOutsideGravityTests() && RunCarrierReturnTests() && RunMovablePlatformTests() && RunEngineThrottleTests();
}
