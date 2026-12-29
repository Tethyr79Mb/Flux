#include "LocalPlayerCommand.hpp"

#include "Flux/Input/InputActions.hpp"

#include <algorithm>

namespace Flux {
    PlayerCommand SampleLocalCommand(const Input& input, const InputActions& actions, bool keyboardFree, const LocalView& view,
                                     const WalkActions& walk, std::uint64_t step, InjectedCommand* injected) {
        PlayerCommand command;
        command.step = step;
        if (keyboardFree) {
            actions.ReadKeys(input, command, view.mouseFree);
        }
        const bool injecting = injected && injected->steps > 0;
        if (injecting) {
            command.held |= injected->held;
            if (injected->first) {
                command.pressed |= injected->held | injected->pressed;
                injected->first = false;
            }
            --injected->steps;
        }
        // Stick gauche de la manette : marche à pied, poussée et glissement aux commandes, comme ZQSD mais progressif.
        const Math::Vector2f stick = keyboardFree ? input.GetGamepad().leftStick : Math::Vector2f{};
        const float forward = std::clamp(command.GetAxis(walk.forward, walk.back) + stick.y, -1.0f, 1.0f);
        const float right = std::clamp(command.GetAxis(walk.right, walk.left) + stick.x, -1.0f, 1.0f);
        command.move = view.walkForward * forward + view.walkRight * right;
        command.thrust = stick.y;
        command.strafe = stick.x;
        const bool steered = injecting && injected->steer;
        command.stickYaw = steered ? injected->stickYaw : view.stickYaw;
        command.stickPitch = steered ? injected->stickPitch : view.stickPitch;
        command.viewPosition = view.position;
        command.viewForward = view.forward;
        return command;
    }
}
