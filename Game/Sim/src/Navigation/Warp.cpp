#include "Navigation/Warp.hpp"

#include "Navigation/Docking.hpp"

#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Planet.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Steering.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace Game {
    void RegisterWarpDrive(Flux::ComponentRegistry& registry) {
        using namespace Flux;
        registry.Register<WarpDriveComponent>("warpDrive", "Moteur de warp")
            .Field("speed", "Vitesse max (km/s)", &WarpDriveComponent::speed, {.speed = 1000.0, .min = 0.0, .max = 1.0e9, .decimals = 0});
        // Avant le 2026-11-01, la vitesse de warp était dans le vaisseau (0 : pas de warp, une station).
        registry.AddMovedField<WarpDriveComponent>("ship", "warpSpeed", "warpDrive", [](double speed) { return speed > 0.0; },
                                                   [](WarpDriveComponent& drive, double speed) { drive.speed = static_cast<float>(speed); });
    }

    void SyncShipControl(Flux::Scene& scene, Flux::Entity entity) {
        using namespace Flux;
        auto* ship = scene.TryGet<ShipComponent>(entity);
        if (!ship) {
            return;
        }
        const auto* pilot = scene.TryGet<AutopilotComponent>(entity);
        const auto* drive = scene.TryGet<WarpDriveComponent>(entity);
        ship->autopilot = (drive && drive->stage != WarpStage::Off) || (pilot && pilot->stage != AutopilotStage::Off);
        ship->passThrough = drive && drive->stage == WarpStage::Cruising;
    }
}

namespace Game::Warp {
    using namespace Flux;

    namespace {
        constexpr float ChargeAngle = 3.0f;         // ° : plus de travers, il attend d'être tourné
        constexpr float StartAcceleration = 1000.0f; // m/s² au départ...
        constexpr float GrowthTime = 1.0f;          // ...puis sa vitesse est multipliée par e chaque seconde
        constexpr float CoolTime = 1.5f;            // s : à la sortie, les flammes reprennent leur couleur
        constexpr double BrakeTime = 1.0;           // s : il ne va pas plus vite que la distance restante en BrakeTime
        constexpr double MinSpeed = 2000.0;         // m/s en fin de course, pour finir d'arriver
        constexpr double PlanetMargin = 2000.0;     // m au-dessus de l'atmosphère : on n'entre pas en warp plus près
        constexpr double PlanetClearance = 20000.0; // m au-dessus de l'atmosphère d'une planète qu'il contourne
        constexpr double PlanetExit = 10000.0;      // m au-dessus de l'atmosphère d'une planète visée
        // m avant la sortie : arrivé. La dernière image vise la sortie pile, mais la vitesse en float et l'arrondi des
        // positions l'en laissent parfois à 1e-12 m ; il n'y arrivait plus jamais (vitesse nulle, warp jamais fini).
        constexpr double ArrivalTolerance = 0.01;

        // Limite d'une planète : le haut de son atmosphère, ou de ses montagnes sans atmosphère.
        double Boundary(const PlanetComponent& planet) {
            return static_cast<double>(planet.radius) + planet.relief + (planet.atmosphere > 0.0f ? planet.atmosphereHeight : 0.0f);
        }

        // Distance à la limite de la planète la plus proche (planètes du monde, pas le décor d'un vaisseau).
        double DistanceToPlanets(const Scene& scene, const Math::WorldPosition& position) {
            double nearest = std::numeric_limits<double>::infinity();
            for (const auto [entity, planet] : scene.GetRegistry().view<const PlanetComponent>().each()) {
                if (scene.GetShip(entity) == NullEntity) {
                    nearest = std::min(nearest, Math::Length(Math::Delta(scene.GetWorldPosition(entity), position)) - Boundary(planet));
                }
            }
            return nearest;
        }

        double Remaining(const Scene& scene, Entity entity, const WarpDriveComponent& drive) {
            return Math::Length(Math::Delta(scene.GetWorldPosition(entity), drive.target)) - drive.exit;
        }

        // Le pilote automatique d'amarrage le mène : pas de warp.
        bool UnderAutopilot(const Scene& scene, Entity entity) {
            const auto* pilot = scene.TryGet<AutopilotComponent>(entity);
            return pilot && pilot->stage != AutopilotStage::Off;
        }

