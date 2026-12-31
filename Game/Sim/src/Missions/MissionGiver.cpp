#include "Missions/MissionGiver.hpp"

#include "Combat/CombatAI.hpp"
#include "Combat/GroundCombat.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Planetology/Planet.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Physics.hpp>
#include <Flux/Scene/Components/Planet.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Ships.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Game {
    void RegisterMissionGiver(Flux::ComponentRegistry& registry) {
        using namespace Flux;
        registry.Register<MissionGiverComponent>("missionGiver", "Donneur de missions")
            .Asset("mission", "Mission (fichier)", &MissionGiverComponent::mission, AssetType::Mission)
            .Enum("kind", "Sorte", &MissionGiverComponent::kind,
                  {{"destroy", "Détruire un groupe", MissionKind::Destroy},
                   {"reach", "Reconnaissance (aller au point)", MissionKind::Reach},
                   {"deliver", "Livraison (se poser sur la planète)", MissionKind::Deliver}})
            .Field("title", "Titre", &MissionGiverComponent::title)
            .Field("briefing", "Ordre de mission", &MissionGiverComponent::briefing)
            .Asset("enemyPrefab", "Ennemis (prefab)", &MissionGiverComponent::enemyPrefab, AssetType::Prefab)
            .Field("enemyCount", "Nombre d'ennemis", &MissionGiverComponent::enemyCount, {.speed = 0.1, .min = 1.0, .max = 50.0, .decimals = 0})
            .Field("reward", "Récompense (crédits)", &MissionGiverComponent::reward, {.speed = 10.0, .min = 0.0, .max = 1.0e9, .decimals = 0})
            .Field("distance", "Distance (m)", &MissionGiverComponent::distance, {.speed = 100.0, .min = 0.0, .max = 1.0e8, .decimals = 0})
            .Field("spread", "Écart (m)", &MissionGiverComponent::spread, {.speed = 0.5, .min = 0.0, .max = 1.0e4, .decimals = 1})
            .Field("reach", "Portée pour parler (m)", &MissionGiverComponent::reach, {.speed = 0.05, .min = 0.5, .max = 20.0, .decimals = 2})
            .Field("arrival", "Reconnaissance : rayon d'arrivée (m)", &MissionGiverComponent::arrival, {.speed = 10.0, .min = 10.0, .max = 1.0e6, .decimals = 0})
            .Field("destination", "Livraison : planète", &MissionGiverComponent::destination);
    }
}

namespace Game::Missions {
    using namespace Flux;

    namespace {
        constexpr float DefaultHealth = 100.0f; // ennemi sans points de vie : 10 obus du Gatling
        constexpr float DroneSize = 6.0f;       // m, drone cube quand le donneur n'a pas de prefab

        // Ennemi par défaut, sans prefab : un drone cube rouge qui vole et tire (un canon devant), mené par l'IA de
        // combat.
        Entity CreateDrone(Scene& scene, int number) {
            const Entity drone = scene.CreateEntity("Ennemi " + std::to_string(number));
            ShipComponent ship;
            ship.maxSpeed = 120.0f;
            ship.acceleration = 30.0f;
            ship.turnRate = {70.0f, 70.0f, 70.0f};
            ship.turnAcceleration = {360.0f, 360.0f, 360.0f}; // l'IA vise d'un geste sec
            ship.levelAssist = false;
            ship.fallsWithoutPilot = false;
            scene.Add<ShipComponent>(drone, ship);
            const Entity hull = scene.CreateEntity("Coque", drone);
            scene.Get<TransformComponent>(hull).scale = {DroneSize, DroneSize, DroneSize};
            scene.Add<MeshRendererComponent>(hull, MeshType::Cube, Math::LinearColor::FromSrgb8(200, 40, 30));
            scene.Add<ColliderComponent>(hull);
            const Entity hardpoint = scene.CreateEntity("Emport", drone);
            scene.Get<TransformComponent>(hardpoint).position = {0.0, 0.0, -DroneSize * 0.5 - 0.1};
            scene.Add<HardpointComponent>(hardpoint);
            const Entity gun = scene.CreateEntity("Canon", hardpoint);
            WeaponComponent weapon;
            weapon.fireRate = 4.0f;
            weapon.damage = 4.0f;
            weapon.range = 2000.0f;
            weapon.cone = 15.0f;
            weapon.muzzle = 1.5f;
            weapon.color = {1.0f, 0.2f, 0.15f};
            scene.Add<WeaponComponent>(gun, weapon);
            const Entity barrel = scene.CreateEntity("Tube", gun);
            scene.Get<TransformComponent>(barrel).position = {0.0, 0.0, -0.75};
            scene.Get<TransformComponent>(barrel).scale = {0.4f, 0.4f, 1.5f};
            scene.Add<MeshRendererComponent>(barrel, MeshType::Cube, Math::LinearColor::FromSrgb8(60, 60, 60));
            scene.Add<CombatAIComponent>(drone);
            return drone;
        }

