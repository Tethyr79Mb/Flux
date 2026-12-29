#include "Missions/MissionJson.hpp"

#include "Missions/Missions.hpp"

#include <Flux/Scene/Scene.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace Game::MissionJson {
    namespace {
        using namespace Flux;
        using Json = nlohmann::json;
        using Status = MissionStepState::Status;

        constexpr std::pair<Status, std::string_view> StatusNames[] = {
            {Status::Idle, "idle"}, {Status::Active, "active"}, {Status::Done, "done"}, {Status::Stopped, "stopped"}};
    }

    nlohmann::json Write(const Scene& scene, const ActiveMission& mission) {
        Json steps = Json::object();
        for (std::size_t i = 0; i < mission.steps.size(); ++i) {
            const MissionStepState& step = mission.steps[i];
            if (step.status == Status::Idle && step.arrivals == 0) {
                continue;
            }
            const auto name = std::ranges::find(StatusNames, step.status, &std::pair<Status, std::string_view>::first);
            steps[mission.graph->steps[i].id] = {{"status", name->second}, {"arrivals", step.arrivals}, {"seconds", step.seconds}};
        }
        Json groups = Json::array();
        for (const MissionGroup& group : mission.groups) {
            Json members = Json::array();
            for (const Entity member : group.members) {
                if (scene.IsValid(member)) {
                    members.push_back(scene.GetId(member).ToString());
                }
            }
            const Math::Vector3i64& sector = group.area.sector;
            const Math::Vector3d& offset = group.area.offset;
            groups.push_back({{"name", group.name},
                              {"total", group.total},
                              {"away", group.away},
                              {"sector", {sector.x, sector.y, sector.z}},
                              {"offset", {offset.x, offset.y, offset.z}},
                              {"members", std::move(members)}});
        }
        return {{"paid", mission.paid}, {"steps", std::move(steps)}, {"groups", std::move(groups)}};
    }

    void Read(const Scene& scene, const nlohmann::json& data, ActiveMission& mission) {
        mission.paid = data.value("paid", 0);
        const Json none = Json::object();
        const Json& steps = data.contains("steps") ? data.at("steps") : none;
        for (const auto& [id, saved] : steps.items()) {
            const int index = mission.graph->FindStep(id);
            if (index < 0) {
                continue; // étape retirée de la mission depuis
            }
            MissionStepState& state = mission.steps[static_cast<std::size_t>(index)];
            const std::string status = saved.value("status", std::string{});
            for (const auto& [value, name] : StatusNames) {
                if (status == name) {
                    state.status = value;
                }
            }
            state.arrivals = saved.value("arrivals", 0);
            state.seconds = saved.value("seconds", 0.0);
        }
        for (const Json& saved : data.value("groups", Json::array())) {
            MissionGroup& group = mission.groups.emplace_back();
            group.name = saved.at("name").get<std::string>();
            group.total = saved.at("total").get<std::int32_t>();
            group.away = std::clamp(saved.value("away", 0), 0, std::max(group.total, 0)); // absent d'une ancienne sauvegarde : tous dans la scène
            const Json& sector = saved.at("sector");
            const Json& offset = saved.at("offset");
            group.area.sector = {sector.at(0).get<std::int64_t>(), sector.at(1).get<std::int64_t>(), sector.at(2).get<std::int64_t>()};
            group.area.offset = {offset.at(0).get<double>(), offset.at(1).get<double>(), offset.at(2).get<double>()};
            for (const Json& member : saved.at("members")) {
                const std::optional<Uuid> id = Uuid::Parse(member.get<std::string>());
                if (const Entity entity = id ? scene.FindById(*id) : NullEntity; entity != NullEntity) {
                    group.members.push_back(entity);
                }
            }
        }
    }

    nlohmann::json WriteHistory(std::span<const CompletedMission> history) {
        Json json = Json::array();
        for (const CompletedMission& mission : history) {
            json.push_back({{"title", mission.title}, {"giver", mission.giver}, {"paid", mission.paid}, {"time", mission.time}});
        }
        return json;
    }

    std::vector<CompletedMission> ReadHistory(const nlohmann::json& data) {
        std::vector<CompletedMission> history;
        const auto saved = data.find("history");
        if (saved == data.end()) {
            return history;
        }
        for (std::size_t i = saved->size() - std::min(saved->size(), Missions::MaxHistory); i < saved->size(); ++i) {
            const Json& mission = saved->at(i);
            history.push_back({.title = mission.at("title").get<std::string>(),
                               .giver = mission.value("giver", std::string{}),
                               .paid = mission.value("paid", 0),
                               .time = mission.value("time", std::int64_t{0})});
        }
        return history;
    }
}
