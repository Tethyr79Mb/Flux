#include "Combat/Turrets.hpp"

#include "Combat/Weapons.hpp"

#include <Flux/Physics/PhysicsWorld.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Game {
    using namespace Flux;

    void RegisterTurret(ComponentRegistry& registry) {
        registry.Register<TurretComponent>("turret", "Tourelle")
            .Field("turnRate", "Vitesse de rotation (°/s)", &TurretComponent::turnRate, {.speed = 0.5, .min = 0.0, .max = 720.0, .decimals = 0})
            .Field("minPitch", "Canons au plus bas (°)", &TurretComponent::minPitch, {.speed = 0.5, .min = -90.0, .max = 90.0, .decimals = 0})
            .Field("maxPitch", "Canons au plus haut (°)", &TurretComponent::maxPitch, {.speed = 0.5, .min = -90.0, .max = 90.0, .decimals = 0})
            .Field("yaw", "Azimut", &TurretComponent::yaw, {.hidden = true})
            .Replicated()
            .Field("pitch", "Hauteur", &TurretComponent::pitch, {.hidden = true})
            .Replicated();
    }

    namespace Turrets {
        namespace {
            constexpr float Radians = std::numbers::pi_v<float> / 180.0f;
            constexpr float SectorDegrees = 15.0f;
            constexpr float ClearanceStep = 3.0f;    // °, pas de recherche de la hauteur libre
            constexpr float AlignedDegrees = 0.5f;   // écart toléré pour tirer
            constexpr float ClearShotLength = 150.0f; // m : au-delà, plus rien du plus grand vaisseau

            float WrapDegrees(float angle) {
                return std::remainder(angle, 360.0f);
            }

            float Approach(float from, float to, float step) {
                return from + std::clamp(to - from, -step, step);
            }

            Math::Quaternionf YawRotation(float degrees) {
                return Math::Quaternionf::FromAxisAngle({0.0f, 1.0f, 0.0f}, degrees * Radians);
            }

            Math::Quaternionf PitchRotation(float degrees) {
                return Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, degrees * Radians);
            }

            // Place d'une pièce dans le repère de son vaisseau, celui de ses corps de collision.
            struct ShipPose
            {
                Math::Vector3d position;
                Math::Quaternionf rotation;
            };

            ShipPose GetShipPose(const Scene& scene, Entity ship, Entity entity) {
                const Math::Quaternionf inverse = scene.GetWorldRotation(ship).Conjugate();
                return {inverse.Rotate(Math::Delta(scene.GetWorldPosition(ship), scene.GetWorldPosition(entity))),
                        inverse * scene.GetWorldRotation(entity)};
            }

            // Pour chaque azimut, la hauteur la plus basse d'où les tubes, jusqu'à leur bouche, ne traversent rien du
            // vaisseau, même plus haut. Mesurée une fois : quelques centaines de rayons courts.
            std::array<float, 24> MeasureClearance(const Scene& scene, Entity mount, Entity base, Entity hardpoint,
                                                   const TurretComponent& turret, const PhysicsWorld& physics) {
                std::array<float, 24> clearance;
                clearance.fill(turret.minPitch);
                const Entity ship = scene.GetShip(mount);
                const ShipPose pose = GetShipPose(scene, ship, mount);
                const Math::Vector3f basePosition(scene.Get<TransformComponent>(base).position);
                const Math::Vector3f pivot(scene.Get<TransformComponent>(hardpoint).position);
                for (std::size_t sector = 0; sector < clearance.size(); ++sector) {
                    const Math::Quaternionf yaw = pose.rotation * YawRotation(SectorDegrees * static_cast<float>(sector));
                    const Math::Vector3d center = pose.position + Math::Vector3d(pose.rotation.Rotate(basePosition) + yaw.Rotate(pivot));
                    for (float pitch = turret.maxPitch; pitch >= turret.minPitch; pitch -= ClearanceStep) {
                        const Math::Quaternionf rotation = yaw * PitchRotation(pitch);
                        bool free = true;
                        scene.ForEachChild(hardpoint, [&](Entity child) {
                            const auto* weapon = scene.TryGet<WeaponComponent>(child);
                            if (!weapon || !free) {
                                return;
                            }
                            const Math::Vector3f side(scene.Get<TransformComponent>(child).position);
                            free = !physics.CastShipRay(ship, center + Math::Vector3d(rotation.Rotate(side)),
                                                        rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -std::max(weapon->muzzle, 0.1f)}), mount);
                        });
                        if (!free) {
                            clearance[sector] = std::min(pitch + ClearanceStep, turret.maxPitch);
                            break;
                        }
                    }
                }
                return clearance;
            }

            float GetLowestPitch(const TurretComponent& turret, float yaw) {
                if (!turret.clearance) {
                    return turret.minPitch;
                }
                const auto& clearance = *turret.clearance;
                const float sector = (yaw < 0.0f ? yaw + 360.0f : yaw) / SectorDegrees;
                const float start = std::floor(sector);
                const std::size_t index = static_cast<std::size_t>(start) % clearance.size();
                return std::lerp(clearance[index], clearance[(index + 1) % clearance.size()], sector - start);
            }

            void Show(Scene& scene, Entity hardpoint, float yaw, float pitch) {
                scene.Get<TransformComponent>(scene.GetParent(hardpoint)).rotation = YawRotation(yaw);
                scene.Get<TransformComponent>(hardpoint).rotation = PitchRotation(pitch);
            }
        }

        TurretComponent* Find(Scene& scene, Entity hardpoint) {
            const Entity base = scene.GetParent(hardpoint);
            const Entity mount = base != NullEntity ? scene.GetParent(base) : NullEntity;
            return mount != NullEntity ? scene.TryGet<TurretComponent>(mount) : nullptr;
        }

        void Turn(Scene& scene, Entity hardpoint, TurretComponent& turret, const Math::Vector3f& direction,
                  const PhysicsWorld* physics, float deltaSeconds) {
            const Entity base = scene.GetParent(hardpoint);
            const Entity mount = scene.GetParent(base);
            if (!turret.clearance && physics) {
                turret.clearance = MeasureClearance(scene, mount, base, hardpoint, turret, *physics);
            }

            const bool aiming = Math::Length(direction) > 1.0e-3f;
            const Math::Vector3f local = aiming ? scene.GetWorldRotation(mount).Conjugate().Rotate(Math::Normalize(direction))
                                                : Math::Vector3f{0.0f, 0.0f, -1.0f};
            // À la verticale de la tourelle, l'azimut ne veut plus rien dire : on garde le sien.
            const float wantedYaw = std::hypot(local.x, local.z) > 1.0e-3f ? std::atan2(-local.x, -local.z) / Radians : turret.yaw;
            const float wantedPitch = std::asin(std::clamp(local.y, -1.0f, 1.0f)) / Radians;

            const float step = std::max(turret.turnRate, 0.0f) * deltaSeconds;
            const float yaw = WrapDegrees(turret.yaw + std::clamp(WrapDegrees(wantedYaw - turret.yaw), -step, step));
            const float highest = std::max(turret.maxPitch, turret.minPitch);
            // Les canons se lèvent avant d'entrer dans un secteur où la coque dépasse : le socle les attend.
            const float lowest = std::max(GetLowestPitch(turret, turret.yaw), GetLowestPitch(turret, yaw));
            turret.pitch = Approach(turret.pitch, std::clamp(wantedPitch, std::min(lowest, highest), highest), step);
            if (turret.pitch >= lowest - 1.0e-3f) {
                turret.yaw = yaw;
            }
            turret.aligned = aiming && std::abs(turret.pitch - wantedPitch) <= AlignedDegrees
                             && std::abs(WrapDegrees(wantedYaw - turret.yaw)) * std::cos(turret.pitch * Radians) <= AlignedDegrees;
            Show(scene, hardpoint, turret.yaw, turret.pitch);
        }

        bool HasClearShot(const Scene& scene, Entity weapon, Entity hardpoint, const PhysicsWorld& physics) {
            const Entity ship = scene.GetShip(weapon);
            const ShipPose pose = GetShipPose(scene, ship, weapon);
            return !physics.CastShipRay(ship, pose.position, pose.rotation.Rotate(Math::Vector3f{0.0f, 0.0f, -ClearShotLength}),
                                        scene.GetParent(scene.GetParent(hardpoint)));
        }

        void Animate(Scene& scene, double deltaSeconds) {
            for (const auto [hardpoint, component] : scene.GetRegistry().view<HardpointComponent>().each()) {
                TurretComponent* turret = Find(scene, hardpoint);
                if (!turret) {
                    continue;
                }
                if (!turret->shown) {
                    turret->shown = {turret->yaw, turret->pitch}; // rejoint en cours de partie : tout de suite en place
                }
                // Entre deux instantanés, la pièce continue à sa vitesse au lieu d'avancer par à-coups.
                auto& [yaw, pitch] = *turret->shown;
                const float step = std::max(turret->turnRate, 0.0f) * static_cast<float>(deltaSeconds);
                yaw = WrapDegrees(yaw + std::clamp(WrapDegrees(turret->yaw - yaw), -step, step));
                pitch = Approach(pitch, turret->pitch, step);
                Show(scene, hardpoint, yaw, pitch);
            }
        }

        void Reset(Scene& scene) {
            for (const auto [entity, turret] : scene.GetRegistry().view<TurretComponent>().each()) {
                turret = TurretComponent{.turnRate = turret.turnRate, .minPitch = turret.minPitch, .maxPitch = turret.maxPitch};
            }
        }
    }
}
