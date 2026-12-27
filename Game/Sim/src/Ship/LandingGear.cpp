#include "Ship/LandingGear.hpp"

#include "Navigation/Docking.hpp"
#include "GameSim.hpp"

#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Physics.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/Ships.hpp>

#include <algorithm>
#include <numbers>

namespace Game {
    using namespace Flux;

    void RegisterLandingGear(ComponentRegistry& registry) {
        registry.Register<LandingGearComponent>("landingGear", "Train d'atterrissage")
            .Field("raised", "Rentré", &LandingGearComponent::raised)
            .Replicated()
            .Field("duration", "Durée du mouvement (s)", &LandingGearComponent::duration, {.speed = 0.05, .min = 0.1, .max = 60.0, .decimals = 1});
        registry.Register<LandingGearLeverComponent>("landingGearLever", "Levier du train")
            .Field("angle", "Angle, train rentré (°)", &LandingGearLeverComponent::angle, {.speed = 0.5, .min = -180.0, .max = 180.0, .decimals = 0})
            .Field("turned", "Angle donné", &LandingGearLeverComponent::turned, {.hidden = true});
    }

    namespace LandingGear {
        namespace {
            constexpr double LiftSpeed = 1.0; // m/s, vaisseau posé sur le ventre que le train soulève

            LandingGearComponent* FindGear(Scene& scene, Entity ship) {
                LandingGearComponent* gear = nullptr;
                scene.ForEachChild(ship, [&](Entity child) {
                    if (auto* found = scene.TryGet<LandingGearComponent>(child)) {
                        gear = found;
                    }
                });
                return gear;
            }

            // Amarré, ou conduit à son quai : le train doit être sorti.
            bool IsDocking(const Scene& scene, Entity ship) {
                const auto* pilot = scene.TryGet<AutopilotComponent>(ship);
                return Docking::IsDocked(scene, ship)
                       || (pilot && pilot->stage >= AutopilotStage::Approach && pilot->stage <= AutopilotStage::Descend);
            }

            void TurnLever(Scene& scene, Entity entity, LandingGearLeverComponent& lever, float progress) {
                const float wanted = lever.angle * progress;
                const float radians = (wanted - lever.turned) * std::numbers::pi_v<float> / 180.0f;
                TransformComponent& transform = scene.Get<TransformComponent>(entity);
                transform.rotation = Math::Normalize(transform.rotation * Math::Quaternionf::FromAxisAngle({1.0f, 0.0f, 0.0f}, radians));
                lever.turned = wanted;
            }

            // Pose du modèle, collisions des roues et levier. Les roues comptent dès que le train commence à sortir.
            void Show(Scene& scene, Entity entity, float progress) {
                if (auto* animator = scene.TryGet<AnimatorComponent>(entity)) {
                    animator->position = progress;
                }
                scene.ForEachChild(entity, [&](Entity wheel) {
                    if (auto* collider = scene.TryGet<ColliderComponent>(wheel)) {
                        collider->enabled = progress < 1.0f;
                    }
                });
                if (const Entity ship = scene.GetParent(entity); ship != NullEntity) {
                    scene.ForEachChild(ship, [&](Entity child) {
                        if (auto* lever = scene.TryGet<LandingGearLeverComponent>(child)) {
                            TurnLever(scene, child, *lever, progress);
                        }
                    });
                }
            }

            void Toggle(Scene& scene, Entity player, Entity ship) {
                LandingGearComponent* gear = FindGear(scene, ship);
                if (!gear) {
                    return;
                }
                PlayerStateComponent& state = GetPlayerState(scene, player);
                if (!gear->raised && (scene.Get<ShipComponent>(ship).grounded || IsDocking(scene, ship))) {
                    AddNotice(state, "Train bloqué : vaisseau posé ou à l'amarrage");
                    return;
                }
                gear->raised = !gear->raised;
                AddNotice(state, gear->raised ? "Rentrée du train" : "Sortie du train");
            }
        }

        const LandingGearComponent* Find(const Scene& scene, Entity ship) {
            const LandingGearComponent* gear = nullptr;
            scene.ForEachChild(ship, [&](Entity child) {
                if (const auto* found = scene.TryGet<LandingGearComponent>(child)) {
                    gear = found;
                }
            });
            return gear;
        }

        void Update(Simulation& simulation, InputActionId action, double deltaSeconds) {
            Scene& scene = simulation.GetScene();
            for (const Entity player : simulation.GetPlayers()) {
                if (const Entity ship = Ships::GetPilotedShip(scene, player);
                    ship != NullEntity && simulation.GetPlayerCommand(player).WasPressed(action)) {
                    Toggle(scene, player, ship);
                }
            }
            for (const auto [entity, gear] : scene.GetRegistry().view<LandingGearComponent>().each()) {
                const Entity parent = scene.GetParent(entity);
                const ShipComponent* ship = parent != NullEntity ? scene.TryGet<ShipComponent>(parent) : nullptr;
                if (!ship) {
                    continue;
                }
                const bool docking = IsDocking(scene, parent);
                if (gear.raised && (docking || ship->grounded)) {
                    gear.raised = false;
                    gear.lifting = !docking;
                }
                // Les roues sortent dans le sol : le vaisseau monte jusqu'à ce qu'elles le touchent juste (la physique,
                // qui l'arrête contre le sol, le laisse s'en écarter).
                gear.lifting = gear.lifting && !docking && !ship->autopilot && ship->grounded;
                if (gear.lifting) {
                    TransformComponent& transform = scene.Get<TransformComponent>(parent);
                    transform.position += Math::Vector3d(transform.rotation.Rotate(Math::Vector3f{0.0f, 1.0f, 0.0f})) * (LiftSpeed * deltaSeconds);
                }
            }
            Animate(scene, deltaSeconds);
        }

        void Animate(Scene& scene, double deltaSeconds) {
            for (const auto [entity, gear] : scene.GetRegistry().view<LandingGearComponent>().each()) {
                const float target = gear.raised ? 1.0f : 0.0f;
                if (gear.progress == target) {
                    continue;
                }
                const float step = static_cast<float>(deltaSeconds) / std::max(gear.duration, 0.1f);
                gear.progress = gear.progress < 0.0f     ? target // début du jeu : déjà en place
                                : gear.progress < target ? std::min(target, gear.progress + step)
                                                         : std::max(target, gear.progress - step);
                Show(scene, entity, gear.progress);
            }
        }

        void Reset(Scene& scene) {
            for (const auto [entity, gear] : scene.GetRegistry().view<LandingGearComponent>().each()) {
                Show(scene, entity, 0.0f);
                if (auto* animator = scene.TryGet<AnimatorComponent>(entity)) {
                    animator->position = -1.0f;
                }
                gear.progress = -1.0f;
                gear.lifting = false;
            }
        }
    }
}
