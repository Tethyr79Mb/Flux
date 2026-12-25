#pragma once

#include <filesystem>
#include <vector>

namespace FluxEditor {
    // État de travail de l'éditeur retrouvé au lancement suivant : onglets de scènes, scène affichée, dossier et
    // présentation de Contenu. Gardé à côté de FluxEditor.exe (hors du dépôt), pour un projet : celui d'un autre projet
    // n'est pas relu. Un fichier disparu entre-temps est oublié sans message.
    struct EditorSession
    {
        std::vector<std::filesystem::path> scenes; // onglets, dans l'ordre (chemins absolus)
        std::filesystem::path activeScene;         // vide : scène de démarrage du projet
        std::filesystem::path contentFolder;       // vide : racine des assets
        bool contentList = false;
        float contentTileWidth = 72.0f;

        // Session gardée pour ce projet (fichier .fluxproject) ; valeurs par défaut sinon (premier lancement, autre
        // projet, fichier abîmé).
        static EditorSession Load(const std::filesystem::path& project);
        void Save(const std::filesystem::path& project) const;
    };
}
