#pragma once

#include <cstdint>

namespace Flux {
    // Version du moteur notée dans chaque scène et chaque prefab (champ « engine ») : à incrémenter, une fois par PR,
    // quand un composant enregistré change ses champs sauvegardés (ajout, retrait, conversion). Un moteur plus ancien
    // lit alors ces fichiers avec un avertissement. La compatibilité de GameModule.dll avec le moteur, elle, est
    // vérifiée seule (empreinte des en-têtes publics, Flux/Core/EngineInterfaceId.hpp) : rien à tenir à la main.
    // Ne jamais la baisser : elle suit l'ancien GameModuleApiVersion, déjà écrit dans les scènes.
    inline constexpr std::uint32_t SceneFormatVersion = 139;
}
