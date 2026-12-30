#include "Flux/Core/GameSaves.hpp"

#include "Flux/Platform/Filesystem.hpp"
#include "Flux/Scene/Components/Character.hpp"
#include "Flux/Scene/Components/Ship.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>

namespace Flux {
    namespace {
        constexpr std::string_view SceneSuffix = ".scene.json";

        std::filesystem::path SaveDirectory() {
            return Platform::GetExecutableDirectory() / "Sauvegardes";
        }
        std::filesystem::path SaveFile(std::string_view slot, std::string_view suffix) {
            return SaveDirectory() / Platform::PathFromUtf8(std::string(slot) + std::string(suffix));
        }
        std::filesystem::path PlayerFile(std::string_view slot) {
            return SaveFile(slot, ".joueur.json");
        }
        std::optional<std::string> ReadText(const std::filesystem::path& path) {
            std::ifstream file(path, std::ios::binary);
            if (!file) {
                return std::nullopt;
            }
            return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        // Fichier du joueur absent ou illisible : un JSON vide (pas un objet).
        nlohmann::json ReadPlayerFile(std::string_view slot) {
            nlohmann::json player;
            if (std::ifstream file(PlayerFile(slot), std::ios::binary); file) {
                player = nlohmann::json::parse(file, nullptr, false);
            }
            return player;
        }
    }

    void GameSaves::AddData(std::string name, Engine::SaveFunction save, Engine::LoadFunction load) {
        RemoveData(name);
        m_data.push_back({std::move(name), std::move(save), std::move(load)});
    }

    void GameSaves::RemoveData(std::string_view name) {
        std::erase_if(m_data, [&](const Data& data) { return data.name == name; });
    }

    bool GameSaves::IsValidSlot(std::string_view slot) {
        // ASCII seulement : le nom devient un nom de fichier, partout lisible (et jamais « .. » ni un chemin).
        return !slot.empty() && slot.size() <= 64 && slot.front() != ' ' && slot.back() != ' '
            && std::ranges::all_of(slot, [](char c) {
                   return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '-'
                       || c == '_';
               });
    }

    void GameSaves::RequestSave(std::string slot) {
        m_requests.save = std::move(slot);
    }

    void GameSaves::RequestLoad(std::string slot) {
        m_requests.load = std::move(slot);
        m_requests.resumes = false;
    }

    void GameSaves::RequestResume() {
        m_requests.load = std::string(QuickSlot);
        m_requests.resumes = true;
    }

    std::filesystem::path GameSaves::GetSceneFile(std::string_view slot) {
        return SaveFile(slot, SceneSuffix);
    }

    std::filesystem::path GameSaves::GetBaseSceneFile(std::string_view slot) {
        return SaveFile(slot, ".depart.json");
    }

    std::vector<std::string> GameSaves::List() {
        std::vector<std::pair<std::filesystem::file_time_type, std::string>> found;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(SaveDirectory(), error)) {
            const std::string name = Platform::ToGenericUtf8(entry.path().filename());
            if (!entry.is_regular_file(error) || !name.ends_with(SceneSuffix)) {
                continue;
            }
            std::string slot = name.substr(0, name.size() - SceneSuffix.size());
            if (IsValidSlot(slot)) {
                found.emplace_back(entry.last_write_time(error), std::move(slot));
            }
        }
        std::ranges::sort(found, std::greater{});
        std::vector<std::string> slots;
        slots.reserve(found.size());
        for (auto& [time, slot] : found) {
            slots.push_back(std::move(slot));
        }
        return slots;
    }

    void GameSaves::SetScene(std::filesystem::path path, std::string text) {
        m_scenePath = std::move(path);
        m_sceneText = std::move(text);
    }

    void GameSaves::SetScene(const std::filesystem::path& path) {
        std::optional<std::string> text = ReadText(path);
        SetScene(text ? path : std::filesystem::path{}, text ? std::move(*text) : std::string{});
    }

    std::optional<GameSaves::Source> GameSaves::ReadSource(std::string_view slot, const Project* project) {
        const nlohmann::json player = ReadPlayerFile(slot);
        if (!player.is_object() || !player.contains("scene") || !player["scene"].is_string()) {
            return std::nullopt; // sauvegarde du mode Jouer de l'éditeur, ou d'avant la fusion
        }
        std::filesystem::path path = Platform::PathFromUtf8(player["scene"].get<std::string>());
        if (path.is_relative() && project) {
            path = project->assetsDirectory / path;
        }
        std::optional<std::string> text = ReadText(GetBaseSceneFile(slot));
        if (!text) {
            return std::nullopt;
        }
        // Scène disparue depuis : la sauvegarde seule, comme avant.
        const std::optional<std::string> current = ReadText(path);
        const bool changed = current && *current != *text;
        return Source{.path = std::move(path), .text = std::move(*text), .changed = changed};
    }

    bool GameSaves::Exists(std::string_view slot) {
        std::error_code error;
        return IsValidSlot(slot) && std::filesystem::exists(GetSceneFile(slot), error);
    }

