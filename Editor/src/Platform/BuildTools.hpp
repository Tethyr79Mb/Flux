#pragma once

#include <filesystem>
#include <string>
#include <string_view>

// Outils de développement lancés depuis l'éditeur (Windows) : compiler le module du jeu, ouvrir un fichier source dans
// Visual Studio. Le dossier de build et CMake sont ceux qui ont compilé l'éditeur (connus à sa compilation).
namespace FluxEditor::BuildTools {
    struct BuildResult
    {
        bool ok = false;
        std::string output; // sortie de la compilation (ou la raison de l'échec du lancement)
    };

    // Compile une cible du build de l'éditeur dans l'environnement de Visual Studio (vcvars64, trouvé par vswhere), sans
    // fenêtre. Bloque jusqu'à la fin : à appeler hors du fil principal.
    BuildResult BuildTarget(std::string_view target);

    // Ouvre file dans Visual Studio (l'instance déjà ouverte s'il y en a une), à la ligne line (1 : début) ; sinon avec
    // le programme associé au fichier. false si rien n'a pu être lancé.
    bool OpenInVisualStudio(const std::filesystem::path& file, int line);

    // Dossier des sources du dépôt (celui qui a compilé l'éditeur).
    std::filesystem::path GetSourceDirectory();
}
