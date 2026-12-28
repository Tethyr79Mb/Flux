#include "Missions/Missions.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionNodes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Scene.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <sstream>
#include <utility>

namespace Game::Missions {
    namespace {
        using namespace Flux;
        using Json = nlohmann::json;
        using Status = MissionStepState::Status;

        enum class Outcome { Running, Success, Failure };

        // Destination du warp : le premier objectif actif qui a un lieu.
        void UpdateWarp(const Scene& scene, PlayerStateComponent& state) {
            const std::optional<ActiveMission>& mission = state.missions.mission;
            std::optional<Math::WorldPosition> point;
            if (mission) {
                for (std::size_t i = 0; i < mission->steps.size() && !point; ++i) {
                    if (mission->steps[i].status == Status::Active) {
                        point = mission->graph->steps[i].node->GetWarpPoint(scene, *mission, mission->steps[i]);
                    }
                }
            }
            Navigation::SetWarpObjective(state.navigation, point ? "Mission : " + mission->graph->title : std::string{}, point);
        }

        // La mission et ses groupes disparaissent : rien ne reste à abattre pour rien.
        void RemoveGroups(Scene& scene, const ActiveMission& mission) {
            for (const MissionGroup& group : mission.groups) {
                for (const Entity member : group.members) {
                    if (scene.IsValid(member)) {
                        scene.DestroyEntity(member);
                    }
                }
            }
        }

        // Active les étapes de pending, puis celles que terminent aussitôt les étapes immédiates.
        std::expected<Outcome, std::string> Activate(MissionRun& run, std::vector<int> pending) {
            const MissionGraph& graph = *run.mission.graph;
            for (std::size_t at = 0; at < pending.size(); ++at) { // pending grandit pendant la boucle
                const int index = pending[at];
                const MissionStep& step = graph.steps[static_cast<std::size_t>(index)];
                MissionStepState& state = run.mission.steps[static_cast<std::size_t>(index)];
                if (state.status != Status::Idle) {
                    continue; // une étape ne sert qu'une fois
                }
                ++state.arrivals;
                if (step.type->arrival == MissionArrival::All && state.arrivals < graph.CountLinksTo(index)) {
                    continue;
                }
                if (step.type->arrival == MissionArrival::First) {
                    for (std::size_t other = 0; other < graph.steps.size(); ++other) {
                        const bool leadsHere = std::ranges::any_of(graph.steps[other].next, [&](const std::vector<int>& targets) {
                            return std::ranges::contains(targets, index);
                        });
                        if (leadsHere && run.mission.steps[other].status == Status::Active) {
                            run.mission.steps[other].status = Status::Done;
                        }
                    }
                }
                state.status = Status::Active;
                if (step.type->family == MissionFamily::End) {
                    return step.node->Succeeds() ? Outcome::Success : Outcome::Failure;
                }
                const MissionNode::Result output = step.node->Start(run, state);
                if (!output) {
                    return std::unexpected(output.error());
                }
                if (*output != MissionNode::Waiting) {
                    state.status = Status::Done;
                    const std::vector<int>& next = step.next[static_cast<std::size_t>(*output)];
                    pending.insert(pending.end(), next.begin(), next.end());
                }
            }
            if (std::ranges::none_of(run.mission.steps, [](const MissionStepState& state) { return state.status == Status::Active; })) {
                return std::unexpected("plus aucune étape en cours");
            }
            return Outcome::Running;
        }

        // Un pas : les étapes actives seulement, sans allocation tant qu'aucune ne se termine.
        std::expected<Outcome, std::string> Advance(MissionRun& run, double deltaSeconds, bool& changed) {
            for (std::size_t i = 0; i < run.mission.steps.size(); ++i) {
                MissionStepState& state = run.mission.steps[i];
                if (state.status != Status::Active) {
                    continue;
                }
                state.seconds += deltaSeconds;
                const MissionStep& step = run.mission.graph->steps[i];
                const MissionNode::Result output = step.node->Update(run, state);
                if (!output) {
                    return std::unexpected(output.error());
                }
                if (*output == MissionNode::Waiting) {
                    continue;
                }
                state.status = Status::Done;
                changed = true;
                const auto outcome = Activate(run, step.next[static_cast<std::size_t>(*output)]);
                if (!outcome || *outcome != Outcome::Running) {
                    return outcome;
                }
            }
            return Outcome::Running;
        }

        // Mission finie : son message, ses groupes s'ils ne servent plus, et le warp.
        void Finish(Scene& scene, PlayerStateComponent& state, const std::expected<Outcome, std::string>& outcome) {
            MissionState& missions = state.missions;
            const ActiveMission mission = std::move(*missions.mission);
            missions.mission.reset();
            if (outcome && *outcome == Outcome::Success) {
                missions.message = "Mission accomplie : " + mission.graph->title;
            } else {
                RemoveGroups(scene, mission);
                missions.message = (outcome ? "Mission échouée : " : "Mission interrompue : ") + mission.graph->title;
            }
            if (mission.paid > 0) {
                missions.message += " (+" + Wallet::Format(mission.paid) + ")";
            }
            missions.messageSeconds = MessageSeconds;
            if (outcome) {
                Log::Info("{}", missions.message);
            } else {
                Log::Warning("{} : {}", missions.message, outcome.error());
            }
            UpdateWarp(scene, state);
        }

