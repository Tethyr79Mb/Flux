#include "Ship/Terminal.hpp"

#include "Combat/CombatAI.hpp"
#include "GameSim.hpp"
#include "Player/Wallet.hpp"
#include "Combat/Weapons.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>

namespace Game {
    void RegisterTerminal(Flux::ComponentRegistry& registry) {
        using namespace Flux;
        registry.Register<TerminalComponent>("terminal", "Terminal de service")
            .Field("reach", "Portée pour l'utiliser (m)", &TerminalComponent::reach, {.speed = 0.05, .min = 0.5, .max = 20.0, .decimals = 2})
            .Field("shipRange", "Portée du vaisseau servi (m)", &TerminalComponent::shipRange, {.speed = 1.0, .min = 1.0, .max = 5000.0, .decimals = 0})
            .Field("repairPrice", "Réparation (crédits par point de vie)", &TerminalComponent::repairPrice, {.speed = 0.1, .min = 0.0, .max = 1.0e6, .decimals = 0})
            .Field("missilePrice", "Missile (crédits)", &TerminalComponent::missilePrice, {.speed = 1.0, .min = 0.0, .max = 1.0e6, .decimals = 0})
            .Field("armorPrice", "Blindage, niveau 1 (crédits)", &TerminalComponent::armorPrice, {.speed = 10.0, .min = 0.0, .max = 1.0e8, .decimals = 0})
            .Field("gunsPrice", "Canons, niveau 1 (crédits)", &TerminalComponent::gunsPrice, {.speed = 10.0, .min = 0.0, .max = 1.0e8, .decimals = 0});
        registry.Register<ShipUpgradesComponent>("shipUpgrades", "Améliorations du vaisseau")
            .Field("armor", "Blindage (niveau)", &ShipUpgradesComponent::armor, {.speed = 0.05, .min = 0.0, .max = 3.0, .decimals = 0})
            .Field("guns", "Canons (niveau)", &ShipUpgradesComponent::guns, {.speed = 0.05, .min = 0.0, .max = 3.0, .decimals = 0});
    }
}

namespace Game::Terminals {
    using namespace Flux;

    namespace {
        double Distance(const Scene& scene, Entity a, Entity b) {
            return Math::Length(Math::Delta(scene.GetWorldPosition(a), scene.GetWorldPosition(b)));
        }

        // Paie price ; false (et rien de pris) si le joueur n'a pas assez.
        bool Pay(Scene& scene, Entity player, std::int32_t price) {
            if (Wallet::GetCredits(scene, player) < price) {
                return false;
            }
            Wallet::Add(scene, player, -price);
            return true;
        }

        // Vérifications communes aux achats : le terminal, le joueur à portée, le vaisseau servi.
        std::expected<Entity, std::string> FindServedShip(const Scene& scene, Entity player, Entity terminal) {
            if (!scene.IsValid(terminal) || !scene.TryGet<TerminalComponent>(terminal)) {
                return std::unexpected("terminal introuvable");
            }
            if (player == NullEntity || !scene.IsValid(player) || FindTerminal(scene, player) != terminal) {
                return std::unexpected("trop loin du terminal");
            }
            const Entity ship = FindShip(scene, terminal);
            if (ship == NullEntity) {
                return std::unexpected("aucun vaisseau garé près du terminal");
            }
            return ship;
        }

        template <typename F>
        void ForEachWeapon(Scene& scene, Entity ship, F&& function) {
            for (const auto [entity, weapon] : scene.GetRegistry().view<WeaponComponent>().each()) {
                if (scene.GetShip(entity) == ship) {
                    function(weapon);
                }
            }
        }
    }

    void Interact(Simulation& simulation) {
        Scene& scene = simulation.GetScene();
        for (const Entity player : simulation.GetPlayers()) {
            PlayerStateComponent& state = GetPlayerState(scene, player);
            if (scene.Get<CharacterComponent>(player).seat != NullEntity) {
                state.terminal = NullEntity; // assis : Interagir sert au siège
                continue;
            }
            const Entity terminal = FindTerminal(scene, player);
            if (terminal != NullEntity && simulation.ConsumeInteraction(player)) {
                state.terminal = state.terminal == terminal ? NullEntity : terminal;
            } else if (state.terminal != NullEntity && terminal != state.terminal) {
                state.terminal = NullEntity; // parti
            }
        }
    }

    Entity FindTerminal(const Scene& scene, Entity player) {
        if (player == NullEntity || !scene.IsValid(player)) {
            return NullEntity;
        }
        Entity best = NullEntity;
        double bestDistance = 0.0;
        for (const auto [entity, terminal] : scene.GetRegistry().view<const TerminalComponent>().each()) {
            const double distance = Distance(scene, entity, player);
            if (distance <= terminal.reach && (best == NullEntity || distance < bestDistance)) {
                best = entity;
                bestDistance = distance;
            }
        }
        return best;
    }

    Entity FindShip(const Scene& scene, Entity terminal) {
        const auto* component = scene.IsValid(terminal) ? scene.TryGet<TerminalComponent>(terminal) : nullptr;
        if (!component) {
            return NullEntity;
        }
        Entity best = NullEntity;
        double bestDistance = 0.0;
        for (const auto [entity, ship, health] : scene.GetRegistry().view<const ShipComponent, const HealthComponent>().each()) {
            if (ship.maxSpeed <= 0.0f || scene.TryGet<CombatAIComponent>(entity)) {
                continue;
            }
            const double distance = Distance(scene, entity, terminal);
            if (distance <= component->shipRange && (best == NullEntity || distance < bestDistance)) {
                best = entity;
                bestDistance = distance;
            }
        }
        return best;
    }

