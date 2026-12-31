#pragma once

#include <memory>

namespace Flux {
    class Engine;
}

// Affichages du jeu sur le client, d'après l'état de sa simulation (GameSim.hpp) : destinations du warp, missions,
// verrou des armes. Chacun lit l'état à chaque image ; il ne change la simulation que par les fonctions de GameSim
// (accepter une mission...).
namespace Game {
    void RegisterNavigationHud(Flux::Engine& engine);
    void UnregisterNavigationHud(Flux::Engine& engine);
    // Aussi les missions en cours dans la sauvegarde rapide.
    void RegisterMissionsHud(Flux::Engine& engine);
    void UnregisterMissionsHud(Flux::Engine& engine);
    // Bas (y, pixels) de la liste des objectifs à gauche de l'écran : une autre ligne peut se placer dessous.
    float GetMissionListBottom(Flux::Engine& engine);
    // Fenêtres du menu du jeu (GameMenu.cpp) : missions du joueur (MissionLog.cpp), feuille du personnage
    // (Player/CharacterSheet.cpp). Rendent leur état ouvert, que le menu change et que leur croix met à faux.
    std::shared_ptr<bool> RegisterCharacterSheet(Flux::Engine& engine);
    void UnregisterCharacterSheet(Flux::Engine& engine);
    std::shared_ptr<bool> RegisterMissionLog(Flux::Engine& engine);
    void UnregisterMissionLog(Flux::Engine& engine);
    // Souffle du personnage à pied.
    void RegisterAttributesHud(Flux::Engine& engine);
    void UnregisterAttributesHud(Flux::Engine& engine);
    // Le verrou est sur le personnage du joueur (PilotWeaponsComponent).
    void RegisterPlayerWeaponsHud(Flux::Engine& engine);
    void UnregisterPlayerWeaponsHud(Flux::Engine& engine);
    // Son des coups de feu à pied, et recul de la vue du joueur.
    void RegisterGunshots(Flux::Engine& engine);
    void UnregisterGunshots(Flux::Engine& engine);
    void RegisterLiftHud(Flux::Engine& engine);
    void UnregisterLiftHud(Flux::Engine& engine);
    // Fenêtre du terminal de service (réparer, réarmer, améliorer).
    void RegisterTerminalHud(Flux::Engine& engine);
    void UnregisterTerminalHud(Flux::Engine& engine);
}