        // Mission prête à commencer : ce dont ses étapes dépendent est dans la scène.
        std::expected<ActiveMission, std::string> Prepare(const Simulation& simulation, Entity giver) {
            auto graph = LoadGraph(simulation, giver);
            if (!graph) {
                return std::unexpected(std::move(graph.error()));
            }
            ActiveMission mission{.giver = giver, .graph = std::move(*graph), .steps = {}, .groups = {}};
            const MissionSite site{.scene = simulation.GetScene(), .prefabs = simulation.GetPrefabReader(), .giver = giver};
            for (const MissionStep& step : mission.graph->steps) {
                const auto place = step.node->Resolve(site);
                if (!place) {
                    return std::unexpected(place.error());
                }
                mission.steps.push_back({.place = *place});
            }
            return mission;
        }

        std::unexpected<std::string> Refuse(MissionState& missions, std::string error) {
            Log::Warning("Mission impossible : {}", error);
            missions.message = "Mission impossible : " + error;
            missions.messageSeconds = MessageSeconds;
            return std::unexpected(std::move(error));
        }

        void OpenWindow(const Simulation& simulation, MissionState& missions, Entity giver) {
            auto graph = LoadGraph(simulation, giver);
            if (!graph) {
                (void)Refuse(missions, std::move(graph.error()));
                return;
            }
            missions.window = giver;
            missions.offer = std::move(*graph);
        }

        constexpr std::pair<Status, std::string_view> StatusNames[] = {
            {Status::Idle, "idle"}, {Status::Active, "active"}, {Status::Done, "done"}};

        // Lève une exception de nlohmann sur un texte abîmé (rattrapée par Load).
        void ReadState(const Scene& scene, const Json& data, ActiveMission& mission) {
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

        // Sauvegarde d'avant les graphes : le donneur puis les ennemis encore en vie, séparés par des espaces. Son
        // donneur n'a pas de fichier : la mission est celle de MakeGraph, à son objectif.
        void ReadOldState(const Scene& scene, std::istringstream& words, ActiveMission& mission) {
            MissionGroup group{.name = "ennemis", .members = {}, .total = 0, .area = {}};
            std::string word;
            while (words >> word) {
                const std::optional<Uuid> id = Uuid::Parse(word);
                if (const Entity enemy = id ? scene.FindById(*id) : NullEntity; enemy != NullEntity) {
                    group.members.push_back(enemy);
                }
            }
            group.total = static_cast<std::int32_t>(group.members.size());
            group.area = GetPointAhead(scene, GetStation(scene, mission.giver), scene.Get<MissionGiverComponent>(mission.giver).distance);
            mission.groups.push_back(std::move(group));
            for (std::size_t i = 0; i < mission.steps.size(); ++i) {
                if (mission.graph->steps[i].type->family == MissionFamily::Objective) {
                    mission.steps[i].status = Status::Active;
                    return;
                }
                mission.steps[i].status = Status::Done;
            }
        }
    }

    std::expected<std::shared_ptr<const MissionGraph>, std::string> LoadGraph(const Simulation& simulation, Entity giver) {
        const auto& component = simulation.GetScene().Get<MissionGiverComponent>(giver);
        MissionGraph graph;
        if (component.mission.empty()) {
            graph = MakeGraph(component);
        } else {
            // Le lecteur des prefabs lit n'importe quel texte des assets.
            const SceneSerializer::PrefabReader& read = simulation.GetPrefabReader();
            const auto text = read ? read(component.mission) : std::unexpected(std::string("aucun projet ouvert"));
            if (!text) {
                return std::unexpected(text.error());
            }
            auto parsed = MissionFile::Parse(*text);
            if (!parsed) {
                return std::unexpected(component.mission + " : " + parsed.error());
            }
            graph = std::move(*parsed);
        }
        if (const std::vector<MissionProblem> problems = FindMissionProblems(graph); !problems.empty()) {
            const MissionProblem& first = problems.front();
            return std::unexpected((component.mission.empty() ? graph.title : component.mission) + " : "
                                   + (first.step >= 0 ? "étape « " + graph.steps[static_cast<std::size_t>(first.step)].id + " » : " : "")
                                   + first.text);
        }
        return std::make_shared<const MissionGraph>(std::move(graph));
    }