    std::int32_t GetRepairCost(const Scene& scene, Entity terminal, Entity ship) {
        const auto* component = scene.TryGet<TerminalComponent>(terminal);
        const auto* health = ship != NullEntity ? scene.TryGet<HealthComponent>(ship) : nullptr;
        if (!component || !health) {
            return 0;
        }
        const float missing = std::max(GetMaxHealth(*health) - health->health, 0.0f);
        return static_cast<std::int32_t>(std::ceil(missing)) * std::max(component->repairPrice, 0);
    }

    std::int32_t GetRearmCost(const Scene& scene, Entity terminal, Entity ship) {
        const auto* component = scene.TryGet<TerminalComponent>(terminal);
        if (!component || ship == NullEntity) {
            return 0;
        }
        std::int32_t fired = 0;
        for (const auto [entity, weapon] : scene.GetRegistry().view<const WeaponComponent>().each()) {
            if (weapon.ammo > 0 && scene.GetShip(entity) == ship) {
                fired += std::clamp(weapon.fired, 0, weapon.ammo);
            }
        }
        return fired * std::max(component->missilePrice, 0);
    }

    std::int32_t GetLevel(const Scene& scene, Entity ship, Upgrade upgrade) {
        const auto* upgrades = ship != NullEntity ? scene.TryGet<ShipUpgradesComponent>(ship) : nullptr;
        return upgrades ? (upgrade == Upgrade::Armor ? upgrades->armor : upgrades->guns) : 0;
    }

    std::int32_t GetPrice(const Scene& scene, Entity terminal, Entity ship, Upgrade upgrade) {
        const auto* component = scene.TryGet<TerminalComponent>(terminal);
        const std::int32_t level = GetLevel(scene, ship, upgrade);
        if (!component || level >= MaxLevel) {
            return 0;
        }
        return (level + 1) * std::max(upgrade == Upgrade::Armor ? component->armorPrice : component->gunsPrice, 0);
    }

    std::expected<void, std::string> Repair(Simulation& simulation, Entity player, Entity terminal) {
        Scene& scene = simulation.GetScene();
        const auto ship = FindServedShip(scene, player, terminal);
        if (!ship) {
            return std::unexpected(ship.error());
        }
        const std::int32_t cost = GetRepairCost(scene, terminal, *ship);
        HealthComponent& health = scene.Get<HealthComponent>(*ship);
        if (health.health >= GetMaxHealth(health)) {
            return std::unexpected("le vaisseau est intact");
        }
        if (!Pay(scene, player, cost)) {
            return std::unexpected("crédits insuffisants");
        }
        health.health = GetMaxHealth(health);
        return {};
    }

    std::expected<void, std::string> Rearm(Simulation& simulation, Entity player, Entity terminal) {
        Scene& scene = simulation.GetScene();
        const auto ship = FindServedShip(scene, player, terminal);
        if (!ship) {
            return std::unexpected(ship.error());
        }
        const std::int32_t cost = GetRearmCost(scene, terminal, *ship);
        if (cost <= 0) {
            return std::unexpected("aucun missile à remplacer");
        }
        if (!Pay(scene, player, cost)) {
            return std::unexpected("crédits insuffisants");
        }
        ForEachWeapon(scene, *ship, [](WeaponComponent& weapon) { weapon.fired = 0; });
        return {};
    }

    std::expected<void, std::string> Buy(Simulation& simulation, Entity player, Entity terminal, Upgrade upgrade) {
        Scene& scene = simulation.GetScene();
        const auto ship = FindServedShip(scene, player, terminal);
        if (!ship) {
            return std::unexpected(ship.error());
        }
        const std::int32_t level = GetLevel(scene, *ship, upgrade);
        if (level >= MaxLevel) {
            return std::unexpected("niveau maximum atteint");
        }
        if (!Pay(scene, player, GetPrice(scene, terminal, *ship, upgrade))) {
            return std::unexpected("crédits insuffisants");
        }
        ShipUpgradesComponent& upgrades = scene.GetRegistry().get_or_emplace<ShipUpgradesComponent>(*ship);
        if (upgrade == Upgrade::Armor) {
            HealthComponent& health = scene.Get<HealthComponent>(*ship);
            health.maxHealth = GetMaxHealth(health) + ArmorStep;
            health.health += ArmorStep;
            ++upgrades.armor;
        } else {
            // Dégâts du départ × (1 + niveau × 20 %) : on retire l'ancien facteur avant de mettre le nouveau.
            const float factor = (1.0f + GunsStep * static_cast<float>(level + 1)) / (1.0f + GunsStep * static_cast<float>(level));
            ForEachWeapon(scene, *ship, [factor](WeaponComponent& weapon) { weapon.damage *= factor; });
            ++upgrades.guns;
        }
        Log::Info("Amélioration achetée : {} niveau {}", upgrade == Upgrade::Armor ? "blindage" : "canons", level + 1);
        return {};
    }
}