    bool GameSaves::Delete(std::string_view slot) {
        if (!IsValidSlot(slot)) {
            return false;
        }
        std::error_code error;
        const bool removed = std::filesystem::remove(GetSceneFile(slot), error);
        std::filesystem::remove(PlayerFile(slot), error);
        std::filesystem::remove(GetBaseSceneFile(slot), error);
        return removed;
    }

    std::optional<std::string> GameSaves::ReadData(std::string_view slot, std::string_view name) {
        if (!IsValidSlot(slot)) {
            return std::nullopt;
        }
        const nlohmann::json file = ReadPlayerFile(slot);
        if (!file.is_object() || !file.contains("systems") || !file["systems"].is_object()) {
            return std::nullopt;
        }
        const nlohmann::json& systems = file["systems"];
        const auto found = systems.find(name);
        return found != systems.end() && found->is_string() ? std::optional(found->get<std::string>()) : std::nullopt;
    }

    std::expected<void, std::string> GameSaves::Write(std::string_view slot, Engine& engine, Entity player) const {
        Scene& scene = engine.GetScene();
        std::error_code error;
        std::filesystem::create_directories(SaveDirectory(), error);
        if (auto saved = SceneSerializer::Save(scene, engine.GetComponents(), GetSceneFile(slot), engine.GetPrefabReader()); !saved) {
            return saved;
        }
        // Assis, il le reste au chargement (en vol, sinon il tomberait de son siège). Un siège en train de s'asseoir
        // ou de se lever compte comme assis : l'étape est courte.
        nlohmann::json file = nlohmann::json::object();
        if (const auto* character = scene.IsValid(player) ? scene.TryGet<CharacterComponent>(player) : nullptr;
            character && character->seat != NullEntity && scene.IsValid(character->seat)) {
            file["seat"] = scene.GetId(character->seat).ToString();
        }
        nlohmann::json systems = nlohmann::json::object();
        for (const Data& data : m_data) {
            if (std::string text = data.save ? data.save(engine) : std::string{}; !text.empty()) {
                systems[data.name] = std::move(text);
            }
        }
        if (!systems.empty()) {
            file["systems"] = std::move(systems);
        }
        // Scène de départ telle qu'au chargement (même si l'éditeur l'a modifiée depuis) : la fusion compare la partie
        // à elle. Chemin relatif aux assets : le dossier du jeu peut être déplacé.
        if (!m_scenePath.empty()) {
            if (auto copied = SceneSerializer::WriteFile(GetBaseSceneFile(slot), m_sceneText); !copied) {
                return copied;
            }
            const Project* project = engine.GetProject();
            const std::filesystem::path relative = project ? m_scenePath.lexically_relative(project->assetsDirectory)
                                                           : std::filesystem::path{};
            const bool inAssets = !relative.empty() && *relative.begin() != "..";
            file["scene"] = Platform::ToGenericUtf8(inAssets ? relative : m_scenePath);
        } else {
            std::filesystem::remove(GetBaseSceneFile(slot), error);
        }
        return SceneSerializer::WriteFile(PlayerFile(slot), file.dump(2));
    }

    void GameSaves::Restore(std::string_view slot, Engine& engine, Entity player) const {
        Scene& scene = engine.GetScene();
        // Fichier du joueur absent ou illisible : il est debout là où il était, rien de plus.
        const nlohmann::json file = ReadPlayerFile(slot);
        auto* character = scene.IsValid(player) ? scene.TryGet<CharacterComponent>(player) : nullptr;
        if (character && file.is_object() && file.contains("seat") && file["seat"].is_string()) {
            const std::optional<Uuid> id = Uuid::Parse(file["seat"].get<std::string>());
            const Entity seat = id ? scene.FindById(*id) : NullEntity;
            if (const auto* component = seat != NullEntity ? scene.TryGet<SeatComponent>(seat) : nullptr) {
                character->seat = seat;
                character->seatState = SeatState::Seated;
                character->seatTime = 0.0f;
                // Aux commandes : il garde la vitesse enregistrée au lieu de freiner (comme en s'asseyant).
                if (const Entity ship = component->pilot ? scene.GetShip(seat) : NullEntity; ship != NullEntity) {
                    ShipComponent& shipComponent = scene.Get<ShipComponent>(ship);
                    shipComponent.cruiseSpeed = -shipComponent.velocity.z;
                }
            }
        }
        // Systèmes du jeu : chacun reprend son état (une copie : un load peut en ajouter ou en retirer un autre).
        if (file.is_object() && file.contains("systems") && file["systems"].is_object()) {
            const std::vector<Data> handlers = m_data;
            const nlohmann::json& systems = file["systems"];
            for (const Data& data : handlers) {
                if (const auto found = systems.find(data.name); found != systems.end() && found->is_string() && data.load) {
                    data.load(engine, found->get_ref<const std::string&>());
                }
            }
        }
    }
}