    void Interact(Simulation& simulation, double deltaSeconds) {
        Scene& scene = simulation.GetScene();
        for (const Entity player : simulation.GetPlayers()) {
            PlayerStateComponent& state = GetPlayerState(scene, player);
            MissionState& missions = state.missions;
            if (missions.mission) {
                MissionRun run{.simulation = simulation, .player = player, .mission = *missions.mission};
                bool changed = false;
                const auto outcome = Advance(run, deltaSeconds, changed);
                if (!outcome || *outcome != Outcome::Running) {
                    Finish(scene, state, outcome);
                } else if (changed) {
                    UpdateWarp(scene, state);
                }
            }
            if (scene.Get<CharacterComponent>(player).seat != NullEntity) {
                missions.window = NullEntity; // assis : Interagir sert au siège
                continue;
            }
            const Entity giver = FindGiver(scene, player);
            if (giver != NullEntity && simulation.ConsumeInteraction(player)) {
                if (missions.window == giver) {
                    missions.window = NullEntity; // encore : la referme
                } else {
                    OpenWindow(simulation, missions, giver);
                }
            } else if (missions.window != NullEntity && giver != missions.window) {
                missions.window = NullEntity; // parti, ou donneur disparu
            }
        }
    }

    std::expected<void, std::string> Accept(Simulation& simulation, Entity player, Entity giver) {
        Scene& scene = simulation.GetScene();
        if (!scene.IsValid(giver) || !scene.TryGet<MissionGiverComponent>(giver)) {
            return std::unexpected("donneur introuvable");
        }
        if (player == NullEntity || !scene.IsValid(player)) {
            return std::unexpected("joueur introuvable");
        }
        PlayerStateComponent& state = GetPlayerState(scene, player);
        if (state.missions.mission) {
            return std::unexpected("une autre mission est déjà en cours");
        }
        auto mission = Prepare(simulation, giver);
        if (!mission) {
            return Refuse(state.missions, std::move(mission.error()));
        }
        std::vector<int> start;
        for (std::size_t i = 0; i < mission->graph->steps.size(); ++i) {
            if (mission->graph->steps[i].type->family == MissionFamily::Start) {
                start.push_back(static_cast<int>(i));
            }
        }
        MissionRun run{.simulation = simulation, .player = player, .mission = *mission};
        const auto outcome = Activate(run, std::move(start));
        if (!outcome) {
            RemoveGroups(scene, *mission);
            return Refuse(state.missions, outcome.error());
        }
        Log::Info("Mission acceptée : {}", mission->graph->title);
        state.missions.mission = std::move(*mission);
        if (*outcome != Outcome::Running) {
            Finish(scene, state, outcome); // rien à attendre : finie aussitôt
        } else {
            UpdateWarp(scene, state);
        }
        return {};
    }

    void Abandon(Simulation& simulation, Entity player) {
        Scene& scene = simulation.GetScene();
        PlayerStateComponent* state = FindPlayerState(scene, player);
        if (!state || !state->missions.mission) {
            return;
        }
        RemoveGroups(scene, *state->missions.mission);
        state->missions.mission.reset();
        UpdateWarp(scene, *state);
    }

    std::string Save(const Scene& scene, const MissionState& state) {
        if (!state.mission || !scene.IsValid(state.mission->giver)) {
            return {};
        }
        const ActiveMission& mission = *state.mission;
        // Le graphe est relu sur le donneur ; les étapes sont retrouvées par leur nom.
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
                              {"sector", {sector.x, sector.y, sector.z}},
                              {"offset", {offset.x, offset.y, offset.z}},
                              {"members", std::move(members)}});
        }
        return Json{{"giver", scene.GetId(mission.giver).ToString()},
                    {"paid", mission.paid},
                    {"steps", std::move(steps)},
                    {"groups", std::move(groups)}}
            .dump();
    }

    void Load(Simulation& simulation, Entity player, std::string_view data) {
        Scene& scene = simulation.GetScene();
        if (player == NullEntity || !scene.IsValid(player) || data.empty()) {
            return;
        }
        try {
            const Json json = data.front() == '{' ? Json::parse(data) : Json{};
            std::istringstream words{std::string(data)};
            std::string giverId;
            if (json.is_object()) {
                giverId = json.at("giver").get<std::string>();
            } else {
                words >> giverId;
            }
            const std::optional<Uuid> id = Uuid::Parse(giverId);
            const Entity giver = id ? scene.FindById(*id) : NullEntity;
            if (giver == NullEntity || !scene.TryGet<MissionGiverComponent>(giver)) {
                Log::Warning("sauvegarde : donneur de la mission introuvable, mission oubliée");
                return;
            }
            auto mission = Prepare(simulation, giver);
            if (!mission) {
                Log::Warning("sauvegarde : {}, mission oubliée", mission.error());
                return;
            }
            if (json.is_object()) {
                ReadState(scene, json, *mission);
            } else {
                ReadOldState(scene, words, *mission);
            }
            if (std::ranges::none_of(mission->steps, [](const MissionStepState& step) { return step.status == Status::Active; })) {
                Log::Warning("sauvegarde : la mission a changé depuis, mission oubliée");
                RemoveGroups(scene, *mission);
                return;
            }
            PlayerStateComponent& state = GetPlayerState(scene, player);
            state.missions.mission = std::move(*mission);
            UpdateWarp(scene, state);
        } catch (const Json::exception& error) {
            Log::Warning("sauvegarde : mission illisible, oubliée ({})", error.what());
        }
    }
}
