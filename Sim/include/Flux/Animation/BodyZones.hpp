#pragma once

#include "Flux/SimExport.hpp"

#include <cstdint>
#include <string_view>

namespace Flux {
    // Zones du corps d'un personnage, cachées sous les vêtements (ModelComponent::covers). Chaque sommet du corps est
    // dans la zone de ses os (os de Mixamo, préfixe ignoré) : un vêtement qui couvre le buste cache la peau que
    // déplacent les os du buste, au pixel près, sans rien peindre sur le corps.
    namespace BodyZones {
        inline constexpr int Count = 17;

        // Noms des zones, dans l'ordre de leurs bits : ceux à écrire dans ModelComponent::covers.
        FLUX_SIM_API std::string_view Name(int zone);
        // Zone d'un os, d'après son nom (« mixamorig:LeftForeArm » : AvantBrasG) ; -1 : aucune, jamais cachée.
        FLUX_SIM_API int OfBone(std::string_view bone);
        // Bits des zones nommées dans text, séparées par des espaces ou des virgules ; un nom inconnu est ignoré.
        // Sans allocation : lu à chaque image.
        FLUX_SIM_API std::uint32_t Parse(std::string_view text);
    }
}
