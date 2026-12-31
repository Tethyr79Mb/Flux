#include "Player/Appearance.hpp"

#include <Flux/Assets/Model.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>

namespace Game {
    void RegisterFaceZone(Flux::ComponentRegistry& registry) {
        registry.Register<FaceZoneComponent>("faceZone", "Zone du visage")
            .Field("window", "Fenêtre", &FaceZoneComponent::window)
            .Field("radius", "Rayon (m)", &FaceZoneComponent::radius, {.speed = 0.001, .min = 0.001, .max = 1.0, .decimals = 3});
    }

    namespace Appearance {
        std::string Sanitize(std::string_view text) {
            Flux::MorphWeights weights = Flux::ParseMorphWeights(text);
            std::erase_if(weights, [](const auto& weight) {
                return weight.first.empty() || weight.first.size() > MaxNameLength || !std::isfinite(weight.second);
            });
            if (weights.size() > MaxShapes) {
                weights.resize(MaxShapes);
            }
            for (auto& weight : weights) {
                weight.second = std::clamp(weight.second, MinWeight, MaxWeight);
            }
            return Flux::SerializeMorphWeights(weights);
        }

        bool Apply(Flux::Scene& scene, Flux::Entity character, std::string_view text) {
            auto* model = scene.IsValid(character) ? scene.TryGet<Flux::ModelComponent>(character) : nullptr;
            if (!model) {
                return false;
            }
            model->morphs = Sanitize(text);
            return true;
        }
    }
}
