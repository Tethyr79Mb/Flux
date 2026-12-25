#pragma once

#include <filesystem>
#include <string>

namespace Flux::Platform {
    struct CrashHandlerDesc
    {
        std::filesystem::path reportPrefix; // chemin des rapports sans la date ni l'extension
        std::filesystem::path logFile;      // sa fin est copiée dans le rapport ; vide : sans journal
        std::string title;                  // programme et version
        bool showMessage = false;
    };

    // Prend les plantages de tout le processus. Une fois : les appels suivants ne changent rien.
    void InstallCrashHandler(const CrashHandlerDesc& desc);
}
