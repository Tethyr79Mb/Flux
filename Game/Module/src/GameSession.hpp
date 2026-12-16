#pragma once

#include <string_view>

namespace Flux {
    class Engine;
}

// Partie solo depuis le menu principal (scenes/Menu.scene.json) : boutons « Continuer la partie » (la sauvegarde la
// plus récente, automatique ou rapide) et « Nouvelle partie » (fonctions C++ des interfaces), et sauvegarde
// automatique à chaque changement des crédits du joueur (mission accomplie, achat, remorquage).
namespace Game {
    inline constexpr std::string_view AutoSlot = "auto";
    inline constexpr std::string_view NewGameScene = "scenes/Partie.scene.json";

    void RegisterGameSession(Flux::Engine& engine);
    void UnregisterGameSession(Flux::Engine& engine);
}
