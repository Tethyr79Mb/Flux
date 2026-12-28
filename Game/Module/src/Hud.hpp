#pragma once

namespace Flux {
    class Engine;
}

// Affichages du jeu sur le client, d'après l'état de sa simulation (GameSim.hpp) : destinations du warp, missions,
// verrou des armes. Chacun lit l'état à chaque image ; il ne change la simulation que par les fonctions de GameSim
// (accepter une mission...).
namespace Game {
    void RegisterNavigationHud(Flux::Engine& engine);
    void UnregisterNavigationHud(Flux::Engine& engine);
    // Aussi la mission en cours dans la sauvegarde rapide.
    void RegisterMissionsHud(Flux::Engine& engine);
    void UnregisterMissionsHud(Flux::Engine& engine);
    // Souffle du personnage à pied.
    void RegisterAttributesHud(Flux::Engine& engine);
    void UnregisterAttributesHud(Flux::Engine& engine);
    // Le verrou est sur le personnage du joueur (PilotWeaponsComponent).
    void RegisterPlayerWeaponsHud(Flux::Engine& engine);
    void UnregisterPlayerWeaponsHud(Flux::Engine& engine);
    void RegisterLiftHud(Flux::Engine& engine);
    void UnregisterLiftHud(Flux::Engine& engine);
    // Fenêtre du terminal de service (réparer, réarmer, améliorer).
    void RegisterTerminalHud(Flux::Engine& engine);
    void UnregisterTerminalHud(Flux::Engine& engine);
}