        // Cap vers la destination. Une planète sur la ligne droite (pas celle qu'on vise) est contournée : il vise le
        // point à PlanetClearance au-dessus de son atmosphère, du côté où passe déjà la ligne ; recalculé à chaque
        // image, le trajet s'incurve autour d'elle et repart droit une fois la vue dégagée.
        Math::Vector3d Heading(const Scene& scene, const Math::WorldPosition& position, const Math::WorldPosition& target) {
            const Math::Vector3d offset = Math::Delta(position, target);
            const double distance = Math::Length(offset);
            const Math::Vector3d direction = offset / distance;
            double nearest = distance;
            Math::Vector3d heading = direction;
            for (const auto [entity, planet] : scene.GetRegistry().view<const PlanetComponent>().each()) {
                const Math::WorldPosition center = scene.GetWorldPosition(entity);
                if (scene.GetShip(entity) != NullEntity || Math::Length(Math::Delta(center, target)) < 1.0) {
                    continue; // décor d'un vaisseau, ou la planète visée
                }
                const Math::Vector3d toCenter = Math::Delta(position, center);
                const double along = Math::Dot(toCenter, direction);
                const Math::Vector3d across = toCenter - direction * along; // de la ligne vers le centre
                const double clearance = Boundary(planet) + PlanetClearance;
                if (along <= 0.0 || along >= nearest || Math::Length(across) >= clearance) {
                    continue; // derrière, plus loin qu'une autre, ou à côté de la ligne
                }
                // Ligne par le centre : n'importe quel côté, perpendiculaire à la route.
                Math::Vector3d side = across * -1.0;
                if (Math::Length(side) < 1.0) {
                    side = Math::Vector3d(Math::Cross(Math::Vector3f(direction), std::abs(direction.y) < 0.9 ? Math::Vector3f{0.0f, 1.0f, 0.0f}
                                                                                                              : Math::Vector3f{1.0f, 0.0f, 0.0f}));
                }
                const Math::Vector3d detour = toCenter + side / Math::Length(side) * (clearance * 1.1);
                nearest = along;
                heading = detour / Math::Length(detour);
            }
            return heading;
        }

        void Leave(ShipComponent& ship, WarpDriveComponent& drive) {
            drive.stage = WarpStage::Off;
            drive.charge = 0.0f;
            // Retour à la vitesse normale, droit devant : la vitesse du warp ne se garde pas.
            if (const float speed = Math::Length(ship.velocity); speed > ship.maxSpeed && speed > 0.0f) {
                ship.velocity = ship.velocity * (ship.maxSpeed / speed);
            }
            ship.cruiseSpeed = std::clamp(-ship.velocity.z, 0.0f, ship.maxSpeed);
        }

