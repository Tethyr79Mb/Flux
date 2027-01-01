#include "Player/CharacterCreation.hpp"

#include "Player/Appearance.hpp"
#include "Player/PlayerProfile.hpp"

#include <Flux/Assets/Model.hpp>
#include <Flux/Core/Engine.hpp>
#include <Flux/Core/Log.hpp>
#include <Flux/Platform/Window.hpp>
#include <Flux/Renderer/Renderer.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Picking.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace Game {
    namespace {
        using namespace Flux;

        constexpr const char* CreationSystem = "Création du personnage";
        constexpr const char* CreationResetSystem = "Création du personnage : nouvelle scène";
        constexpr const char* RandomFunction = "Personnage aléatoire";
        constexpr const char* ClearFunction = "Réinitialiser le personnage";
        constexpr const char* ValidateFunction = "Valider le personnage";
        constexpr std::string_view ShapePrefix = "Forme : ";
        constexpr const char* SelectionScene = "scenes/Selection.scene.json";

        constexpr float MinDistance = 0.3f;
        constexpr float MaxDistance = 2.5f;
        constexpr float MaxPitch = 1.2f; // radians : pas par-dessus la tête
        constexpr Math::LinearColor ZoneColor{0.55f, 0.8f, 1.0f, 0.35f};
        constexpr Math::LinearColor HoverColor{0.75f, 0.95f, 1.0f, 1.0f};
        constexpr Math::LinearColor OpenColor{1.0f, 0.8f, 0.4f, 0.9f};

        struct CreationState
        {
            Engine* engine = nullptr;
            Entity character = NullEntity; // parent des zones du visage
            bool loaded = false;           // apparence de Joueur.json posée sur le personnage
            std::vector<std::string> bound; // liaisons « Forme : … » posées
            std::string openWindow;
            // Poids lus du texte du modèle, relus seulement quand il change (une lecture par curseur et par image sinon).
            std::string parsedText;
            MorphWeights weights;
            float yaw = 0.0f;
            float pitch = 0.0f;
            float distance = 0.6f;
            std::mt19937 random{std::random_device{}()};
        };

        ModelComponent* GetModel(CreationState& state) {
            Scene& scene = state.engine->GetScene();
            return state.character != NullEntity && scene.IsValid(state.character) ? scene.TryGet<ModelComponent>(state.character)
                                                                                    : nullptr;
        }

        const MorphWeights& GetWeights(CreationState& state, const ModelComponent& model) {
            if (model.morphs != state.parsedText) {
                state.parsedText = model.morphs;
                state.weights = ParseMorphWeights(model.morphs);
            }
            return state.weights;
        }

        void SetWeights(CreationState& state, ModelComponent& model, MorphWeights weights) {
            std::erase_if(weights, [](const auto& weight) { return weight.second == 0.0f; }); // 0 : rien à garder
            model.morphs = SerializeMorphWeights(weights);
            state.parsedText = model.morphs;
            state.weights = std::move(weights);
        }

        void Unbind(Engine& engine, CreationState& state) {
            for (const std::string& name : state.bound) {
                engine.UnbindInterfaceValue(name);
            }
            state.bound.clear();
        }

        // Une liaison par forme du modèle, une fois qu'il est chargé (avant, il n'a pas encore de noms).
        void BindShapes(Engine& engine, const std::shared_ptr<CreationState>& state) {
            if (!state->bound.empty()) {
                return;
            }
            for (std::string& shape : engine.GetMorphNames(state->character)) {
                std::string name = std::string(ShapePrefix) + shape;
                engine.BindInterfaceValue(
                    name,
                    [state, shape] {
                        const ModelComponent* model = GetModel(*state);
                        if (!model) {
                            return 0.0;
                        }
                        const MorphWeights& weights = GetWeights(*state, *model);
                        const auto found = std::ranges::find(weights, shape, &MorphWeights::value_type::first);
                        return found != weights.end() ? static_cast<double>(found->second) : 0.0;
                    },
                    [state, shape](double value) {
                        ModelComponent* model = GetModel(*state);
                        if (!model) {
                            return;
                        }
                        MorphWeights weights = GetWeights(*state, *model);
                        const float weight = std::clamp(static_cast<float>(value), Appearance::MinWeight, Appearance::MaxWeight);
                        if (auto found = std::ranges::find(weights, shape, &MorphWeights::value_type::first); found != weights.end()) {
                            found->second = weight;
                        } else {
                            weights.emplace_back(shape, weight);
                        }
                        SetWeights(*state, *model, std::move(weights));
                    });
                state->bound.push_back(std::move(name));
            }
        }

        void OpenZone(Engine& engine, CreationState& state, const std::string& window) {
            if (window == state.openWindow) {
                return;
            }
            if (!state.openWindow.empty()) {
                engine.SetInterfaceWindowOpen(state.openWindow, false);
            }
            if (!engine.SetInterfaceWindowOpen(window, true)) {
                Log::Warning("Création du personnage : pas de fenêtre « {} » dans l'interface", window);
            }
            state.openWindow = window;
        }

        // Caméra en orbite autour du visage : clic droit glissé pour tourner, molette pour approcher.
        void PlaceCamera(Engine& engine, CreationState& state, const Math::WorldPosition& target) {
            const Input& input = engine.GetWindow().GetInput();
            if (!engine.InterfaceWantsMouse()) {
                if (input.IsMouseButtonDown(MouseButton::Right)) {
                    const Math::Vector2f delta = input.GetMouseDelta();
                    state.yaw -= delta.x * 0.006f;
                    state.pitch = std::clamp(state.pitch - delta.y * 0.006f, -MaxPitch, MaxPitch);
                }
                state.distance = std::clamp(state.distance * std::pow(0.9f, input.GetWheelDelta()), MinDistance, MaxDistance);
            }
            Scene& scene = engine.GetScene();
            // Face au personnage, quelle que soit sa rotation dans la scène (il regarde vers +z dans son repère).
            const Math::Vector3f facing = scene.GetWorldRotation(state.character).Rotate(Math::Vector3f{0.0f, 0.0f, 1.0f});
            Camera& camera = engine.GetCamera();
            camera.yaw = std::atan2(facing.x, facing.z) + state.yaw;
            camera.pitch = state.pitch;
            camera.roll = 0.0f;
            const Math::Vector3f forward = camera.GetForward();
            camera.position = target;
            camera.position += Math::Vector3d(forward * -state.distance);
        }

        void Update(Engine& engine, const std::shared_ptr<CreationState>& shared) {
            CreationState& state = *shared;
            Scene& scene = engine.GetScene();
            auto zones = scene.GetRegistry().view<const FaceZoneComponent>();
            if (zones.begin() == zones.end()) {
                state.character = NullEntity;
                return; // pas dans la scène de création
            }
            const Entity first = *zones.begin();
            state.character = scene.GetParent(first);
            if (state.character == NullEntity || !GetModel(state)) {
                return;
            }
            if (!state.loaded) {
                state.loaded = true;
                Appearance::Apply(scene, state.character, LoadPlayerProfile().appearance);
            }
            BindShapes(engine, shared);

            // Centre des zones : le visage, que la caméra regarde.
            const Math::WorldPosition origin = scene.GetWorldPosition(first);
            Math::Vector3d sum{};
            int count = 0;
            for (const Entity zone : zones) {
                sum += Math::Delta(origin, scene.GetWorldPosition(zone));
                ++count;
            }
            Math::WorldPosition target = origin;
            target += sum * (1.0 / count);
            PlaceCamera(engine, state, target);

            // Zone sous la souris : la plus proche de son centre parmi celles dont la sphère vue à l'écran la contient.
            const Camera& camera = engine.GetCamera();
            const HudView view = engine.GetHudView();
            const ScreenProjection projection(camera, view.min, view.max);
            const Input& input = engine.GetWindow().GetInput();
            const Math::Vector2f mouse = input.GetMousePosition();
            const bool free = !engine.InterfaceWantsMouse();
            UI::DrawList& list = engine.GetRenderer().GetOverlay();
            Entity hovered = NullEntity;
            float best = 1.0f;
            Math::Vector2f hoveredPoint{};
            float hoveredRadius = 0.0f;
            for (const auto [zone, face] : zones.each()) {
                const Math::Vector3d offset = Math::Delta(camera.position, scene.GetWorldPosition(zone));
                const auto point = projection.ToScreen(offset);
                if (!point) {
                    continue;
                }
                const float radius = static_cast<float>(face.radius / projection.PixelsToMeters(1.0, projection.GetDepth(offset)));
                const bool open = face.window == state.openWindow;
                list.AddCircle(*point, 3.0f * view.scale, open ? OpenColor : ZoneColor);
                const Math::Vector2f gap = mouse - *point;
                const float distance = std::hypot(gap.x, gap.y) / std::max(radius, 1.0f);
                if (free && distance < best) {
                    best = distance;
                    hovered = zone;
                    hoveredPoint = *point;
                    hoveredRadius = radius;
                }
            }
            if (hovered == NullEntity) {
                return;
            }
            list.AddCircleOutline(hoveredPoint, hoveredRadius, HoverColor, 2.0f * view.scale);
            const auto* name = scene.TryGet<NameComponent>(hovered);
            if (name && !name->name.empty()) {
                const float size = 18.0f * view.scale;
                list.AddText(hoveredPoint + Math::Vector2f{hoveredRadius + 8.0f, -size * 0.5f}, name->name, size, HoverColor, UI::TextSnap::Free);
            }
            if (input.WasMouseButtonPressed(MouseButton::Left)) {
                OpenZone(engine, state, scene.Get<FaceZoneComponent>(hovered).window);
            }
        }

        void Randomize(CreationState& state) {
            ModelComponent* model = GetModel(state);
            if (!model) {
                return;
            }
            // La plupart des formes près du neutre, quelques-unes marquées : des visages variés mais crédibles.
            std::normal_distribution<float> spread(0.0f, 0.35f);
            MorphWeights weights;
            for (const std::string& name : state.bound) {
                const float weight = std::clamp(spread(state.random), Appearance::MinWeight, Appearance::MaxWeight);
                weights.emplace_back(name.substr(ShapePrefix.size()), weight);
            }
            SetWeights(state, *model, std::move(weights));
        }

        void Validate(Engine& engine, CreationState& state) {
            const ModelComponent* model = GetModel(state);
            if (!model) {
                return;
            }
            PlayerProfile profile = LoadPlayerProfile();
            profile.appearance = Appearance::Sanitize(model->morphs);
            SavePlayerProfile(profile);
            Log::Info("Personnage enregistré dans Joueur.json");
            engine.RequestScene(SelectionScene);
        }
    }

    void RegisterCharacterCreation(Engine& engine) {
        auto state = std::make_shared<CreationState>();
        state->engine = &engine;
        // Avec ou sans personnage joué (la scène de création n'en a pas), après la caméra du moteur.
        engine.AddGameSystem(Engine::GameStage::Frame, CreationSystem, [state](Engine& e, double) { Update(e, state); });
        engine.AddGameSystem(Engine::GameStage::Reset, CreationResetSystem, [state](Engine& e, double) {
            Unbind(e, *state); // les formes d'un autre modèle
            state->character = NullEntity;
            state->loaded = false;
            state->openWindow.clear();
            state->parsedText.clear();
            state->weights.clear();
            state->yaw = state->pitch = 0.0f;
            state->distance = 0.6f;
        });
        engine.RegisterInterfaceFunction(RandomFunction, [state](Engine&) { Randomize(*state); });
        engine.RegisterInterfaceFunction(ClearFunction, [state](Engine&) {
            if (ModelComponent* model = GetModel(*state)) {
                SetWeights(*state, *model, {});
            }
        });
        engine.RegisterInterfaceFunction(ValidateFunction, [state](Engine& e) { Validate(e, *state); });
    }

    void UnregisterCharacterCreation(Engine& engine) {
        engine.RemoveGameSystem(CreationSystem);
        engine.RemoveGameSystem(CreationResetSystem);
        engine.UnregisterInterfaceFunction(RandomFunction);
        engine.UnregisterInterfaceFunction(ClearFunction);
        engine.UnregisterInterfaceFunction(ValidateFunction);
        // Liaisons « Forme : … » : les noms viennent du modèle, on retire toutes celles du jeu qui en ont le préfixe.
        for (const Engine::InterfaceValueInfo& value : engine.GetInterfaceValues()) {
            if (value.name.starts_with(ShapePrefix)) {
                engine.UnbindInterfaceValue(value.name);
            }
        }
    }
}
