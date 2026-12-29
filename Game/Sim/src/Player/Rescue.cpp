#include "Player/Rescue.hpp"

#include "Navigation/Docking.hpp"
#include "GameSim.hpp"
#include "Player/Wallet.hpp"
#include "Navigation/Warp.hpp"
#include "Combat/Shield.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Core/Simulation.hpp>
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
            if (auto* shield = scene.TryGet<ShieldComponent>(ship)) {
                shield->charge = 1.0f;
            }
            Log::Info("« {} » remorqué{}", scene.Get<NameComponent>(ship).name, docked ? " à quai" : " (aucun quai : réparé sur place)");
        }
    }
}
