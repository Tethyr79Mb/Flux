#include "Missions/Missions.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionJson.hpp"
#include "Missions/MissionNodes.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/Components/Character.hpp>
#include <Flux/Scene/Scene.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <sstream>
#include <utility>

namespace Game::Missions {
    namespace {
        using namespace Flux;
        using Json = nlohmann::json;
        using Status = MissionStepState::Status;

        enum class Outcome { Running, Success, Failure };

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
                            run.mission.steps[other].status = Status::Stopped;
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
            for (MissionGroup& group : run.mission.groups) {
                group.unchecked += deltaSeconds;
                if (group.unchecked < GroupCheckInterval) {
                    continue;
                }
                const auto updated = UpdateGroup(run, group);
                if (!updated) {
                    return std::unexpected(updated.error());
                }
                changed = changed || *updated;
            }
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

        // Retire la mission de la liste ; suivie, elle laisse sa place à la première qui reste.
        ActiveMission Take(MissionState& missions, std::size_t index) {
            ActiveMission mission = std::move(missions.active[index]);
            missions.active.erase(missions.active.begin() + static_cast<std::ptrdiff_t>(index));
            if (missions.tracked == mission.id) {
                missions.tracked = missions.active.empty() ? 0 : missions.active.front().id;
            }
            return mission;
        }

        void Add(MissionState& missions, ActiveMission mission) {
            mission.id = ++missions.lastId;
            if (missions.tracked == 0) {
                missions.tracked = mission.id;
            }
            missions.active.push_back(std::move(mission));
        }

        void AddToHistory(const Scene& scene, MissionState& missions, const ActiveMission& mission) {
            const auto* giver = scene.IsValid(mission.giver) ? scene.TryGet<NameComponent>(mission.giver) : nullptr;
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            if (missions.history.size() >= MaxHistory) {
                missions.history.erase(missions.history.begin());
            }
            missions.history.push_back({.title = mission.graph->title,
                                        .giver = giver ? giver->name : std::string{},
                                        .paid = mission.paid,
                                        .time = std::chrono::duration_cast<std::chrono::seconds>(now).count()});
        }

