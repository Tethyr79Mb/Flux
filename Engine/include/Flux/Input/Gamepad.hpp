#pragma once

#include "Flux/Export.hpp"
#include "Flux/Math/Vector2.hpp"

#include <cstdint>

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

    class FLUX_API Gamepad {
        public:
        // Lit la manette et met input à jour ; sans focus (ou sans manette), tout est relâché.
        void Update(Input& input, bool focused);
        bool IsConnected() const { return m_slot >= 0; }

        // Écrit une lecture dans input : zone morte et courbe, boutons en touches (les tests s'en servent sans manette).
        static void Apply(const GamepadReading& reading, Input& input);
        // Zone morte ronde (pas une par axe : les diagonales restent droites), puis 0 à 1 de son bord au bout de la
        // course ; exponent > 1 adoucit le centre (visée fine) sans réduire le bout.
        static Math::Vector2f ShapeStick(Math::Vector2f raw, float deadZone, float exponent);
        static float ShapeTrigger(float raw);

        private:
        // Plateforme : lit la manette de cet emplacement (0 à 3) ; faux si aucune n'y est branchée.
        static bool Read(int slot, GamepadReading& reading);

        int m_slot = -1;        // emplacement de la manette suivie, -1 sans manette
        int m_nextSearch = 0;   // emplacement à essayer à la prochaine recherche
        int m_searchDelay = 0;  // images avant cette recherche
    };
}
