#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Vector2.hpp"

#include <array>
#include <cstdint>
#include <string_view>

// Manette (XInput : Xbox et compatibles), lue à chaque image par la fenêtre (Window::HandleEvents) et écrite dans Input :
// ses boutons comme des touches (Key::GamepadA...), donc réassignables comme elles, ses sticks et gâchettes comme des
// axes (Input::GetGamepad). Une seule manette : la première branchée.
namespace Flux {
    class Input;

    // Manette telle que le pilote la donne, avant la zone morte.
    struct GamepadReading
    {
        std::uint16_t buttons = 0; // bit i : Key::GamepadA + i (jusqu'à Key::GamepadRight)
        Math::Vector2f leftStick;  // -1 à 1, x vers la droite, y vers le haut
        Math::Vector2f rightStick;
        float leftTrigger = 0.0f;  // 0 à 1
        float rightTrigger = 0.0f;
    };

    // Réglages du joueur (onglet Manette des options, Touches.json avec les touches) : les valeurs par défaut sont celles
    // qui vont aux manettes actuelles.
    struct GamepadSettings
    {
        // Zones mortes : un stick lâché ne revient jamais tout à fait au centre (usure, ressort), et sans elles le
        // vaisseau glisserait ou tournerait seul. Plus petites que celles conseillées par Microsoft (24 % et 27 %),
        // pensées pour des manettes de 2005 : 15 % suffit aux manettes actuelles, une manette usée en demande plus.
        float leftDeadZone = 0.15f;
        float rightDeadZone = 0.15f;
        // Courbe du stick droit (manche du vaisseau, vue à pied) : au-delà de 1, petits gestes plus fins au centre,
        // pleine vitesse au bout (GamepadCurves).
        float rightExponent = 1.5f;
        // Stick droit multiplié : au-delà de 1, la pleine vitesse arrive avant le bout de la course ; en deçà, jamais.
        float rightSensitivity = 1.0f;
        bool invertVertical = false; // stick droit vers le haut : nez du vaisseau et vue vers le bas, comme un avion

        bool operator==(const GamepadSettings&) const = default;
    };

    inline constexpr float MaxGamepadDeadZone = 0.4f;
    inline constexpr float MinGamepadSensitivity = 0.5f;
    inline constexpr float MaxGamepadSensitivity = 2.0f;
    // Courbes proposées dans les options (liste déroulante) : exposant et nom.
    inline constexpr std::array<float, 3> GamepadCurves{1.0f, 1.5f, 2.2f};
    inline constexpr std::array<std::string_view, 3> GamepadCurveLabels{"Linéaire", "Douce", "Très douce"};

    class FLUX_API Gamepad {
        public:
        // Lit la manette et met input à jour ; sans focus (ou sans manette), tout est relâché.
        void Update(Input& input, bool focused);
        bool IsConnected() const { return m_slot >= 0; }

        void SetSettings(const GamepadSettings& settings) { m_settings = settings; }
        const GamepadSettings& GetSettings() const { return m_settings; }

        // Écrit une lecture dans input : réglages appliqués, boutons en touches (les tests s'en servent sans manette).
        void Apply(const GamepadReading& reading, Input& input) const;
        // Zone morte ronde (pas une par axe : les diagonales restent droites), puis 0 à 1 de son bord au bout de la
        // course ; exponent > 1 adoucit le centre (visée fine) sans réduire le bout.
        static Math::Vector2f ShapeStick(Math::Vector2f raw, float deadZone, float exponent);
        static float ShapeTrigger(float raw);

        private:
        // Plateforme : lit la manette de cet emplacement (0 à 3) ; faux si aucune n'y est branchée.
        static bool Read(int slot, GamepadReading& reading);

        GamepadSettings m_settings;
        int m_slot = -1;        // emplacement de la manette suivie, -1 sans manette
        int m_nextSearch = 0;   // emplacement à essayer à la prochaine recherche
        int m_searchDelay = 0;  // images avant cette recherche
    };
}