        // Mission finie : son message, ses groupes s'ils ne servent plus, et le warp.
        void Finish(Scene& scene, PlayerStateComponent& state, const ActiveMission& mission, const std::expected<Outcome, std::string>& outcome) {
            MissionState& missions = state.missions;
            if (outcome && *outcome == Outcome::Success) {
                missions.message = "Mission accomplie : " + mission.graph->title;
                AddToHistory(scene, missions, mission);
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
            MarkChanged(scene, state);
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
            missions.changed = true;
        }

        void CloseGiver(MissionState& missions) {
            if (missions.window != NullEntity) {
                missions.window = NullEntity;
                missions.offer.reset();
                missions.changed = true;
            }
        }

        // Accepter ne vaut que pour le donneur auquel le joueur parle : un client ne choisit rien de loin.
        void Answer(Simulation& simulation, Entity player, PlayerStateComponent& state, const MissionRequest& request) {
            using enum MissionRequest::Kind;
            switch (request.kind) {
                case Accept:
                    if (state.missions.window != NullEntity) {
                        (void)Missions::Accept(simulation, player, state.missions.window); // un échec est annoncé en haut de l'écran
                    }
                    CloseGiver(state.missions);
                    break;
                case CloseWindow: CloseGiver(state.missions); break;
                case Abandon:
                    Missions::Abandon(simulation, player, request.mission);
                    CloseGiver(state.missions);
                    break;
                case Track: Missions::Track(simulation.GetScene(), state, request.mission); break;
            }
        }

        // Sauvegarde d'avant les graphes : le donneur puis les ennemis encore en vie, séparés par des espaces. Son
        // donneur n'a pas de fichier : la mission est celle de MakeGraph, à son objectif.
        void ReadOldState(const Scene& scene, std::istringstream& words, ActiveMission& mission) {
            MissionGroup group;
            group.name = "ennemis";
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

    void MarkChanged(const Scene& scene, PlayerStateComponent& state) {
        state.missions.changed = true;
        // Destination du warp : le premier objectif actif de la mission suivie qui a un lieu.
        const ActiveMission* mission = state.missions.GetTracked();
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

    void Interact(Simulation& simulation, double deltaSeconds) {
        Scene& scene = simulation.GetScene();
        for (const Entity player : simulation.GetPlayers()) {
            PlayerStateComponent& state = GetPlayerState(scene, player);
            MissionState& missions = state.missions;
            if (missions.request) {
                Answer(simulation, player, state, *std::exchange(missions.request, std::nullopt));
            }
            for (std::size_t i = 0; i < missions.active.size();) {
                MissionRun run{.simulation = simulation, .player = player, .mission = missions.active[i]};
                bool changed = false;
                const auto outcome = Advance(run, deltaSeconds, changed);
                if (!outcome || *outcome != Outcome::Running) {
                    const ActiveMission ended = Take(missions, i);
                    Finish(scene, state, ended, outcome);
                    continue; // la suivante a pris sa place
                }
                if (changed) {
                    MarkChanged(scene, state);
                }
                ++i;
            }
            if (scene.Get<CharacterComponent>(player).seat != NullEntity) {
                CloseGiver(missions); // assis : Interagir sert au siège
                continue;
            }
            const Entity giver = FindGiver(scene, player);
            if (giver != NullEntity && simulation.ConsumeInteraction(player)) {
                if (missions.window == giver) {
                    CloseGiver(missions); // encore : la referme
                } else {
                    OpenWindow(simulation, missions, giver);
                }
            } else if (giver != missions.window) {
                CloseGiver(missions); // parti, ou donneur disparu
            }
        }
    }

    void AnswerWindow(MissionState& state, const MissionRequest& request, bool replicated) {
        state.request = request;
        if (replicated) {
            state.window = NullEntity;
        }
    }

    const ActiveMission* FindRunning(const Scene& scene, const MissionState& state, Entity giver) {
        if (const ActiveMission* own = state.FindFrom(giver)) {
            return own;
        }
        const std::string& file = scene.Get<MissionGiverComponent>(giver).mission;
        if (file.empty()) {
            return nullptr; // mission faite de ses champs : à lui seul
        }
        for (const ActiveMission& mission : state.active) {
            const auto* other = scene.IsValid(mission.giver) ? scene.TryGet<MissionGiverComponent>(mission.giver) : nullptr;
            if (other && other->mission == file) {
                return &mission;
            }
        }
        return nullptr;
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
        if (FindRunning(scene, state.missions, giver)) {
            return std::unexpected("cette mission est déjà en cours");
        }
        if (state.missions.active.size() >= MaxActive) {
            return Refuse(state.missions, std::format("{} missions déjà en cours", MaxActive));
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
        if (*outcome != Outcome::Running) {
            Finish(scene, state, *mission, outcome); // rien à attendre : finie aussitôt
        } else {
            Add(state.missions, std::move(*mission));
            MarkChanged(scene, state);
        }
        return {};
    }

    void Abandon(Simulation& simulation, Entity player, std::uint32_t mission) {
        Scene& scene = simulation.GetScene();
        PlayerStateComponent* state = FindPlayerState(scene, player);
        if (!state) {
            return;
        }
        const auto found = std::ranges::find(state->missions.active, mission, &ActiveMission::id);
        if (found == state->missions.active.end()) {
            return;
        }
        RemoveGroups(scene, Take(state->missions, static_cast<std::size_t>(found - state->missions.active.begin())));
        MarkChanged(scene, *state);
    }

    void AbandonAll(Simulation& simulation, Entity player) {
        while (const PlayerStateComponent* state = FindPlayerState(simulation.GetScene(), player)) {
            if (state->missions.active.empty()) {
                return;
            }
            Abandon(simulation, player, state->missions.active.back().id);
        }
    }

    void Track(const Scene& scene, PlayerStateComponent& state, std::uint32_t mission) {
        if (state.missions.Find(mission)) {
            state.missions.tracked = mission;
            MarkChanged(scene, state);
        }
    }

    void AdvanceClocks(MissionState& state, double deltaSeconds) {
        for (ActiveMission& mission : state.active) {
            for (MissionStepState& step : mission.steps) {
                if (step.status == Status::Active) {
                    step.seconds += deltaSeconds;
                }
            }
        }
    }

    std::string Save(const Scene& scene, const MissionState& state) {
        Json missions = Json::array();
        for (const ActiveMission& mission : state.active) {
            if (!scene.IsValid(mission.giver)) {
                continue;
            }
            // Le graphe est relu sur le donneur ; les étapes sont retrouvées par leur nom.
            Json json = MissionJson::Write(scene, mission);
            json["giver"] = scene.GetId(mission.giver).ToString();
            json["tracked"] = mission.id == state.tracked;
            missions.push_back(std::move(json));
        }
        if (missions.empty() && state.history.empty()) {
            return {};
        }
        Json json{{"missions", std::move(missions)}};
        if (!state.history.empty()) {
            json["history"] = MissionJson::WriteHistory(state.history);
        }
        return json.dump();
    }

    void Load(Simulation& simulation, Entity player, std::string_view data) {
        Scene& scene = simulation.GetScene();
        if (player == NullEntity || !scene.IsValid(player) || data.empty()) {
            return;
        }
        PlayerStateComponent& state = GetPlayerState(scene, player);
        // Une mission illisible est oubliée, les autres restent. read lit son état une fois le donneur retrouvé.
        const auto restore = [&](const std::string& giverId, bool tracked, const auto& read) {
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
            read(*mission);
            if (std::ranges::none_of(mission->steps, [](const MissionStepState& step) { return step.status == Status::Active; })) {
                Log::Warning("sauvegarde : la mission a changé depuis, mission oubliée");
                RemoveGroups(scene, *mission);
                return;
            }
            Add(state.missions, std::move(*mission));
            if (tracked) {
                state.missions.tracked = state.missions.lastId;
            }
        };
        const auto restoreJson = [&](const Json& json) {
            try {
                restore(json.at("giver").get<std::string>(), json.value("tracked", false),
                        [&](ActiveMission& mission) { MissionJson::Read(scene, json, mission); });
            } catch (const Json::exception& error) {
                Log::Warning("sauvegarde : mission illisible, oubliée ({})", error.what());
            }
        };
        if (data.front() != '{') {
            std::istringstream words{std::string(data)};
            std::string giver;
            words >> giver;
            restore(giver, true, [&](ActiveMission& mission) { ReadOldState(scene, words, mission); });
        } else if (const Json json = Json::parse(data, nullptr, false); json.is_discarded()) {
            Log::Warning("sauvegarde : missions illisibles, oubliées");
        } else if (const auto missions = json.find("missions"); missions != json.end()) {
            for (const Json& mission : *missions) {
                restoreJson(mission);
            }
            try {
                state.missions.history = MissionJson::ReadHistory(json);
            } catch (const Json::exception& error) {
                Log::Warning("sauvegarde : historique des missions illisible, oublié ({})", error.what());
            }
        } else {
            restoreJson(json); // d'avant les missions à plusieurs : la seule en cours
        }
        MarkChanged(scene, state);
    }
}
