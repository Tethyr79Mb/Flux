#include "Flux/Platform/Input.hpp"

#include "Platform/Win32/Win32Utf.hpp"

#include <array>

namespace Flux {
    std::string GetKeyName(Key key) {
        const auto scancode = static_cast<unsigned>(key);
        if (scancode == 0) {
            return {};
        }
        switch (key) {
            case Key::MouseLeft: return "Clic gauche";
            case Key::MouseRight: return "Clic droit";
            case Key::MouseMiddle: return "Clic milieu";
            // Noms de la manette Xbox, comme les écrivent les jeux sur PC.
            case Key::GamepadA: return "Manette A";
            case Key::GamepadB: return "Manette B";
            case Key::GamepadX: return "Manette X";
            case Key::GamepadY: return "Manette Y";
            case Key::GamepadLeftShoulder: return "Manette LB";
            case Key::GamepadRightShoulder: return "Manette RB";
            case Key::GamepadBack: return "Manette Affichage";
            case Key::GamepadStart: return "Manette Menu";
            case Key::GamepadLeftThumb: return "Manette LS (clic)";
            case Key::GamepadRightThumb: return "Manette RS (clic)";
            case Key::GamepadUp: return "Manette haut";
            case Key::GamepadDown: return "Manette bas";
            case Key::GamepadLeft: return "Manette gauche";
            case Key::GamepadRight: return "Manette droite";
            case Key::GamepadLeftTrigger: return "Manette LT";
            case Key::GamepadRightTrigger: return "Manette RT";
            default: break;
        }
        // Scancode dans les bits 16 à 23, bit 24 pour les touches étendues (préfixe 0xE0).
        const LONG param = static_cast<LONG>(((scancode & 0xFFu) << 16) | ((scancode & 0x100u) ? (1u << 24) : 0u));
        std::array<wchar_t, 64> name{};
        const int length = GetKeyNameTextW(param, name.data(), static_cast<int>(name.size()));
        if (length <= 0) {
            return "Touche " + std::to_string(scancode);
        }
        return Win32::ToUtf8({name.data(), static_cast<std::size_t>(length)});
    }
}
