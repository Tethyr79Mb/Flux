#include "Ship/Lift.hpp"

#include "Navigation/Docking.hpp"
#include "GameSim.hpp"

#include <Flux/Core/Simulation.hpp>
#include <Flux/Physics/PhysicsWorld.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Physics.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Ships.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace Game {
    using namespace Flux;

    void RegisterLift(ComponentRegistry& registry) {
        registry.Register<LiftComponent>("lift", "Ascenseur")
            .Field("travel", "Course (m)", &LiftComponent::travel, {.speed = 0.05, .min = 0.1, .max = 1000.0, .decimals = 2})
            .Field("speed", "Vitesse (m/s)", &LiftComponent::speed, {.speed = 0.05, .min = 0.1, .max = 20.0, .decimals = 2})
            .Field("width", "Largeur (m)", &LiftComponent::width, {.speed = 0.05, .min = 0.5, .max = 100.0, .decimals = 2})
            .Field("depth", "Profondeur (m)", &LiftComponent::depth, {.speed = 0.05, .min = 0.5, .max = 100.0, .decimals = 2})
            .Field("thickness", "Épaisseur (m)", &LiftComponent::thickness, {.speed = 0.01, .min = 0.1, .max = 10.0, .decimals = 2})
            .Field("reach", "Portée de l'appel (m)", &LiftComponent::reach, {.speed = 0.05, .min = 0.5, .max = 100.0, .decimals = 2})
            .Field("lowered", "En bas", &LiftComponent::lowered)
            .Replicated()
            .Field("drop", "Descente", &LiftComponent::drop, {.hidden = true})
            .Replicated();
        registry.Register<LiftCableComponent>("liftCable", "Câbles d'ascenseur")
            .Field("length", "Longueur du modèle (m)", &LiftCableComponent::length, {.speed = 0.01, .min = 0.01, .max = 100.0, .decimals = 2});
        registry.Register<LiftHatchComponent>("liftHatch", "Trappe d'ascenseur")
            .Field("angle", "Angle, ouverte (°)", &LiftHatchComponent::angle, {.speed = 0.5, .min = -180.0, .max = 180.0, .decimals = 0})
            .Field("duration", "Durée du mouvement (s)", &LiftHatchComponent::duration, {.speed = 0.05, .min = 0.1, .max = 60.0, .decimals = 1})
            .Field("turned", "Angle donné", &LiftHatchComponent::turned, {.hidden = true});
    }

    namespace Lifts {
        namespace {
            constexpr float Acceleration = 1.5f; // m/s², départ et arrêt en douceur
            constexpr float Edge = 0.3f;         // m, autour de la plateforme : la carrure d'un personnage
            constexpr float Gap = 0.01f;         // m, laissé entre la plateforme et le sol

            Entity FindPlatform(const Scene& scene, Entity lift) {
                Entity platform = NullEntity;
                scene.ForEachChild(lift, [&](Entity child) {
                    const auto* collider = scene.TryGet<ColliderComponent>(child);
                    if (collider && collider->movable && !scene.TryGet<LiftHatchComponent>(child)) {
                        platform = child;
                    }
                });
                return platform;
            }

            // Place d'une entité dans le repère de l'ascenseur (dessus de la plateforme en haut).
            Math::Vector3f ToLift(const Scene& scene, Entity lift, Entity entity) {
                const Math::Vector3d delta = Math::Delta(scene.GetWorldPosition(lift), scene.GetWorldPosition(entity));
                return Math::Vector3f(scene.GetWorldRotation(lift).Conjugate().Rotate(delta));
            }

            bool IsOver(const LiftComponent& lift, const Math::Vector3f& feet, float margin) {
                return std::abs(feet.x) <= lift.width * 0.5f + margin && std::abs(feet.z) <= lift.depth * 0.5f + margin;
            }

            bool IsAboard(const LiftComponent& lift, const Math::Vector3f& feet) {
                return IsOver(lift, feet, 0.0f) && std::abs(feet.y + lift.drop) < 0.4f;
            }

            bool HasPilot(const Scene& scene, Entity ship) {
                for (const auto [entity, character] : scene.GetRegistry().view<const CharacterComponent>().each()) {
                    if (character.seat != NullEntity && scene.IsValid(character.seat) && scene.GetShip(character.seat) == ship) {
                        if (const auto* seat = scene.TryGet<SeatComponent>(character.seat); seat && seat->pilot) {
                            return true;
                        }
                    }
                }
                return false;
            }

            // Hors d'un vaisseau, ou dans une station (qui ne se pose pas) : toujours.
            bool MayLower(const Scene& scene, Entity lift) {
                const Entity ship = scene.GetShip(lift);
                const ShipComponent* component = ship != NullEntity ? scene.TryGet<ShipComponent>(ship) : nullptr;
                if (!component || component->maxSpeed <= 0.0f) {
                    return true;
                }
                return (component->grounded || Docking::IsDocked(scene, ship)) && !component->autopilot && !HasPilot(scene, ship);
            }

            struct Call
            {
                Entity lift = NullEntity;
                Prompt prompt = Prompt::None;
            };

            // L'ascenseur le plus proche de ce personnage debout, et ce qu'il lui répondrait.
            Call Find(const Scene& scene, Entity character) {
                const auto* walker = scene.TryGet<CharacterComponent>(character);
                if (!walker || walker->seat != NullEntity) {
                    return {};
                }
                Call best;
                float nearest = std::numeric_limits<float>::max();
                for (const auto [entity, lift] : scene.GetRegistry().view<const LiftComponent>().each()) {
                    const Math::Vector3f feet = ToLift(scene, entity, character);
                    const float distance = std::hypot(feet.x, feet.z);
                    // Un peu plus bas que la course : au pied d'une pente.
                    if (distance > lift.reach || distance >= nearest || feet.y > 1.0f || feet.y < -lift.travel - 2.0f) {
                        continue;
                    }
                    const bool below = feet.y < -std::min(1.0f, lift.travel * 0.5f);
                    nearest = distance;
                    best.lift = entity;
                    if (IsAboard(lift, feet)) {
                        best.prompt = lift.lowered ? Prompt::GoUp : Prompt::GoDown;
                    } else {
                        best.prompt = lift.lowered == below ? Prompt::StepOn : Prompt::Call;
                    }
                    const bool lowers = best.prompt == Prompt::GoDown || (best.prompt == Prompt::Call && below);
                    if (lowers && !MayLower(scene, entity)) {
                        best.prompt = Prompt::Locked;
                    }
                }
                return best;
            }

            // Descente possible : jusqu'au premier point de la plateforme qui touche (le centre et les quatre coins). Le
            // sol de son propre vaisseau (ou de sa station) ne compte pas : là, la course donne l'étage du bas.
            float FindStop(const Scene& scene, const PhysicsWorld& physics, Entity entity, const LiftComponent& lift) {
                const Entity ship = scene.GetShip(entity);
                const Math::Quaternionf rotation = scene.GetWorldRotation(entity);
                const Math::WorldPosition origin = scene.GetWorldPosition(entity);
                const float start = lift.drop + Gap; // juste sous la plateforme, qui ne se trouve pas elle-même
                const float length = lift.travel - lift.drop + Gap;
                const Math::Vector3f down = rotation.Rotate(Math::Vector3f{0.0f, -length, 0.0f});
                float stop = lift.travel;
                for (const Math::Vector3f& corner : {Math::Vector3f{0.0f, 0.0f, 0.0f}, Math::Vector3f{-0.48f, 0.0f, -0.48f},
                                                     Math::Vector3f{0.48f, 0.0f, -0.48f}, Math::Vector3f{-0.48f, 0.0f, 0.48f},
                                                     Math::Vector3f{0.48f, 0.0f, 0.48f}}) {
                    Math::WorldPosition from = origin;
                    from += Math::Vector3d(
                        rotation.Rotate(Math::Vector3f{corner.x * lift.width, -lift.thickness - start, corner.z * lift.depth}));
                    const auto hit = physics.CastRay(scene, from, down, ship);
                    // Quelqu'un dessous n'est pas le sol : la plateforme l'attend (IsBlocked).
                    if (hit && !(scene.IsValid(hit->entity) && scene.TryGet<CharacterComponent>(hit->entity))) {
                        stop = std::min(stop, start + hit->fraction * length - 2.0f * Gap);
                    }
                }
                return std::max(stop, 0.0f);
            }

            // Un personnage sous la plateforme : elle ne descend pas sur lui.
            bool IsBlocked(const Scene& scene, Entity entity, const LiftComponent& lift) {
                for (const auto [character, component] : scene.GetRegistry().view<const CharacterComponent>().each()) {
                    const Math::Vector3f feet = ToLift(scene, entity, character);
                    const float under = -lift.drop - lift.thickness;
                    if (component.seat == NullEntity && IsOver(lift, feet, Edge) && feet.y < under - 0.1f
                        && feet.y + component.height > under - 0.3f) {
                        return true;
                    }
                }
                return false;
            }

            void Place(Scene& scene, Entity entity, Entity platform, LiftComponent& lift, float drop) {
                scene.Get<TransformComponent>(platform).position.y -= static_cast<double>(drop - lift.drop);
                lift.drop = drop;
                scene.ForEachChild(entity, [&](Entity child) {
                    if (const auto* cable = scene.TryGet<LiftCableComponent>(child)) {
                        scene.Get<TransformComponent>(child).scale.y = std::max(drop / std::max(cable->length, 0.01f), 0.001f);
                    }
                });
            }

            void Turn(Scene& scene, Entity entity, LiftHatchComponent& hatch, float wanted) {
                const float radians = (wanted - hatch.turned) * std::numbers::pi_v<float> / 180.0f;
                TransformComponent& transform = scene.Get<TransformComponent>(entity);
                transform.rotation = Math::Normalize(transform.rotation * Math::Quaternionf::FromAxisAngle({0.0f, 0.0f, 1.0f}, radians));
                hatch.turned = wanted;
            }

            void MoveHatches(Scene& scene, Entity lift, bool open, float deltaSeconds) {
                scene.ForEachChild(lift, [&](Entity child) {
                    auto* hatch = scene.TryGet<LiftHatchComponent>(child);
                    if (!hatch) {
                        return;
                    }
                    const float target = open ? hatch->angle : 0.0f;
                    if (hatch->turned != target) {
                        const float step = std::abs(hatch->angle) * deltaSeconds / std::max(hatch->duration, 0.1f);
                        Turn(scene, child, *hatch, hatch->turned + std::clamp(target - hatch->turned, -step, step));
                    }
                    // Solide seulement une fois ouverte : en tournant, elle bousculerait ceux qui attendent dessous.
                    if (auto* collider = scene.TryGet<ColliderComponent>(child)) {
                        collider->enabled = open && hatch->turned == target;
                    }
                });
            }
        }

        Prompt GetPrompt(const Scene& scene, Entity character) {
            return character != NullEntity && scene.IsValid(character) ? Find(scene, character).prompt : Prompt::None;
        }

        void Interact(Simulation& simulation) {
            Scene& scene = simulation.GetScene();
            for (const Entity player : simulation.GetPlayers()) {
                const Call call = Find(scene, player);
                if (call.lift == NullEntity || !simulation.ConsumeInteraction(player)) {
                    continue;
                }
                PlayerStateComponent& state = GetPlayerState(scene, player);
                LiftComponent& lift = scene.Get<LiftComponent>(call.lift);
                switch (call.prompt) {
                    case Prompt::Call:
                    case Prompt::GoDown:
                    case Prompt::GoUp:
                        lift.lowered = !lift.lowered;
                        break;
                    case Prompt::StepOn: AddNotice(state, "Montez sur la plateforme"); break;
                    case Prompt::Locked: AddNotice(state, "Ascenseur bloqué : vaisseau en vol ou pilote aux commandes"); break;
                    case Prompt::None: break;
                }
            }
        }

        void Update(Simulation& simulation, double deltaSeconds) {
            Scene& scene = simulation.GetScene();
            const PhysicsWorld* physics = simulation.GetPhysics();
            const float delta = static_cast<float>(deltaSeconds);
            for (const auto [entity, lift] : scene.GetRegistry().view<LiftComponent>().each()) {
                // Un pilote s'assoit, ou le vaisseau quitte le sol : il remonte seul, avec ceux qui sont dessus.
                if (lift.lowered && !MayLower(scene, entity)) {
                    lift.lowered = false;
                }
                const Entity platform = FindPlatform(scene, entity);
                if (platform == NullEntity) {
                    continue;
                }
                float target = 0.0f;
                bool blocked = false;
                if (lift.lowered) {
                    // Le sol n'est cherché que pendant la descente ; arrivée, la plateforme reste où elle est.
                    // Jamais plus bas que déjà trouvé : elle suivrait une caisse qu'elle enfonce.
                    if (!lift.arrived && physics) {
                        const float stop = FindStop(scene, *physics, entity, lift);
                        lift.bottom = lift.bottom < 0.0f ? stop : std::min(lift.bottom, stop);
                    }
                    target = lift.arrived || !physics ? lift.drop : lift.bottom;
                    blocked = target > lift.drop && IsBlocked(scene, entity, lift);
                    if (blocked) {
                        target = lift.drop;
                        lift.velocity = 0.0f;
                    }
                } else {
                    lift.bottom = -1.0f;
                }
                if (lift.drop != target) {
                    const float left = target - lift.drop;
                    const float limit = std::min(std::max(lift.speed, 0.1f), std::sqrt(2.0f * Acceleration * std::abs(left)));
                    const float wanted = std::copysign(limit, left);
                    const float change = Acceleration * delta;
                    lift.velocity = std::abs(wanted) < std::abs(lift.velocity) && wanted * lift.velocity > 0.0f
                                        ? wanted // freinage avant l'arrivée
                                        : std::clamp(wanted, lift.velocity - change, lift.velocity + change);
                    const float step = lift.velocity * delta;
                    const bool arrives = std::abs(left) < 1.0e-3f || (step * left > 0.0f && std::abs(step) >= std::abs(left));
                    Place(scene, entity, platform, lift, arrives ? target : std::max(0.0f, lift.drop + step));
                }
                if (lift.drop == target) {
                    lift.velocity = 0.0f;
                }
                lift.arrived = lift.lowered && lift.drop == target && !blocked;
                MoveHatches(scene, entity, lift.lowered || lift.drop > 0.0f, delta);
            }
        }

        void Reset(Scene& scene) {
            for (const auto [entity, lift] : scene.GetRegistry().view<LiftComponent>().each()) {
                if (const Entity platform = FindPlatform(scene, entity); platform != NullEntity) {
                    Place(scene, entity, platform, lift, 0.0f);
                }
                lift.lowered = false;
                lift.arrived = false;
                lift.bottom = -1.0f;
                lift.velocity = 0.0f;
                scene.ForEachChild(entity, [&](Entity child) {
                    if (auto* hatch = scene.TryGet<LiftHatchComponent>(child)) {
                        Turn(scene, child, *hatch, 0.0f);
                        if (auto* collider = scene.TryGet<ColliderComponent>(child)) {
                            collider->enabled = true;
                        }
                    }
                });
            }
        }
    }
}
