#include "Player/Attributes.hpp"

#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>

namespace Game::Attributes {
    namespace {
        using namespace Flux;

        void UpdateBreath(AttributesComponent& attributes, CharacterComponent& character, float deltaSeconds) {
            // D'après la vitesse et non la touche : courir contre un mur ne fatigue pas. En l'air, rien ne change :
            // sauter en courant ne repose pas.
            if (character.seat != NullEntity || (character.airTime <= 0.0f && character.groundSpeed <= character.walkSpeed * 1.1f)) {
                attributes.breath += deltaSeconds / RecoverySeconds;
            } else if (character.airTime <= 0.0f) {
                attributes.breath -= deltaSeconds / (RunSeconds * GetFactor(attributes.endurance));
            }
            attributes.breath = std::clamp(attributes.breath, 0.0f, 1.0f);
            character.canRun = attributes.breath > (character.canRun ? 0.0f : RecoveredBreath);
        }
    }

    float GetFactor(float rating) {
        return 1.0f + (std::clamp(rating, Min, Max) - Average) * PerPoint;
    }

    void Register(ComponentRegistry& registry) {
        const FieldOptions Rating{.speed = 0.05, .min = Min, .max = Max, .decimals = 1};
        registry.Register<AttributesComponent>("attributes", "Attributs")
            .Field("strength", "Force", &AttributesComponent::strength, Rating)
            .Replicated()
            .Field("agility", "Agilité", &AttributesComponent::agility, Rating)
            .Replicated()
            .Field("endurance", "Endurance", &AttributesComponent::endurance, Rating)
            .Replicated()
            .Field("breath", "Souffle", &AttributesComponent::breath, {.min = 0.0, .max = 1.0, .hidden = true})
            .Replicated();
    }

    void Update(Simulation& simulation, double deltaSeconds) {
        auto& registry = simulation.GetScene().GetRegistry();
        for (const Entity player : simulation.GetPlayers()) {
            CharacterComponent* character = registry.valid(player) ? registry.try_get<CharacterComponent>(player) : nullptr;
            if (!character) {
                continue; // détruit pendant le pas
            }
            AttributesComponent& attributes = registry.get_or_emplace<AttributesComponent>(player);
            UpdateBreath(attributes, *character, static_cast<float>(deltaSeconds));
            const float agility = GetFactor(attributes.agility);
            character->runFactor = agility;
            character->accelerationFactor = agility;
            // La hauteur d'un saut suit le carré de sa vitesse de départ.
            character->jumpFactor = std::sqrt(GetFactor(attributes.strength));
        }
    }

    void Reset(Scene& scene) {
        for (const auto [entity, character, attributes] : scene.GetRegistry().view<CharacterComponent, AttributesComponent>().each()) {
            character.runFactor = character.accelerationFactor = character.jumpFactor = 1.0f;
            character.canRun = true;
        }
    }
}
