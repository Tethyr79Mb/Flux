#include "Hud.hpp"

#include "Player/Attributes.hpp"
#include "HudBar.hpp"

#include <Flux/Core/Engine.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Scene.hpp>

namespace Game {
    namespace {
        using namespace Flux;

        // Souffle du personnage à pied, seulement quand il est entamé.
        void DrawBreath(Engine& engine, double) {
            const Scene& scene = engine.GetScene();
            const Entity player = engine.GetPlayer();
            if (!scene.IsValid(player)) {
                return;
            }
            const auto* attributes = scene.TryGet<AttributesComponent>(player);
            const auto* character = scene.TryGet<CharacterComponent>(player);
            if (!attributes || !character || character->seat != NullEntity || attributes->breath >= 1.0f) {
                return;
            }
            DrawBottomBar(engine, engine.GetHudView(), "Souffle", attributes->breath, attributes->breath < Attributes::RecoveredBreath);
        }

        constexpr const char* HudSystem = "Attributs : affichage";
    }

    void RegisterAttributesHud(Engine& engine) {
        engine.AddGameSystem(Engine::GameStage::Hud, HudSystem, DrawBreath);
    }

    void UnregisterAttributesHud(Engine& engine) {
        engine.RemoveGameSystem(HudSystem);
    }
}
