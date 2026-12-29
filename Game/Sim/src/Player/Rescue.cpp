#include "Player/Rescue.hpp"

#include "Navigation/Docking.hpp"
#include "GameSim.hpp"
#include "Player/SpawnPoint.hpp"
#include "Player/Wallet.hpp"
#include "Navigation/Warp.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Core/Simulation.hpp>
#include <Flux/Physics/PhysicsWorld.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Ships.hpp>

namespace Game::Rescue {
    namespace {
        using namespace Flux;

        // Le quai réservé par le vaisseau s'il existe encore, sinon le quai libre le plus proche, d'une autre station.
        Entity FindDock(const Scene& scene, Entity ship) {
            if (const auto* pilot = scene.TryGet<AutopilotComponent>(ship); pilot && pilot->dock != NullEntity && scene.IsValid(pilot->dock)) {
                return pilot->dock;
            }
            const Math::WorldPosition position = scene.GetWorldPosition(ship);
            Entity best = NullEntity;
            double bestDistance = 0.0;
            for (const auto [entity, dock] : scene.GetRegistry().view<const DockComponent>().each()) {
                const Entity station = scene.GetShip(entity);
                if (station == NullEntity || station == ship || (dock.ship != NullEntity && dock.ship != ship && scene.IsValid(dock.ship))) {
                    continue;
                }
                const double distance = Math::Length(Math::Delta(position, scene.GetWorldPosition(entity)));
                if (best == NullEntity || distance < bestDistance) {
                    best = entity;
                    bestDistance = distance;
                }
            }
            return best;
        }
    }

    void Tow(Simulation& simulation, std::span<const Entity> wrecked) {
        Scene& scene = simulation.GetScene();
        for (const Entity ship : wrecked) {
            if (!scene.IsValid(ship)) {
                continue;
            }
            if (scene.TryGet<CharacterComponent>(ship)) {
                Evacuate(simulation, ship);
                continue;
            }
            // Les joueurs à bord perdent la mission suivie (son groupe repart) et paient le remorquage.
            for (const Entity player : simulation.GetPlayers()) {
                if (scene.GetShip(player) != ship && Ships::GetPilotedShip(scene, player) != ship) {
                    continue;
                }
                Missions::Abandon(simulation, player, GetPlayerState(scene, player).missions.tracked);
                const std::int32_t before = Wallet::GetCredits(scene, player);
                const std::int32_t paid = before - Wallet::Add(scene, player, -TowFee);
                MissionState& missions = GetPlayerState(scene, player).missions;
                missions.message = paid > 0 ? "Vaisseau détruit : remorqué à la station (−" + Wallet::Format(paid) + ")"
                                            : std::string("Vaisseau détruit : remorqué à la station");
                missions.messageSeconds = Missions::MessageSeconds;
            }
            Warp::Stop(scene, ship);
            const Entity dock = FindDock(scene, ship);
            const bool docked = dock != NullEntity && Docking::Dock(scene, ship, dock);
            if (!docked) {
                if (auto* flight = scene.TryGet<ShipComponent>(ship)) {
                    flight->velocity = {};
                    flight->angularVelocity = {};
                }
            }
            if (auto* health = scene.TryGet<HealthComponent>(ship)) {
                health->health = GetMaxHealth(*health);
            }
            Log::Info("« {} » remorqué{}", scene.Get<NameComponent>(ship).name, docked ? " à quai" : " (aucun quai : réparé sur place)");
        }
    }

    void Evacuate(Simulation& simulation, Entity player) {
        Scene& scene = simulation.GetScene();
        if (!scene.IsValid(player)) {
            return;
        }
        Missions::Abandon(simulation, player, GetPlayerState(scene, player).missions.tracked);
        const std::int32_t before = Wallet::GetCredits(scene, player);
        const std::int32_t paid = before - Wallet::Add(scene, player, -MedicalFee);
        MissionState& missions = GetPlayerState(scene, player).missions;
        missions.message = paid > 0 ? "Blessé : évacué vers la station (−" + Wallet::Format(paid) + ")"
                                    : std::string("Blessé : évacué vers la station");
        missions.messageSeconds = Missions::MessageSeconds;
        if (auto* health = scene.TryGet<HealthComponent>(player)) {
            health->health = GetMaxHealth(*health);
        }
        Entity spawn = NullEntity;
        for (const auto [entity, point] : scene.GetRegistry().view<const SpawnPointComponent>().each()) {
            spawn = entity;
            break;
        }
        const auto* character = scene.TryGet<CharacterComponent>(player);
        if (spawn == NullEntity || !character || character->seat != NullEntity) {
            Log::Info("« {} » soigné sur place", scene.Get<NameComponent>(player).name);
            return;
        }
        // Comme à l'arrivée (SpawnPoints::Spawn) : sous le parent du point, à sa place, puis directement sous le
        // vaisseau qui le porte. Son corps physique est refait là, même s'il était déjà à bord de cette station.
        const Entity parent = scene.GetParent(spawn);
        scene.SetParent(player, parent);
        const TransformComponent spot = scene.Get<TransformComponent>(spawn);
        TransformComponent& transform = scene.Get<TransformComponent>(player);
        transform.position = spot.position;
        transform.rotation = spot.rotation;
        if (const auto* sector = scene.TryGet<SectorComponent>(spawn)) {
            scene.GetRegistry().emplace_or_replace<SectorComponent>(player, *sector);
        } else {
            scene.GetRegistry().remove<SectorComponent>(player);
        }
        if (const Entity ship = scene.GetShip(spawn); ship != parent) {
            scene.SetParentKeepingWorld(player, ship);
        }
        if (PhysicsWorld* physics = simulation.GetPhysics()) {
            physics->ResetCharacter(player);
        }
        Log::Info("« {} » évacué vers le point d'apparition", scene.Get<NameComponent>(player).name);
    }
}
