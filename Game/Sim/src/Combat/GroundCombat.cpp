#include "Combat/GroundCombat.hpp"

#include "Combat/HandWeapons.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Animation/AnimationLibrary.hpp>
#include <Flux/Animation/Animator.hpp>
#include <Flux/Core/Simulation.hpp>
#include <Flux/Physics/PhysicsWorld.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Projectiles.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr float ChestHeight = 1.3f;  // m au-dessus des pieds : d'où part le coup du pillard
        constexpr float TargetHeight = 1.1f; // m : où il vise le joueur (le buste)
        constexpr float MuzzleAhead = 0.5f;  // m devant lui : le coup ne naît pas dans sa capsule

        // Points de vie du joueur au pas précédent et temps depuis le dernier coup reçu, le temps du jeu.
        struct PlayerVitalsComponent
        {
            float health = 0.0f;
            float sinceHit = 0.0f;
        };

        bool IsOnFoot(const Scene& scene, Entity player) {
            const auto* character = scene.TryGet<CharacterComponent>(player);
            const auto* health = scene.TryGet<HealthComponent>(player);
            return character && character->seat == NullEntity && (!health || health->health > 0.0f);
        }

        void UpdatePlayerHealth(Simulation& simulation, float deltaSeconds) {
            Scene& scene = simulation.GetScene();
            entt::registry& registry = scene.GetRegistry();
            for (const Entity player : simulation.GetPlayers()) {
                if (!scene.IsValid(player)) {
                    continue;
                }
                HealthComponent* health = registry.try_get<HealthComponent>(player);
                if (!health) {
                    health = &registry.emplace<HealthComponent>(
                        player, HealthComponent{.health = GroundCombat::PlayerHealth, .maxHealth = GroundCombat::PlayerHealth});
                }
                PlayerVitalsComponent& vitals = registry.get_or_emplace<PlayerVitalsComponent>(player, health->health, 0.0f);
                vitals.sinceHit = health->health < vitals.health ? 0.0f : vitals.sinceHit + deltaSeconds;
                const float max = GetMaxHealth(*health);
                if (vitals.sinceHit >= GroundCombat::RegenDelay && health->health > 0.0f && health->health < max) {
                    health->health = std::min(health->health + GroundCombat::RegenRate * deltaSeconds, max);
                }
                vitals.health = health->health;
            }
        }

        // Joueur à pied le plus proche à moins de range mètres, NullEntity sinon.
        Entity FindPrey(const Simulation& simulation, const Math::WorldPosition& from, float range) {
            const Scene& scene = simulation.GetScene();
            Entity best = NullEntity;
            double bestDistance = static_cast<double>(range);
            for (const Entity player : simulation.GetPlayers()) {
                if (!scene.IsValid(player) || !IsOnFoot(scene, player)) {
                    continue;
                }
                const double distance = Math::Length(Math::Delta(from, scene.GetWorldPosition(player)));
                if (distance <= bestDistance) {
                    best = player;
                    bestDistance = distance;
                }
            }
            return best;
        }

        // Tirage pseudo-aléatoire dans [-1, 1], propre à chaque pillard (pas de hasard global : le serveur et les
        // tests rejouent les mêmes coups).
        float NextNoise(std::uint32_t& state) {
            state = state * 1664525u + 1013904223u;
            return static_cast<float>(state >> 8) / static_cast<float>(1u << 23) - 1.0f;
        }

        // Un coup de la poitrine du pillard vers le buste de sa cible, un peu écarté ; faux si la cible est sur lui.
        bool Shoot(Simulation& simulation, Entity entity, RaiderComponent& raider, const Math::WorldPosition& position) {
            const Scene& scene = simulation.GetScene();
            const PhysicsWorld* physics = simulation.GetPhysics();
            const Math::Vector3f up = physics ? physics->GetUp(scene, entity) : Math::Vector3f{0.0f, 1.0f, 0.0f};
            const Math::Vector3f targetUp = physics ? physics->GetUp(scene, raider.target) : up;
            Math::WorldPosition aim = scene.GetWorldPosition(raider.target);
            aim += Math::Vector3d(targetUp * TargetHeight);
            Math::WorldPosition origin = position;
            origin += Math::Vector3d(up * ChestHeight);
            const Math::Vector3f toAim(Math::Delta(origin, aim));
            if (Math::Length(toAim) < 1.0e-3f) {
                return false;
            }
            Math::Vector3f direction = Math::Normalize(toAim);
            origin += Math::Vector3d(direction * MuzzleAhead);
            // Écart : une petite déviation dans le plan perpendiculaire au tir.
            Math::Vector3f side = Math::Cross(direction, up);
            side = Math::Length(side) > 1.0e-4f ? Math::Normalize(side) : Math::Vector3f{1.0f, 0.0f, 0.0f};
            const Math::Vector3f lift = Math::Cross(side, direction);
            const float spread = std::tan(raider.spread * std::numbers::pi_v<float> / 180.0f);
            direction = Math::Normalize(direction + side * (NextNoise(raider.noise) * spread) + lift * (NextNoise(raider.noise) * spread));
            Projectile projectile;
            projectile.position = origin;
            projectile.velocity = direction * raider.projectileSpeed;
            projectile.life = raider.fireRange * 1.5f / raider.projectileSpeed;
            projectile.damage = raider.damage;
            projectile.color = raider.color;
            projectile.ship = entity; // ne se touche pas lui-même
            simulation.GetProjectiles().push_back(projectile);
            raider.cooldown = raider.fireRate > 0.0f ? 1.0f / raider.fireRate : 1.0f;
            ++raider.unheardShots;
            return true;
        }
    }

    void RegisterGroundCombat(ComponentRegistry& registry) {
        registry.Register<RaiderComponent>("raider", "Pillard (IA à pied)")
            .Field("sightRange", "Vue (m)", &RaiderComponent::sightRange, {.speed = 1.0, .min = 1.0, .max = 1000.0, .decimals = 0})
            .Field("fireRange", "Portée de tir (m)", &RaiderComponent::fireRange, {.speed = 1.0, .min = 1.0, .max = 1000.0, .decimals = 0})
            .Field("keepDistance", "Distance gardée (m)", &RaiderComponent::keepDistance, {.speed = 0.5, .min = 0.0, .max = 500.0, .decimals = 1})
            .Field("fireRate", "Cadence (coups/s)", &RaiderComponent::fireRate, {.speed = 0.05, .min = 0.05, .max = 20.0, .decimals = 2})
            .Field("damage", "Dégâts", &RaiderComponent::damage, {.speed = 0.1, .min = 0.0, .max = 1.0e4, .decimals = 1})
            .Field("projectileSpeed", "Vitesse des projectiles (m/s)", &RaiderComponent::projectileSpeed,
                   {.speed = 5.0, .min = 10.0, .max = 1.0e4, .decimals = 0})
            .Field("spread", "Écart des coups (°)", &RaiderComponent::spread, {.speed = 0.1, .min = 0.0, .max = 45.0, .decimals = 1})
            .Field("color", "Couleur des traçantes", &RaiderComponent::color, {.alpha = false})
            .Asset("sound", "Coup de feu", &RaiderComponent::sound, AssetType::Sound);
    }

    namespace GroundCombat {
        void Move(Simulation& simulation, double deltaSeconds) {
            UpdatePlayerHealth(simulation, static_cast<float>(deltaSeconds));
            Scene& scene = simulation.GetScene();
            for (const auto [entity, raider, character] : scene.GetRegistry().view<RaiderComponent, const CharacterComponent>().each()) {
                if (character.player || character.seat != NullEntity) {
                    continue; // repris par un joueur dans l'éditeur, ou assis : pas mené
                }
                const Math::WorldPosition position = scene.GetWorldPosition(entity);
                raider.target = FindPrey(simulation, position, raider.sightRange);
                if (raider.target == NullEntity) {
                    continue; // personne en vue : il attend (sans commande, il s'arrête)
                }
                const Math::Vector3f toTarget(Math::Delta(position, scene.GetWorldPosition(raider.target)));
                const float distance = Math::Length(toTarget);
                CharacterInput input{.face = toTarget};
                if (distance > raider.keepDistance && distance > 1.0e-3f) {
                    input.move = toTarget / distance;
                    input.run = distance > raider.fireRange; // court pour arriver à portée, marche en tirant
                }
                simulation.AddCharacterInput(entity, input);
            }
        }

        void Fire(Simulation& simulation, double deltaSeconds) {
            Scene& scene = simulation.GetScene();
            const float delta = static_cast<float>(deltaSeconds);
            for (const auto [entity, raider] : scene.GetRegistry().view<RaiderComponent>().each()) {
                raider.cooldown = std::max(raider.cooldown - delta, 0.0f);
                const bool hasTarget = raider.target != NullEntity && scene.IsValid(raider.target) && IsOnFoot(scene, raider.target);
                const Math::WorldPosition position = scene.GetWorldPosition(entity);
                const bool inRange = hasTarget
                                     && Math::Length(Math::Delta(position, scene.GetWorldPosition(raider.target))) <= raider.fireRange;
                const bool fired = inRange && raider.cooldown <= 0.0f && Shoot(simulation, entity, raider, position);
                // Le graphe du personnage (s'il déclare ces paramètres) : arme tenue, visée à portée, coup tiré.
                if (auto* animator = scene.TryGet<AnimatorComponent>(entity)) {
                    if (const AnimationGraph* graph = simulation.GetAnimations().GetGraph(animator->graph)) {
                        Animator::SetParameter(*animator, *graph, HandWeapons::ArmedParameter, 1.0f);
                        Animator::SetParameter(*animator, *graph, HandWeapons::AimingParameter, inRange ? 1.0f : 0.0f);
                        Animator::SetParameter(*animator, *graph, HandWeapons::FireParameter, fired ? 1.0f : 0.0f);
                    }
                }
            }
        }

        void Reset(Scene& scene) {
            auto& registry = scene.GetRegistry();
            for (const auto [entity, raider] : registry.view<RaiderComponent>().each()) {
                raider.cooldown = 0.0f;
                raider.unheardShots = 0;
                raider.target = NullEntity;
            }
            registry.clear<PlayerVitalsComponent>();
        }
    }
}
