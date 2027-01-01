// À pied près d'un ascenseur : ce que fera Interagir (Lift.hpp).
#include "Hud.hpp"

#include "HudBar.hpp"
#include "Ship/Lift.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/UI/DrawList.hpp>

#include <string_view>

namespace Game {
    using namespace Flux;

    namespace {
        constexpr const char* HudSystem = "Ascenseurs : affichage";

        std::string_view GetText(Lifts::Prompt prompt) {
            switch (prompt) {
                case Lifts::Prompt::Call: return "F : appeler l'ascenseur";
                case Lifts::Prompt::StepOn: return "Montez sur la plateforme";
                case Lifts::Prompt::GoDown: return "F : descendre";
                case Lifts::Prompt::GoUp: return "F : monter";
                case Lifts::Prompt::Locked: return "Ascenseur bloqué : vaisseau en vol ou pilote aux commandes";
                case Lifts::Prompt::None: break;
            }
            return {};
        }

        void Draw(Engine& engine) {
            const std::string_view text = GetText(Lifts::GetPrompt(engine.GetScene(), engine.GetPlayer()));
            if (text.empty()) {
                return;
            }
            DrawPrompt(engine.GetRenderer().GetOverlay(), engine.GetHudView(), text);
        }
    }

    void RegisterLiftHud(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem, [](Engine& e, double) { Draw(e); });
    }

    void UnregisterLiftHud(Engine& engine) {
        engine.RemoveGameSystem(HudSystem);
    }
}
