#include "Player/Equipment.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/Components/Render.hpp>
#include <Flux/Scene/Scene.hpp>
#include <Flux/Scene/SceneSerializer.hpp>

#include <algorithm>
#include <format>
#include <ranges>
#include <vector>

namespace Game {
    using namespace Flux;

    void RegisterEquipment(ComponentRegistry& registry) {
        registry.Register<EquipmentItemComponent>("equipmentItem", "Objet d'équipement")
            .Field("slots", "Emplacements (Casque Torse Jambes Pieds Mains Dos)", &EquipmentItemComponent::slots);
        registry.Register<HairComponent>("hair", "Cheveux")
            .Asset("model", "Coiffure", &HairComponent::model, AssetType::Model)
            .Asset("helmetModel", "Sous un casque", &HairComponent::helmetModel, AssetType::Model);
    }

    namespace Equipment {
        namespace {
            constexpr std::uint32_t SlotBit(EquipmentSlot slot) { return 1u << static_cast<std::uint32_t>(slot); }

            std::uint32_t ItemSlots(const Scene& scene, Entity item) {
                const auto* component = scene.GetRegistry().try_get<EquipmentItemComponent>(item);
                return component ? ParseSlots(component->slots) : 0;
            }

            // Retire les objets (enfants directs) qui occupent l'un de ces emplacements, sauf keep.
            void RemoveItems(Scene& scene, Entity character, std::uint32_t slots, Entity keep) {
                std::vector<Entity> removed;
                scene.ForEachChild(character, [&](Entity child) {
                    if (child != keep && (ItemSlots(scene, child) & slots) != 0) {
                        removed.push_back(child);
                    }
                });
                for (const Entity item : removed) {
                    scene.DestroyEntity(item);
                }
            }
        }

        std::optional<EquipmentSlot> ParseSlot(std::string_view name) {
            const auto found = std::ranges::find(EquipmentSlotNames, name);
            if (found == EquipmentSlotNames.end()) {
                return std::nullopt;
            }
            return static_cast<EquipmentSlot>(found - EquipmentSlotNames.begin());
        }

        std::uint32_t ParseSlots(std::string_view text) {
            std::uint32_t slots = 0;
            for (const auto word : std::views::split(text, ' ')) {
                if (const auto slot = ParseSlot(std::string_view(word.begin(), word.end()))) {
                    slots |= SlotBit(*slot);
                }
            }
            return slots;
        }

        bool IsItemPath(std::string_view path) {
            return path.size() <= MaxPathLength && path.size() > ItemFolder.size() + ItemExtension.size() &&
                   path.starts_with(ItemFolder) && path.ends_with(ItemExtension) && !path.contains("..") &&
                   !path.contains('\\') && !path.contains(':');
        }

        Entity FindItem(const Scene& scene, Entity character, EquipmentSlot slot) {
            Entity found = NullEntity;
            scene.ForEachChild(character, [&](Entity child) {
                if (found == NullEntity && (ItemSlots(scene, child) & SlotBit(slot)) != 0) {
                    found = child;
                }
            });
            return found;
        }

        std::string Describe(const Scene& scene, Entity character) {
            std::string text;
            if (!scene.IsValid(character)) {
                return text;
            }
            scene.ForEachChild(character, [&](Entity child) {
                const auto* instance = scene.GetRegistry().try_get<PrefabInstanceComponent>(child);
                if (instance && ItemSlots(scene, child) != 0) {
                    text += instance->prefab;
                    text += '\n';
                }
            });
            return text;
        }

        std::expected<Entity, std::string> Equip(Simulation& simulation, Entity character, std::string_view prefab) {
            Scene& scene = simulation.GetScene();
            if (!scene.IsValid(character)) {
                return std::unexpected("personnage introuvable");
            }
            if (!IsItemPath(prefab)) {
                return std::unexpected(std::format("« {} » n'est pas un objet d'équipement (dossier {})", prefab, ItemFolder));
            }
            auto placed = SceneSerializer::Instantiate(scene, simulation.GetComponents(), prefab, simulation.GetPrefabReader(), character);
            if (!placed) {
                return std::unexpected(std::move(placed.error()));
            }
            const std::uint32_t slots = ItemSlots(scene, *placed);
            if (slots == 0) {
                scene.DestroyEntity(*placed);
                return std::unexpected(std::format("{} : pas d'objet d'équipement ou aucun emplacement connu", prefab));
            }
            RemoveItems(scene, character, slots, *placed);
            UpdateHair(scene);
            return *placed;
        }

        bool Unequip(Scene& scene, Entity character, EquipmentSlot slot) {
            const Entity item = scene.IsValid(character) ? FindItem(scene, character, slot) : NullEntity;
            if (item == NullEntity) {
                return false;
            }
            scene.DestroyEntity(item);
            UpdateHair(scene);
            return true;
        }

        int Apply(Simulation& simulation, Entity character, std::string_view text) {
            if (!simulation.GetScene().IsValid(character)) {
                return 0;
            }
            // Au plus une ligne par emplacement lue : un texte du client ne fait pas créer d'objets sans fin. Deux objets
            // sur le même emplacement : le dernier reste (Equip retire le premier).
            std::size_t lines = 0;
            for (const auto line : std::views::split(text, '\n')) {
                const std::string_view prefab(line.begin(), line.end());
                if (prefab.empty()) {
                    continue;
                }
                if (++lines > static_cast<std::size_t>(EquipmentSlot::Count)) {
                    break;
                }
                if (auto item = Equip(simulation, character, prefab); !item) {
                    Log::Warning("Équipement : {}", item.error());
                }
            }
            int worn = 0;
            simulation.GetScene().ForEachChild(character, [&](Entity child) { worn += ItemSlots(simulation.GetScene(), child) != 0; });
            return worn;
        }

        void UpdateHair(Scene& scene) {
            auto& registry = scene.GetRegistry();
            for (const auto [entity, hair, model] : registry.view<const HairComponent, ModelComponent>().each()) {
                const Entity character = scene.GetParent(entity);
                const bool helmet = character != NullEntity && FindItem(scene, character, EquipmentSlot::Helmet) != NullEntity;
                const std::string& wanted = helmet && !hair.helmetModel.empty() ? hair.helmetModel : hair.model;
                if (!wanted.empty() && model.model != wanted) {
                    model.model = wanted;
                }
            }
        }

        InputActionId DeclareActions(CommandActions& actions) {
            return actions.Declare(TestSuitAction);
        }

        void Update(Simulation& simulation, InputActionId testSuit, std::vector<Entity>& changed) {
            for (const Entity player : simulation.GetPlayers()) {
                if (!simulation.GetPlayerCommand(player).WasPressed(testSuit)) {
                    continue;
                }
                Scene& scene = simulation.GetScene();
                const Entity worn = FindItem(scene, player, EquipmentSlot::Torso);
                const auto* instance = worn != NullEntity ? scene.GetRegistry().try_get<PrefabInstanceComponent>(worn) : nullptr;
                if (instance && instance->prefab == TestSuit) {
                    Unequip(scene, player, EquipmentSlot::Torso);
                    changed.push_back(player);
                } else if (auto item = Equip(simulation, player, TestSuit); item) {
                    changed.push_back(player);
                } else {
                    Log::Warning("Équipement : {}", item.error());
                }
            }
            UpdateHair(simulation.GetScene()); // aussi un casque posé dans la scène ou l'éditeur
        }
    }
}
