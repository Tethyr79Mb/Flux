#pragma once

#include <Flux/Scene/Components/Core.hpp>

#include <span>

namespace Flux {
    class Simulation;
}

// Vaisseau d'un joueur tombé à 0 point de vie : pas de fin de partie, il est remorqué jusqu'à un quai de station,
// réparé ; la mission suivie est perdue. Le joueur lui-même tombé à 0 à pied est évacué au point d'apparition (la
// station), soigné ; la mission suivie est perdue aussi. Toujours gratuit : un joueur sans crédits doit pouvoir
// continuer (Bruno, 2026-12-30).
namespace Game::Rescue {
    // Après les dégâts du pas (Weapons::ApplyHits, `wrecked`) : pour chaque vaisseau, le quai qu'il avait réservé,
    // sinon le quai libre le plus proche ; sans quai, réparé sur place.
    // Les personnages de wrecked sont évacués (Evacuate), les autres entités remorquées.
    void Tow(Flux::Simulation& simulation, std::span<const Flux::Entity> wrecked);
    // Personnage d'un joueur : ramené au premier point d'apparition de la scène (SpawnPointComponent), dans le
    // vaisseau ou la station qui le porte, tous ses points de vie rendus ; sans point d'apparition, soigné sur place.
    void Evacuate(Flux::Simulation& simulation, Flux::Entity player);
}
