#include "Core/FlightSurroundings.hpp"

#include "Flux/Physics/PhysicsWorld.hpp"
#include "Flux/Planetology/Planet.hpp"
#include "Flux/Scene/Components/Planet.hpp"
#include "Flux/Scene/Scene.hpp"

#include <algorithm>
#include <cmath>

namespace Flux {
    FlightState FlightSurroundings::Get(Scene& scene, PhysicsWorld* physics, Entity ship) {
        FlightState flight;
        // L'air des planètes ou du monde (WorldComponent), comme pour les objets qui tombent.
        if (physics) {
            flight.air = std::min(1.0f, physics->GetOutsideAir(scene, ship));
        }
        const Math::WorldPosition position = scene.GetWorldPosition(ship);
        const PlanetComponent* nearest = nullptr;
        const CraterComponent* craters = nullptr;
        const ErosionComponent* erosion = nullptr;
        Math::Vector3d offset{};
        Math::Quaternionf rotation;
        for (const auto [entity, planet] : scene.GetRegistry().view<const PlanetComponent>().each()) {
            if (scene.GetShip(entity) != NullEntity) {
                continue; // décor d'un vaisseau
            }
            const Math::Vector3d candidate = Math::Delta(scene.GetWorldPosition(entity), position);
            if (!nearest || Math::Length(candidate) - planet.radius < Math::Length(offset) - nearest->radius) {
                nearest = &planet;
                craters = scene.GetRegistry().try_get<CraterComponent>(entity);
                erosion = scene.GetRegistry().try_get<ErosionComponent>(entity);
                offset = candidate;
                rotation = scene.GetWorldRotation(entity);
            }
        }
        // Dans l'espace (au-delà de deux rayons, là où s'arrête sa gravité, voir PlanetGround) : pas d'altitude.
        if (!nearest || Math::Length(offset) < 1.0 || Math::Length(offset) > 2.0 * nearest->radius) {
            return flight;
        }
        const Planetology::ReliefShape shape = Planetology::GetReliefShape(*nearest, craters, erosion);
        const auto same = [&](const Relief& relief) {
            return relief.terrain->GetRadius() == nearest->radius && relief.terrain->GetRelief() == nearest->relief
                && relief.seed == nearest->seed && relief.shape == shape;
        };
        std::shared_ptr<const Planetology::Terrain> terrain;
        if (const auto found = std::ranges::find_if(m_reliefs, same); found != m_reliefs.end()) {
            terrain = found->terrain;
        } else {
            // Carte d'érosion en calcul : altitude au-dessus du relief sans vallées, gardé seulement une fois complet.
            bool pending = false;
            terrain = Planetology::MakeTerrain(*nearest, craters, erosion, false, &pending);
            if (!pending) {
                // Planète réglée autrement (éditeur) ou trop de planètes à la fois : la plus ancienne laisse sa place.
                if (m_reliefs.size() >= MaxReliefs) {
                    m_reliefs.erase(m_reliefs.begin());
                }
                m_reliefs.push_back({terrain, nearest->seed, shape});
            }
        }
        flight.nearPlanet = true;
        flight.up = Math::Normalize(offset);
        flight.center = Math::Length(offset);
        const Math::Vector3d direction = rotation.Conjugate().Rotate(flight.up);
        const int octaves = terrain->GetOctaves(terrain->GetMaxLevel());
        const double sea = nearest->ocean ? nearest->seaLevel * 0.01 * nearest->relief : -1.0e30;
        const auto groundAt = [&](const Math::Vector3d& at) { return std::max(terrain->GetHeight(at, octaves), sea); };
        const double ground = groundAt(direction);
        flight.altitude = Math::Length(offset) - nearest->radius - ground;

        // Nord : l'axe de la planète ramené dans le plan du lieu.
        const Math::Vector3d pole = rotation.Rotate(Math::Vector3d{0.0, 1.0, 0.0});
        const Math::Vector3d north = pole - flight.up * Math::Dot(pole, flight.up);
        flight.north = Math::Length(north) > 1.0e-6 ? Math::Normalize(north) : Math::Vector3d{};

        // Pente : deux hauteurs de plus à quelques mètres (l'empreinte d'un vaisseau), seulement près du sol, où elle
        // sert ; le plan des trois points donne la normale (repère de la planète, puis monde).
        flight.groundNormal = flight.up;
        if (flight.altitude < FlightState::GroundNormalAltitude) {
            constexpr double Step = 4.0; // m
            const Math::Vector3d axis = std::abs(direction.y) < 0.9 ? Math::Vector3d{0.0, 1.0, 0.0} : Math::Vector3d{1.0, 0.0, 0.0};
            const Math::Vector3d east = Math::Normalize(Math::Cross(axis, direction));
            const Math::Vector3d south = Math::Cross(east, direction);
            const double angle = Step / static_cast<double>(nearest->radius);
            const auto surface = [&](const Math::Vector3d& at) {
                const Math::Vector3d unit = Math::Normalize(at);
                return unit * (static_cast<double>(nearest->radius) + groundAt(unit));
            };
            const Math::Vector3d here = direction * (static_cast<double>(nearest->radius) + ground);
            const Math::Vector3d normal = Math::Cross(surface(direction + east * angle) - here, surface(direction + south * angle) - here);
            if (Math::Length(normal) > 0.0) {
                const Math::Vector3d local = Math::Normalize(normal);
                flight.groundNormal = rotation.Rotate(Math::Dot(local, direction) < 0.0 ? local * -1.0 : local);
            }
        }
        const double height = std::max(nearest->atmosphereHeight, 100.0f);
        const double above = std::max(Math::Length(offset) - nearest->radius, 0.0);
        flight.boundary = std::max(nearest->atmosphere > 0.0f ? above - height : flight.altitude, 0.0);
        return flight;
    }
}
