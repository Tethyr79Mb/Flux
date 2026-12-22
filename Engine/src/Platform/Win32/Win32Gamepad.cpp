#include "Flux/Input/Gamepad.hpp"

#include <windows.h>
#include <Xinput.h>

#include <algorithm>
#include <iterator>

namespace Flux {
    namespace {
        float StickAxis(SHORT value) {
            return std::max(static_cast<float>(value) / 32767.0f, -1.0f); // -32768 donnerait un peu plus que -1
        }
    }

    bool Gamepad::Read(int slot, GamepadReading& reading) {
        XINPUT_STATE state{};
        if (XInputGetState(static_cast<DWORD>(slot), &state) != ERROR_SUCCESS) {
            return false;
        }
        const XINPUT_GAMEPAD& pad = state.Gamepad;
        // Dans l'ordre de Key::GamepadA... (les bits XInput ne le sont pas).
        constexpr WORD Buttons[] = {XINPUT_GAMEPAD_A, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_X, XINPUT_GAMEPAD_Y,
                                    XINPUT_GAMEPAD_LEFT_SHOULDER, XINPUT_GAMEPAD_RIGHT_SHOULDER, XINPUT_GAMEPAD_BACK,
                                    XINPUT_GAMEPAD_START, XINPUT_GAMEPAD_LEFT_THUMB, XINPUT_GAMEPAD_RIGHT_THUMB,
                                    XINPUT_GAMEPAD_DPAD_UP, XINPUT_GAMEPAD_DPAD_DOWN, XINPUT_GAMEPAD_DPAD_LEFT,
                                    XINPUT_GAMEPAD_DPAD_RIGHT};
        reading.buttons = 0;
        for (std::size_t bit = 0; bit < std::size(Buttons); ++bit) {
            if (pad.wButtons & Buttons[bit]) {
                reading.buttons |= static_cast<std::uint16_t>(1u << bit);
            }
        }
        reading.leftStick = {StickAxis(pad.sThumbLX), StickAxis(pad.sThumbLY)};
        reading.rightStick = {StickAxis(pad.sThumbRX), StickAxis(pad.sThumbRY)};
        reading.leftTrigger = static_cast<float>(pad.bLeftTrigger) / 255.0f;
        reading.rightTrigger = static_cast<float>(pad.bRightTrigger) / 255.0f;
        return true;
    }
}
