#pragma once

#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>
#include <expected>
#include <string>

namespace Flux {
    class ComponentRegistry;
    class Scene;
    class Simulation;
}

// Terminal de service d'une station : le joueur y dépense ses crédits pour le vaisseau garé à côté (réparer, réarmer
// les missiles, blindage et canons améliorés). F près du terminal ouvre sa fenêtre (affichée par le client).
namespace Game {
    struct TerminalComponent
    {
        float reach = 2.5f;            // m, du joueur au terminal pour l'utiliser
        float shipRange = 150.0f;      // m, du terminal au vaisseau servi
        std::int32_t repairPrice = 5;  // crédits par point de vie
        std::int32_t missilePrice = 250;
        std::int32_t armorPrice = 6000; // premier niveau ; le suivant coûte le double, puis le triple
        std::int32_t gunsPrice = 8000;
    };

    // Améliorations achetées pour un vaisseau (niveaux), enregistrées avec lui.
    struct ShipUpgradesComponent
    {
        std::int32_t armor = 0;
        std::int32_t guns = 0;
    };

    // Enregistre TerminalComponent (« terminal ») et ShipUpgradesComponent (« shipUpgrades »).
    void RegisterTerminal(Flux::ComponentRegistry& registry);

    enum class Upgrade : std::uint8_t { Armor, Guns };

    namespace Terminals {
        inline constexpr std::int32_t MaxLevel = 3;
        inline constexpr float ArmorStep = 100.0f; // points de vie max en plus par niveau
        inline constexpr float GunsStep = 0.2f;    // dégâts des armes du vaisseau : +20 % du départ par niveau

        // Étape Interaction, pour chaque joueur à pied : Interagir près d'un terminal ouvre ou ferme sa fenêtre.
        void Interact(Flux::Simulation& simulation);
        // Terminal à portée du personnage (le plus proche), NullEntity sinon.
        Flux::Entity FindTerminal(const Flux::Scene& scene, Flux::Entity player);
        // Vaisseau servi : le plus proche du terminal, à moins de shipRange, qui a des points de vie et des moteurs
        // (pas une station), sans IA de combat. NullEntity sinon.
        Flux::Entity FindShip(const Flux::Scene& scene, Flux::Entity terminal);

        std::int32_t GetRepairCost(const Flux::Scene& scene, Flux::Entity terminal, Flux::Entity ship);
        std::int32_t GetRearmCost(const Flux::Scene& scene, Flux::Entity terminal, Flux::Entity ship);
        std::int32_t GetLevel(const Flux::Scene& scene, Flux::Entity ship, Upgrade upgrade);
        // Prix du niveau suivant ; 0 au niveau maximum.
        std::int32_t GetPrice(const Flux::Scene& scene, Flux::Entity terminal, Flux::Entity ship, Upgrade upgrade);

        // Achats : rien ne change en cas d'échec (pas de vaisseau, rien à faire, crédits insuffisants).
        std::expected<void, std::string> Repair(Flux::Simulation& simulation, Flux::Entity player, Flux::Entity terminal);
        std::expected<void, std::string> Rearm(Flux::Simulation& simulation, Flux::Entity player, Flux::Entity terminal);
        std::expected<void, std::string> Buy(Flux::Simulation& simulation, Flux::Entity player, Flux::Entity terminal, Upgrade upgrade);
    }
}
