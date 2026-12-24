#include "Flux/Input/Gamepad.hpp"

#include "Flux/Platform/Input.hpp"

#include <algorithm>
#include <cmath>

namespace Flux {
    namespace {
        constexpr float TriggerDeadZone = 0.12f;
        // Gâchette enfoncée comme une touche au-delà de la moitié, relâchée en deçà du tiers : pas de rebonds.
        constexpr float TriggerPress = 0.5f;
        constexpr float TriggerRelease = 0.33f;
        constexpr std::uint16_t ButtonCount = static_cast<std::uint16_t>(Key::GamepadRight) - static_cast<std::uint16_t>(Key::GamepadA) + 1;
        // Sans manette, un emplacement essayé toutes les 30 images : XInputGetState sur un emplacement vide peut
        // coûter près d'une milliseconde, à ne pas payer à chaque image.
        constexpr int SearchInterval = 30;
        constexpr int SlotCount = 4;

        void SetTriggerKey(Input& input, Key key, float value) {
            const bool down = input.IsKeyDown(key) ? value > TriggerRelease : value > TriggerPress;
            input.SetKey(static_cast<std::uint16_t>(key), down);
        }
    }

    Math::Vector2f Gamepad::ShapeStick(Math::Vector2f raw, float deadZone, float exponent) {
        const float length = std::hypot(raw.x, raw.y);
        if (!(length > deadZone)) {
            return {}; // aussi pour NaN
        }
        const float shaped = std::pow(std::min((length - deadZone) / (1.0f - deadZone), 1.0f), exponent);
        return raw * (shaped / length);
    }

    float Gamepad::ShapeTrigger(float raw) {
        return raw > TriggerDeadZone ? std::min((raw - TriggerDeadZone) / (1.0f - TriggerDeadZone), 1.0f) : 0.0f;
    }

    void Gamepad::Apply(const GamepadReading& reading, Input& input) const {
        for (std::uint16_t bit = 0; bit < ButtonCount; ++bit) {
            input.SetKey(static_cast<std::uint16_t>(static_cast<std::uint16_t>(Key::GamepadA) + bit), (reading.buttons >> bit) & 1u);
        }
        GamepadAxes axes;
        axes.leftStick = ShapeStick(reading.leftStick, m_settings.leftDeadZone, 1.0f);
        axes.rightStick = ShapeStick(reading.rightStick, m_settings.rightDeadZone, m_settings.rightExponent) * m_settings.rightSensitivity;
        if (const float length = std::hypot(axes.rightStick.x, axes.rightStick.y); length > 1.0f) {
            axes.rightStick = axes.rightStick * (1.0f / length); // sensibilité : la pleine vitesse plus tôt, pas plus
        }
        if (m_settings.invertVertical) {
            axes.rightStick.y = -axes.rightStick.y;
        }
        axes.leftTrigger = ShapeTrigger(reading.leftTrigger);
        axes.rightTrigger = ShapeTrigger(reading.rightTrigger);
        SetTriggerKey(input, Key::GamepadLeftTrigger, axes.leftTrigger);
        SetTriggerKey(input, Key::GamepadRightTrigger, axes.rightTrigger);
        input.SetGamepad(axes);
    }

    void Gamepad::Update(Input& input, bool focused) {
        GamepadReading reading;
        if (m_slot >= 0 && !Read(m_slot, reading)) {
            m_slot = -1; // débranchée : on en cherche une autre
            reading = {};
        }
        if (m_slot < 0 && --m_searchDelay <= 0) {
            m_searchDelay = SearchInterval;
            if (Read(m_nextSearch, reading)) {
                m_slot = m_nextSearch;
            } else {
                reading = {};
            }
            m_nextSearch = (m_nextSearch + 1) % SlotCount;
        }
        if (!focused || m_slot < 0) {
            reading = {}; // un autre programme au premier plan ne pilote pas le vaisseau
        }
        Apply(reading, input);
    }
}
