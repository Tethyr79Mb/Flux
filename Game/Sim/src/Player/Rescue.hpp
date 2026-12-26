#pragma once

#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>
#include <span>

namespace Flux {
    class Simulation;
}

// Vaisseau d'un joueur tombé à 0 point de vie : pas de fin de partie, il est remorqué jusqu'à un quai de station,
// réparé, et le joueur paie le remorquage ; sa mission en cours est perdue.
namespace Game::Rescue {
    inline constexpr std::int32_t TowFee = 2000; // crédits, pris sans passer sous 0

    // Après les dégâts du pas (Weapons::ApplyHits, `wrecked`) : pour chaque vaisseau, le quai qu'il avait réservé,
    // sinon le quai libre le plus proche ; sans quai, réparé sur place.
    void Tow(Flux::Simulation& simulation, std::span<const Flux::Entity> wrecked);
}
