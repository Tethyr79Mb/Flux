#pragma once

#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>
#include <string>

namespace Flux {
    class ComponentRegistry;
    class Scene;
}

// Argent du joueur (crédits) : gagné par les missions, dépensé plus tard à la station. Porté par le personnage, il suit
// la scène : la sauvegarde rapide le garde et le serveur l'envoie au client.
namespace Game {
    struct WalletComponent
    {
        std::int32_t credits = 0;
    };

    // Enregistre WalletComponent (« wallet »).
    void RegisterWallet(Flux::ComponentRegistry& registry);

    namespace Wallet {
        // Crédits du personnage, 0 s'il n'a pas de portefeuille.
        std::int32_t GetCredits(const Flux::Scene& scene, Flux::Entity character);
        // Ajoute amount (négatif : retire) sans passer sous 0 ni déborder ; crée le portefeuille au besoin. Rend le
        // nouveau solde.
        std::int32_t Add(Flux::Scene& scene, Flux::Entity character, std::int32_t amount);
        // « 12 500 cr » : milliers séparés par une espace insécable.
        std::string Format(std::int32_t credits);
    }
}