        bool HasHealth(const Scene& scene, Entity entity) {
            if (scene.TryGet<HealthComponent>(entity)) {
                return true;
            }
            bool found = false;
            scene.ForEachChild(entity, [&](Entity child) { found = found || HasHealth(scene, child); });
            return found;
        }
    }

    Entity FindGiver(const Scene& scene, Entity player) {
        if (player == NullEntity || !scene.IsValid(player)) {
            return NullEntity;
        }
        const Math::WorldPosition position = scene.GetWorldPosition(player);
        Entity best = NullEntity;
        double bestDistance = 0.0;
        for (const auto [entity, giver] : scene.GetRegistry().view<const MissionGiverComponent>().each()) {
            const double distance = Math::Length(Math::Delta(position, scene.GetWorldPosition(entity)));
            if (entity != player && distance <= giver.reach && (best == NullEntity || distance < bestDistance)) {
                best = entity;
                bestDistance = distance;
            }
        }
        return best;
    }

    Entity GetStation(const Scene& scene, Entity giver) {
        const Entity station = scene.GetShip(giver);
        return station != NullEntity ? station : giver;
    }

    Math::WorldPosition GetPointAhead(const Scene& scene, Entity frame, float distance) {
        Math::WorldPosition point = scene.GetWorldPosition(frame);
        const Math::Vector3f forward = scene.GetWorldRotation(frame).Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f});
        point += Math::Vector3d(forward) * static_cast<double>(std::max(distance, 0.0f));
        return point;
    }

    std::expected<std::vector<Entity>, std::string> SpawnEnemies(Scene& scene, const ComponentRegistry& components,
                                                                 const SceneSerializer::PrefabReader& prefabs, Entity station,
                                                                 const EnemyGroup& group) {
        const Math::WorldPosition center = GetPointAhead(scene, station, group.distance);
        const Math::Quaternionf frame = scene.GetWorldRotation(station);
        const Math::Vector3f side = frame.Rotate(Math::Vector3f{1.0f, 0.0f, 0.0f});
        const Math::Vector3f forward = frame.Rotate(Math::Vector3f{0.0f, 0.0f, -1.0f});
        // Tournés vers la station : leur avant (-z) vers elle.
        const Math::Quaternionf facing =
            Math::Normalize(frame * Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, std::numbers::pi_v<float>));
        const int count = std::clamp(group.count, 1, 50);
        std::vector<Entity> enemies;
        enemies.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i) {
            Entity enemy = NullEntity;
            if (group.prefab.empty()) {
                enemy = CreateDrone(scene, i + 1);
            } else {
                auto placed = SceneSerializer::Instantiate(scene, components, group.prefab, prefabs);
                if (!placed) {
                    for (const Entity spawned : enemies) {
                        scene.DestroyEntity(spawned);
                    }
                    return std::unexpected(std::move(placed.error()));
                }
                enemy = *placed;
            }
            // En cercle autour du centre, dans le plan de la station ; seul, au centre.
            const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(i) / static_cast<float>(count);
            const float radius = count > 1 ? std::max(group.spread, 0.0f) : 0.0f;
            Math::WorldPosition position = center;
            position += Math::Vector3d(side * (std::cos(angle) * radius) + forward * (std::sin(angle) * radius));
            TransformComponent& transform = scene.Get<TransformComponent>(enemy);
            transform.position = position.offset;
            transform.rotation = facing;
            if (position.sector != Math::Vector3i64{}) {
                scene.Add<SectorComponent>(enemy, position.sector);
            } else if (scene.TryGet<SectorComponent>(enemy)) {
                scene.Remove<SectorComponent>(enemy);
            }
            // Un vaisseau ennemi ne tombe pas sans pilote (près d'une planète ou dans un monde à gravité) ; sans
            // points de vie, il serait indestructible et la mission impossible. Sans IA de combat, il en reçoit une :
            // il se défend.
            if (auto* ship = scene.TryGet<ShipComponent>(enemy)) {
                ship->fallsWithoutPilot = false;
                if (!scene.TryGet<CombatAIComponent>(enemy)) {
                    scene.Add<CombatAIComponent>(enemy);
                }
            }
            if (!HasHealth(scene, enemy)) {
                scene.Add<HealthComponent>(enemy, HealthComponent{.health = DefaultHealth});
            }
            enemies.push_back(enemy);
        }
        return enemies;
    }

    Entity FindPlanet(const Scene& scene, std::string_view name) {
        if (name.empty()) {
            return NullEntity;
        }
        for (const auto [entity, planet, planetName] : scene.GetRegistry().view<const PlanetComponent, const NameComponent>().each()) {
            if (planetName.name == name) {
                return entity;
            }
        }
        return NullEntity;
    }

    Math::WorldPosition GetApproach(const Scene& scene, Entity planet, Entity station) {
        const PlanetComponent& body = scene.Get<PlanetComponent>(planet);
        Math::WorldPosition point = scene.GetWorldPosition(planet);
        const Math::Vector3d toStation = Math::Delta(point, scene.GetWorldPosition(station));
        const double length = Math::Length(toStation);
        const Math::Vector3d up = length > 1.0 ? toStation / length : Math::Vector3d{0.0, 1.0, 0.0};
        point += up * (static_cast<double>(body.radius) + static_cast<double>(std::max(body.relief, 0.0f)) + 15000.0);
        return point;
    }

    namespace {
        // Le sol d'une planète, ou la mer là où elle le couvre, comme l'altitude affichée en vol (FlightSurroundings).
        class GroundHeights {
            public:
            GroundHeights(const Scene& scene, Entity planet, bool wait)
                : m_body(scene.Get<PlanetComponent>(planet)),
                  m_terrain(Planetology::MakeTerrain(m_body, scene.TryGet<CraterComponent>(planet), scene.TryGet<ErosionComponent>(planet), wait)),
                  m_center(scene.GetWorldPosition(planet)), m_toPlanet(scene.GetWorldRotation(planet).Conjugate()) {}

            // Point à above mètres du sol, dans cette direction (unitaire, repère du monde).
            Math::WorldPosition At(const Math::Vector3d& up, double above) const {
                double ground = m_terrain->GetHeight(m_toPlanet.Rotate(up), m_terrain->GetOctaves(m_terrain->GetMaxLevel()));
                if (m_body.ocean) {
                    ground = std::max(ground, m_body.seaLevel * 0.01 * m_body.relief);
                }
                Math::WorldPosition point = m_center;
                point += up * (static_cast<double>(m_body.radius) + ground + above);
                return point;
            }

            private:
            const PlanetComponent& m_body;
            std::shared_ptr<const Planetology::Terrain> m_terrain;
            Math::WorldPosition m_center;
            Math::Quaternionf m_toPlanet;
        };

        // Du centre de la planète vers la station, unitaire : le lieu des missions au sol.
        Math::Vector3d GetApproachDirection(const Scene& scene, Entity planet, Entity station) {
            return Math::Normalize(Math::Delta(scene.GetWorldPosition(planet), GetApproach(scene, planet, station)));
        }
    }

    Math::WorldPosition GetLandingPoint(const Scene& scene, Entity planet, Entity station) {
        return GroundHeights(scene, planet, false).At(GetApproachDirection(scene, planet, station), 0.0);
    }

    bool IsNearGroundEnemies(const Scene& scene, Entity player, Entity planet, Entity station) {
        const PlanetComponent& body = scene.Get<PlanetComponent>(planet);
        const Math::Vector3d direction = GetApproachDirection(scene, planet, station);
        const Math::Vector3d offset = Math::Delta(scene.GetWorldPosition(planet), scene.GetWorldPosition(player));
        const double along = Math::Dot(offset, direction);
        return along > 0.0 && Math::Length(offset - direction * along) <= GroundSpawnDistance
               && along <= static_cast<double>(body.radius) + static_cast<double>(std::max(body.relief, 0.0f)) + GroundSpawnAltitude;
    }

    std::expected<std::vector<Entity>, std::string> SpawnGroundEnemies(Scene& scene, const ComponentRegistry& components,
                                                                       const SceneSerializer::PrefabReader& prefabs, Entity planet,
                                                                       Entity station, const EnemyGroup& group) {
        const Math::Vector3d direction = GetApproachDirection(scene, planet, station);
        const double bodyRadius = static_cast<double>(scene.Get<PlanetComponent>(planet).radius);
        const int count = std::clamp(group.count, 1, 50);
        // Les places d'abord : la scène va grandir. Carte d'érosion attendue, sinon ils naîtraient au-dessus des vallées.
        std::vector<Math::WorldPosition> places;
        places.reserve(static_cast<std::size_t>(count));
        {
            const GroundHeights ground(scene, planet, true);
            const Math::Vector3d axis = std::abs(direction.y) < 0.9 ? Math::Vector3d{0.0, 1.0, 0.0} : Math::Vector3d{1.0, 0.0, 0.0};
            const Math::Vector3d east = Math::Normalize(Math::Cross(axis, direction));
            const Math::Vector3d north = Math::Cross(direction, east);
            const double radius = count > 1 ? static_cast<double>(std::max(group.spread, 0.0f)) : 0.0;
            for (int i = 0; i < count; ++i) {
                const double angle = 2.0 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(count);
                const Math::Vector3d side = east * std::cos(angle) + north * std::sin(angle);
                places.push_back(ground.At(Math::Normalize(direction * bodyRadius + side * radius), 0.5)); // un peu au-dessus : il se pose
            }
        }
        std::vector<Entity> enemies;
        enemies.reserve(places.size());
        for (std::size_t i = 0; i < places.size(); ++i) {
            const auto placed = SceneSerializer::Instantiate(scene, components, group.prefab, prefabs);
            if (!placed) {
                for (const Entity spawned : enemies) {
                    scene.DestroyEntity(spawned);
                }
                return std::unexpected(placed.error());
            }
            const Entity enemy = *placed;
            scene.Get<TransformComponent>(enemy).position = places[i].offset;
            if (places[i].sector != Math::Vector3i64{}) {
                scene.GetRegistry().emplace_or_replace<SectorComponent>(enemy, places[i].sector);
            } else {
                scene.GetRegistry().remove<SectorComponent>(enemy);
            }
            if (auto* character = scene.TryGet<CharacterComponent>(enemy)) {
                character->player = false;
            }
            if (!scene.TryGet<RaiderComponent>(enemy)) {
                scene.Add<RaiderComponent>(enemy);
            }
            if (!scene.TryGet<HealthComponent>(enemy)) {
                scene.Add<HealthComponent>(enemy, HealthComponent{.health = DefaultHealth});
            }
            scene.Get<RaiderComponent>(enemy).noise = 0x9e3779b9u * static_cast<std::uint32_t>(i + 1); // chacun ses écarts de tir
            enemies.push_back(enemy);
        }
        return enemies;
    }

    bool HasLanded(const Scene& scene, Entity player, Entity planet) {
        if (player == NullEntity || planet == NullEntity || !scene.IsValid(player) || !scene.IsValid(planet)) {
            return false;
        }
        const PlanetComponent& body = scene.Get<PlanetComponent>(planet);
        const double distance = Math::Length(Math::Delta(scene.GetWorldPosition(planet), scene.GetWorldPosition(player)));
        if (distance > static_cast<double>(body.radius) + static_cast<double>(std::max(body.relief, 0.0f)) + 500.0) {
            return false;
        }
        // Aux commandes ou à bord : le vaisseau doit être posé ; à pied (hors de tout vaisseau), il est sur le sol.
        Entity ship = Ships::GetPilotedShip(scene, player);
        if (ship == NullEntity) {
            ship = scene.GetShip(player);
        }
        const auto* flight = ship != NullEntity ? scene.TryGet<ShipComponent>(ship) : nullptr;
        return ship == NullEntity || (flight && flight->grounded);
    }

    int CountAlive(const Scene& scene, std::span<const Entity> enemies) {
        return static_cast<int>(std::ranges::count_if(enemies, [&](Entity enemy) { return scene.IsValid(enemy); }));
    }
}
