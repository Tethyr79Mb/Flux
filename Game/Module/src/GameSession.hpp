#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace Flux {
    class Engine;
}

// Partie solo depuis le menu principal (MainMenu.hpp) : continuer (la sauvegarde la plus récente, automatique ou rapide)
// ou recommencer, aussi en fonctions C++ des interfaces (« Continuer la partie », « Nouvelle partie »), et sauvegarde
// automatique à chaque changement des crédits du joueur (mission accomplie, achat, remorquage).
namespace Game {
    inline constexpr std::string_view AutoSlot = "auto";
    inline constexpr std::string_view NewGameScene = "scenes/Partie.scene.json";
    inline constexpr std::string_view MainMenuScene = "scenes/Menu.scene.json";

    // Sauvegarde que « Continuer » reprendrait ; vide s'il n'y en a pas. Lit le disque : pas à chaque image.
    struct SavedGame
    {
        std::string slot;
        std::string credits; // « 12 500 cr » ; vide pour une sauvegarde d'avant leur ajout
    };
    std::optional<SavedGame> FindSavedGame();
    // Demandés au moteur, faits à la fin de l'image. Sans sauvegarde, continuer commence une partie.
    void ContinueGame(Flux::Engine& engine);
    void StartNewGame(Flux::Engine& engine);

    // Ajoute aussi la fonction « Menu principal » des interfaces (bouton des options) : la partie est sauvegardée avant de
    // quitter la scène, sauf une partie neuve sans progrès quand il y en a déjà une, qu'elle remplacerait. leaveServer : voir
    // RegisterServerConnection ; la partie d'un serveur n'est pas sauvegardée ici.
    void RegisterGameSession(Flux::Engine& engine, std::function<bool(Flux::Engine&)> leaveServer);
    void UnregisterGameSession(Flux::Engine& engine);
}
