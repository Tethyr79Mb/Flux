#pragma once

#include <string>

// Ce que le joueur garde d'une partie à l'autre, dans Joueur.json à côté de l'exe (pas de comptes pendant le
// développement, Bruno 2026-11-09) : partagé par la connexion au serveur et le menu de création du personnage, chacun
// relit le fichier avant d'y écrire ce qui le regarde.
namespace Game {
    struct PlayerProfile
    {
        std::string name;       // « nom »
        std::string address;    // « serveur » : adresse[:port]
        std::string appearance; // « apparence » : formes du personnage (Appearance.hpp)
        std::string equipment;  // « equipement » : prefab de chaque objet porté, un par ligne (Equipment.hpp)
    };

    // Profil vide au premier lancement, ou si le fichier est illisible (avertissement dans la console).
    PlayerProfile LoadPlayerProfile();
    void SavePlayerProfile(const PlayerProfile& profile);
}
