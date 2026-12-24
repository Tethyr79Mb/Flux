#pragma once

#include <filesystem>
#include <optional>
#include <string_view>

namespace FluxEditor {
    struct SourceLocation
    {
        std::filesystem::path file;
        int line = 1;
    };

    // Où est écrit le composant enregistré sous key (« model », « warpDrive »...) dans les sources sous root (Sim,
    // Engine, Game) : la définition de sa structure, à défaut la ligne qui l'enregistre. Lit les fichiers à chaque
    // appel (un clic sur « Code ») : rien à tenir à jour quand le code change.
    std::optional<SourceLocation> FindComponentSource(const std::filesystem::path& root, std::string_view key);
}
