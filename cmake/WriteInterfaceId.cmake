# Lancé à chaque compilation (cmake -P, voir FluxVersion.cmake) : écrit OUTPUT avec une empreinte des en-têtes publics
# du moteur (Sim, Net, Engine). Le moteur et GameModule.dll la comparent au chargement : une DLL compilée contre
# d'autres en-têtes est refusée au lieu de planter. Réécrit seulement si l'empreinte change.
file(GLOB_RECURSE headers LIST_DIRECTORIES false RELATIVE ${SOURCE_DIR}
        ${SOURCE_DIR}/Sim/include/*.hpp
        ${SOURCE_DIR}/Net/include/*.hpp
        ${SOURCE_DIR}/Engine/include/*.hpp)
list(SORT headers)
set(all "")
foreach(header IN LISTS headers)
    file(SHA256 ${SOURCE_DIR}/${header} hash)
    string(APPEND all "${header}:${hash}\n") # le chemin compte aussi : un en-tête renommé change l'empreinte
endforeach()
string(SHA256 id "${all}")
string(SUBSTRING ${id} 0 16 id)

set(content "// Généré par cmake/WriteInterfaceId.cmake à chaque compilation : ne pas modifier.
#pragma once

#include <cstdint>

namespace Flux {
    // Empreinte des en-têtes publics du moteur avec lesquels ce fichier a été compilé.
    inline constexpr std::uint64_t EngineInterfaceId = 0x${id}ull;
}
")
set(old "")
if(EXISTS ${OUTPUT})
    file(READ ${OUTPUT} old)
endif()
if(NOT old STREQUAL content)
    file(WRITE ${OUTPUT} "${content}")
endif()
