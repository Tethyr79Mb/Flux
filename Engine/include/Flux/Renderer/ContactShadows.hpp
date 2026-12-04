#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace Flux {
    // Ombres de contact du soleil (réglage du joueur et de l'éditeur) : ombres fines là où un objet touche une surface,
    // que les cartes d'ombres ne voient pas. Haute : 16 pas par pixel (configuration recommandée) ; Moyenne : 8 pas
    // (configuration minimum). Sans effet avec les ombres en ray tracing, qui voient déjà ces contacts.
    enum class ContactShadowQuality : std::uint8_t { Off, Medium, High };
    constexpr ContactShadowQuality DefaultContactShadowQuality = ContactShadowQuality::High;
    constexpr std::size_t ContactShadowQualityCount = 3;
    // Dans l'ordre de l'énumération : nom dans les fichiers de réglages, nom à l'écran.
    constexpr std::array<std::string_view, ContactShadowQualityCount> ContactShadowQualityKeys{"off", "medium", "high"};
    constexpr std::array<std::string_view, ContactShadowQualityCount> ContactShadowQualityLabels{"Désactivées", "Moyenne",
                                                                                                 "Haute"};
}
