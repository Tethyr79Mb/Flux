#include "Ship/Piloting.hpp"

#include <algorithm>

#include <Flux/Core/Log.hpp>
#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Components/Ship.hpp>
#include <Flux/Scene/Scene.hpp>

namespace Game::Piloting {
    using namespace Flux;

    PilotActions DeclareActions(CommandActions& actions) {
        PilotActions ids;
        ids.forward = actions.Declare(CharacterActions::Forward);
        ids.back = actions.Declare(CharacterActions::Back);
        ids.left = actions.Declare(CharacterActions::Left);
        ids.right = actions.Declare(CharacterActions::Right);
        ids.brake = actions.Declare(Brake);
        ids.boost = actions.Declare(Boost);
        ids.travel = actions.Declare(Travel);
        ids.up = actions.Declare(Up);
        ids.down = actions.Declare(Down);
        ids.rollLeft = actions.Declare(RollLeft);
        ids.rollRight = actions.Declare(RollRight);
        ids.level = actions.Declare(Level);
        return ids;
    }

    ShipInput ReadShipInput(const PlayerCommand& command, const PilotActions& actions) {
        ShipInput input;
        // Touches et stick de la manette additionnés, bornés : les deux à fond ne vont pas plus vite qu'un seul.
        const auto axis = [](float keys, float analog) { return std::clamp(keys + analog, -1.0f, 1.0f); };
        input.thrust = axis(command.GetAxis(actions.forward, actions.back), command.thrust);
        input.strafe = axis(command.GetAxis(actions.right, actions.left), command.strafe);
        input.lift = axis(command.GetAxis(actions.up, actions.down), command.lift);
        input.roll = axis(command.GetAxis(actions.rollRight, actions.rollLeft), command.roll);
        input.brake = command.IsDown(actions.brake);
        input.boost = command.IsDown(actions.boost);
        input.travel = command.WasPressed(actions.travel);
        return input;
    }

    void Pilot(Simulation& simulation, const PilotActions& actions) {
        Scene& scene = simulation.GetScene();
        for (const Entity player : simulation.GetPlayers()) {
            if (scene.Get<CharacterComponent>(player).seat == NullEntity) {
                continue;
            }
            const PlayerCommand& command = simulation.GetPlayerCommand(player);
            simulation.SetPilotInput(player, ReadShipInput(command, actions));
            if (command.WasPressed(actions.level)) {
                if (const Entity ship = Ships::GetPilotedShip(scene, player); ship != NullEntity) {
                    ShipComponent& component = scene.Get<ShipComponent>(ship);
                    component.levelAssist = !component.levelAssist;
                    Log::Info("Stabilisation à plat : {}", component.levelAssist ? "oui" : "non");
                }
            }
        }
    }
}