        // Une image de warp : charge en se tournant, puis course vers la destination ; sorti à l'arrivée.
        void Fly(Scene& scene, Entity entity, ShipComponent& ship, WarpDriveComponent& drive, float delta, double deltaSeconds) {
            if (scene.GetParent(entity) != NullEntity || drive.speed <= 0.0f || UnderAutopilot(scene, entity)) {
                Leave(ship, drive);
                return;
            }
            if (delta <= 0.0f) {
                return; // pause
            }
            const Math::WorldPosition position = scene.GetWorldPosition(entity);
            const Math::Quaternionf rotation = scene.GetWorldRotation(entity);
            const Math::Vector3d offset = Math::Delta(position, drive.target);
            const double distance = Math::Length(offset);
            const double remaining = distance - drive.exit;
            if (remaining <= ArrivalTolerance || distance < 1.0e-3) {
                Leave(ship, drive); // arrivé
                return;
            }
            const Math::Vector3f direction(Heading(scene, position, drive.target));
            const float angle = Steering::Steer(ship, rotation,
                                                Steering::Look(direction, rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f})), delta);
            ship.throttle = 1.0f;
            if (drive.stage == WarpStage::Charging) {
                drive.charge += delta;
                if (drive.charge >= ChargeTime && angle < ChargeAngle) {
                    drive.stage = WarpStage::Cruising;
                }
                return; // garde sa vitesse en se tournant
            }
            // Il ne s'arrête qu'à destination. Près d'une planète, une image ne le porte jamais plus loin que le quart
            // de la distance qui l'en sépare : il ne la traverse pas en la contournant.
            const double planets = std::max(DistanceToPlanets(scene, position), 0.0);
            double limit = std::min({static_cast<double>(drive.speed) * 1000.0, remaining / BrakeTime, 0.25 * planets / deltaSeconds});
            limit = std::max(limit, MinSpeed);
            limit = std::min(limit, remaining / deltaSeconds); // pile à la sortie, pas au-delà
            const double speed = Math::Length(ship.velocity);
            const double grown = std::max(speed + StartAcceleration * deltaSeconds, speed * std::exp(deltaSeconds / GrowthTime));
            const float wanted = static_cast<float>(std::min(grown, limit));
            // Le long du cap (pas du nez, qui le rattrape) : il y arrive même mal tourné.
            ship.velocity = rotation.Conjugate().Rotate(direction * wanted);
        }
    }

    void FindDestinations(const Scene& scene, Entity ship, std::vector<Destination>& destinations) {
        destinations.clear();
        for (const Entity dock : scene.GetRegistry().view<const DockComponent>()) {
            const Entity station = scene.GetShip(dock);
            if (station == NullEntity || station == ship
                || std::ranges::any_of(destinations, [&](const Destination& known) { return known.entity == station; })) {
                continue;
            }
            destinations.push_back({station, scene.GetWorldPosition(station), StationExit});
        }
        for (const auto [entity, planet] : scene.GetRegistry().view<const PlanetComponent>().each()) {
            if (scene.GetShip(entity) == NullEntity) {
                destinations.push_back({entity, scene.GetWorldPosition(entity), Boundary(planet) + PlanetExit});
            }
        }
    }

    int Aim(const Scene& scene, Entity ship, std::span<const Destination> destinations) {
        const Math::WorldPosition position = scene.GetWorldPosition(ship);
        const Math::Vector3f forward = scene.GetWorldRotation(ship).Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f});
        const float limit = std::cos(AimAngle / Steering::Degrees);
        int best = -1;
        float bestCosine = limit;
        for (int i = 0; i < static_cast<int>(destinations.size()); ++i) {
            const Math::Vector3d offset = Math::Delta(position, destinations[i].position);
            const double distance = Math::Length(offset);
            if (distance - destinations[i].exit < MinDistance) {
                continue;
            }
            const float cosine = Math::Dot(Math::Vector3f(offset / distance), forward);
            if (cosine >= bestCosine) {
                best = i;
                bestCosine = cosine;
            }
        }
        return best;
    }

    EngageResult Engage(Scene& scene, Entity entity, const Destination& destination) {
        auto* ship = scene.TryGet<ShipComponent>(entity);
        auto* drive = scene.TryGet<WarpDriveComponent>(entity);
        if (!ship || !drive || drive->speed <= 0.0f || scene.GetParent(entity) != NullEntity || ship->grounded
            || UnderAutopilot(scene, entity)) {
            return EngageResult::Unavailable;
        }
        const Math::WorldPosition position = scene.GetWorldPosition(entity);
        if (DistanceToPlanets(scene, position) < 2.0 * PlanetMargin) {
            return EngageResult::Unavailable; // dans une atmosphère, ou tout près
        }
        if (Math::Length(Math::Delta(position, destination.position)) - destination.exit < MinDistance) {
            return EngageResult::TooClose;
        }
        drive->stage = WarpStage::Charging;
        drive->target = destination.position;
        drive->exit = destination.exit;
        drive->charge = 0.0f;
        ship->travel = false;
        ship->travelLevel = 0.0f;
        SyncShipControl(scene, entity);
        return EngageResult::Started;
    }

    void Stop(Scene& scene, Entity entity) {
        auto* ship = scene.TryGet<ShipComponent>(entity);
        auto* drive = scene.TryGet<WarpDriveComponent>(entity);
        if (ship && drive && drive->stage != WarpStage::Off) {
            Leave(*ship, *drive);
            SyncShipControl(scene, entity);
        }
    }

    void Update(Scene& scene, double deltaSeconds) {
        const float delta = static_cast<float>(deltaSeconds);
        for (const auto [entity, ship, drive] : scene.GetRegistry().view<ShipComponent, WarpDriveComponent>().each()) {
            if (drive.stage == WarpStage::Off) {
                ship.warpLevel = std::max(ship.warpLevel - std::max(delta, 0.0f) / CoolTime, 0.0f);
                continue;
            }
            Fly(scene, entity, ship, drive, delta, deltaSeconds);
            if (drive.stage != WarpStage::Off) {
                // Jamais en arrière : un warp relancé avant la fin du refroidissement repart de la couleur du moment.
                const float level = drive.stage == WarpStage::Cruising ? 1.0f : std::min(drive.charge / ChargeTime, 1.0f);
                ship.warpLevel = std::max(ship.warpLevel, level);
            }
            SyncShipControl(scene, entity);
        }
    }

    double GetRemaining(const Scene& scene, Entity entity) {
        const auto* drive = scene.TryGet<WarpDriveComponent>(entity);
        return drive && drive->stage != WarpStage::Off ? std::max(Remaining(scene, entity, *drive), 0.0) : 0.0;
    }
}
