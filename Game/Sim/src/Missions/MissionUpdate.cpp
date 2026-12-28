// Mission d'un joueur envoyée par le serveur à son client, qui l'affiche avec le même code qu'en solo.
#include "GameSim.hpp"
#include "Missions/MissionJson.hpp"
#include "Missions/Missions.hpp"

#include <Flux/Scene/Scene.hpp>

#include <nlohmann/json.hpp>

#include <utility>

namespace Game::Missions {
    namespace {
        using namespace Flux;
        using Json = nlohmann::json;

        // NullEntity : absente du texte ou de la scène du client.
        Entity FindEntity(const Scene& scene, const Json& data, const std::string& key) {
            const std::optional<Uuid> id = data.contains(key) ? Uuid::Parse(data.at(key).get<std::string>()) : std::nullopt;
            return id ? scene.FindById(*id) : NullEntity;
        }

        std::expected<std::shared_ptr<const MissionGraph>, std::string> ReadGraph(const Json& text) {
            auto graph = MissionFile::Parse(text.get<std::string>());
            if (!graph) {
                return std::unexpected(std::move(graph.error()));
            }
            return std::make_shared<const MissionGraph>(std::move(*graph));
        }
    }

    std::optional<std::string> TakeUpdate(const Scene& scene, MissionState& state) {
        const bool message = state.messageSeconds > 0.0;
        if (!state.changed && !message) {
            return std::nullopt;
        }
        Json json = Json::object();
        if (state.window != NullEntity && state.offer && scene.IsValid(state.window)) {
            json["window"] = scene.GetId(state.window).ToString();
            json["offer"] = MissionFile::ToString(*state.offer);
        }
        if (state.mission) {
            const ActiveMission& mission = *state.mission;
            Json data = MissionJson::Write(scene, mission);
            // Le graphe lui-même, pas le nom de son fichier : celui du client peut être d'une autre version.
            data["graph"] = MissionFile::ToString(*mission.graph);
            if (scene.IsValid(mission.giver)) {
                data["giver"] = scene.GetId(mission.giver).ToString();
            }
            Json places = Json::object();
            for (std::size_t i = 0; i < mission.steps.size(); ++i) {
                if (scene.IsValid(mission.steps[i].place)) {
                    places[mission.graph->steps[i].id] = scene.GetId(mission.steps[i].place).ToString();
                }
            }
            data["places"] = std::move(places);
            json["mission"] = std::move(data);
        }
        if (message) {
            json["message"] = state.message;
        }
        state.changed = false;
        state.messageSeconds = 0.0; // le client le montre et décompte son temps
        return json.dump();
    }

    std::expected<void, std::string> ReadUpdate(Scene& scene, Entity player, std::string_view text) {
        if (!scene.IsValid(player)) {
            return std::unexpected("joueur introuvable");
        }
        try {
            const Json json = Json::parse(text);
            Entity window = NullEntity;
            std::shared_ptr<const MissionGraph> offer;
            if (json.contains("window")) {
                auto graph = ReadGraph(json.at("offer"));
                if (!graph) {
                    return std::unexpected(std::move(graph.error()));
                }
                offer = std::move(*graph);
                window = FindEntity(scene, json, "window");
            }
            std::optional<ActiveMission> mission;
            if (json.contains("mission")) {
                const Json& data = json.at("mission");
                auto graph = ReadGraph(data.at("graph"));
                if (!graph) {
                    return std::unexpected(std::move(graph.error()));
                }
                mission.emplace();
                mission->giver = FindEntity(scene, data, "giver");
                mission->graph = std::move(*graph);
                mission->steps.resize(mission->graph->steps.size());
                MissionJson::Read(scene, data, *mission);
                const Json& places = data.at("places");
                for (std::size_t i = 0; i < mission->steps.size(); ++i) {
                    mission->steps[i].place = FindEntity(scene, places, mission->graph->steps[i].id);
                }
            }
            std::string message = json.value("message", std::string{});

            // Tout est lu : la demande que le joueur vient de faire, elle, reste.
            PlayerStateComponent& state = GetPlayerState(scene, player);
            state.missions.window = window;
            state.missions.offer = std::move(offer);
            state.missions.mission = std::move(mission);
            if (!message.empty()) {
                state.missions.message = std::move(message);
                state.missions.messageSeconds = MessageSeconds;
            }
            MarkChanged(scene, state);
            return {};
        } catch (const Json::exception& error) {
            return std::unexpected(error.what());
        }
    }
}
