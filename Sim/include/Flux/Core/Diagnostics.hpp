#pragma once

#include "Flux/SimExport.hpp"

#include <filesystem>
#include <string>

namespace Flux {
    struct DiagnosticsDesc
    {
        std::string program; // début du nom des fichiers : « Ars Solaris »
        std::string version; // notée en tête du journal et des rapports
        bool showMessage = false; // après un plantage, une boîte dit où est le rapport (pas pour un serveur)
        std::filesystem::path directory; // vide : « Journaux », à côté de l'exe
    };

    // Traces laissées par un programme (jeu, éditeur, serveur), à demander en tout début de main() :
    // - <programme>.log : le journal (Log), écrit au fur et à mesure ; celui du lancement précédent reste dans
    //   <programme>.precedent.log ;
    // - <programme>-plantage-<date>.txt : si le programme plante, l'erreur, la pile des appels et la fin du journal ;
    //   sous Windows, le .dmp du même nom s'ouvre dans Visual Studio à l'endroit du plantage.
    // Sous un débogueur, c'est lui qui prend le plantage, comme avant. Ne sont pas vus : une mémoire que Windows juge
    // corrompue et un processus tué de l'extérieur (ils finissent sans prévenir le programme).
    FLUX_SIM_API void StartDiagnostics(const DiagnosticsDesc& desc);
}
