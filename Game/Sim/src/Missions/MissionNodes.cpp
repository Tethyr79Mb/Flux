#include "Missions/MissionNodes.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/Missions.hpp"
#include "Player/Wallet.hpp"

#include <Flux/Core/Simulation.hpp>
#include <Flux/Scene/Components/Planet.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <type_traits>
#include <utility>

namespace Game {
    namespace {
        using namespace Flux;

        // Kilomètres sans décimale inutile, dans la fenêtre du donneur.
        std::string Kilometers(float meters) {
            return meters < 1000.0f ? std::format("{:.0f} m", meters) : std::format("{:.6g} km", static_cast<double>(meters) / 1000.0);
        }

        // Lieu choisi par son nom dans la scène ; vide : la station du donneur.
        std::expected<Entity, std::string> FindPlace(const MissionSite& site, const std::string& place) {
            if (place.empty()) {
                return Missions::GetStation(site.scene, site.giver);
            }
            for (const auto [entity, name] : site.scene.GetRegistry().view<const NameComponent>().each()) {
                if (name.name == place) {
                    return entity;
                }
            }
            return std::unexpected(std::format("lieu « {} » introuvable", place));
        }

        std::string DescribePlace(const std::string& place) { return place.empty() ? std::string("de la station") : "de « " + place + " »"; }

        struct StartNode final : MissionNode
        {
        };

        // Étape qui fait apparaître un groupe d'ennemis, que les autres retrouvent par son nom.
        struct GroupNode : MissionNode
        {
            std::string group = "ennemis";
            std::string prefab;
            std::int32_t count = 3;

            // Où, dans la fenêtre du donneur : « à 500 km de la station ».
            virtual std::string DescribeArea() const = 0;

            std::expected<void, std::string> CheckPrefab(const MissionSite& site) const {
                if (!prefab.empty()) {
                    if (const auto text = site.prefabs ? site.prefabs(prefab) : std::unexpected(std::string("aucun projet ouvert")); !text) {
                        return std::unexpected("ennemis introuvables (" + text.error() + ")");
                    }
                }
                return {};
            }

            std::string FindProblem(const MissionGraph& graph) const override {
                if (group.empty()) {
                    return "le groupe doit avoir un nom";
                }
                const auto same = std::ranges::count_if(graph.steps, [&](const MissionStep& step) {
                    const auto* other = dynamic_cast<const GroupNode*>(step.node.get());
                    return other && other->group == group;
                });
                return same > 1 ? std::format("un autre groupe s'appelle « {} »", group) : std::string{};
            }
        };

        // Dans l'espace, devant un lieu, dès que l'étape s'active.
        struct SpawnNode final : GroupNode
        {
            std::string place;
            float distance = 500000.0f;
            float spread = 60.0f;

            std::expected<Entity, std::string> Resolve(const MissionSite& site) const override {
                if (const auto checked = CheckPrefab(site); !checked) {
                    return std::unexpected(checked.error());
                }
                return FindPlace(site, place);
            }

            Result Start(MissionRun& run, MissionStepState& state) const override {
                Scene& scene = run.simulation.GetScene();
                if (!scene.IsValid(state.place)) {
                    return std::unexpected(std::format("le lieu où faire apparaître « {} » n'existe plus", group));
                }
                const Math::WorldPosition area = Missions::GetPointAhead(scene, state.place, distance);
                auto spawned = Missions::SpawnEnemies(scene, run.simulation.GetComponents(), run.simulation.GetPrefabReader(), state.place,
                                                      {.prefab = prefab, .count = count, .distance = distance, .spread = spread});
                if (!spawned) {
                    return std::unexpected("ennemis introuvables (" + spawned.error() + ")");
                }
                const auto total = static_cast<std::int32_t>(spawned->size());
                run.mission.groups.push_back({.name = group, .members = std::move(*spawned), .total = total, .area = area});
                return 0;
            }

            std::string DescribeArea() const override { return "à " + Kilometers(distance) + " " + DescribePlace(place); }
        };

        // Au sol d'une planète : ils apparaissent quand le joueur arrive au-dessus d'eux, et l'étape se termine.
        struct GroundSpawnNode final : GroupNode
        {
            std::string planet;
            std::string place; // repère au-dessus duquel ou sur lequel les poser ; vide : sous la station du donneur
            float spread = 25.0f;

            // state.place : le repère, ou la planète sans repère.
            std::expected<Entity, std::string> Resolve(const MissionSite& site) const override {
                if (const auto checked = CheckPrefab(site); !checked) {
                    return std::unexpected(checked.error());
                }
                const Entity found = Missions::FindPlanet(site.scene, planet);
                if (found == NullEntity) {
                    return std::unexpected("destination introuvable (planète « " + planet + " »)");
                }
                return place.empty() ? std::expected<Entity, std::string>(found) : FindPlace(site, place);
            }

            // Où ils sont : sur body, à la verticale de above.
            struct Ground
            {
                Entity body = NullEntity;
                Entity above = NullEntity;
            };
            std::optional<Ground> FindGround(const Scene& scene, const ActiveMission& mission, const MissionStepState& state) const {
                if (!scene.IsValid(state.place) || !scene.IsValid(mission.giver)) {
                    return std::nullopt;
                }
                const Entity body = place.empty() ? state.place : Missions::FindPlanet(scene, planet);
                if (body == NullEntity) {
                    return std::nullopt;
                }
                return Ground{.body = body, .above = place.empty() ? Missions::GetStation(scene, mission.giver) : state.place};
            }

            Result Start(MissionRun&, MissionStepState&) const override { return Waiting; }
            Result Update(MissionRun& run, MissionStepState& state) const override {
                Scene& scene = run.simulation.GetScene();
                const std::optional<Ground> ground = FindGround(scene, run.mission, state);
                if (!ground) {
                    return std::unexpected(std::format("le lieu où faire apparaître « {} » n'existe plus", group));
                }
                if (!Missions::IsNearGroundEnemies(scene, run.player, ground->body, ground->above)) {
                    return Waiting;
                }
                auto spawned = Missions::SpawnGroundEnemies(scene, run.simulation.GetComponents(), run.simulation.GetPrefabReader(), ground->body,
                                                            ground->above, {.prefab = prefab, .count = count, .spread = spread});
                if (!spawned) {
                    return std::unexpected("ennemis introuvables (" + spawned.error() + ")");
                }
                const auto total = static_cast<std::int32_t>(spawned->size());
                run.mission.groups.push_back({.name = group, .members = std::move(*spawned), .total = total,
                                              .area = Missions::GetApproach(scene, ground->body, ground->above)});
                return 0;
            }

            std::optional<MissionObjective> Describe(const Scene& scene, const ActiveMission& mission, const MissionStepState& state,
                                                     const Math::WorldPosition& eye) const override {
                const std::optional<Ground> ground = FindGround(scene, mission, state);
                if (!ground) {
                    return std::nullopt;
                }
                const Math::WorldPosition point = Missions::GetLandingPoint(scene, ground->body, ground->above);
                return MissionObjective{.text = "rejoindre les ennemis au sol", .distance = Math::Length(Math::Delta(eye, point)), .marker = point};
            }

            std::optional<Math::WorldPosition> GetWarpPoint(const Scene& scene, const ActiveMission& mission,
                                                            const MissionStepState& state) const override {
                const std::optional<Ground> ground = FindGround(scene, mission, state);
                return ground ? std::optional{Missions::GetApproach(scene, ground->body, ground->above)} : std::nullopt;
            }

            std::string DescribeArea() const override { return "au sol de " + planet; }

            std::string FindProblem(const MissionGraph& graph) const override {
                if (planet.empty()) {
                    return "choisir une planète";
                }
                return prefab.empty() ? "choisir le prefab des ennemis" : GroupNode::FindProblem(graph);
            }
        };

        const GroupNode* FindSpawn(const MissionGraph& graph, std::string_view group) {
            for (const MissionStep& step : graph.steps) {
                if (const auto* spawn = dynamic_cast<const GroupNode*>(step.node.get()); spawn && spawn->group == group) {
                    return spawn;
                }
            }
            return nullptr;
        }

        struct DestroyNode final : MissionNode
        {
            std::string group = "ennemis";

            Result Start(MissionRun&, MissionStepState&) const override { return Waiting; }
            Result Update(MissionRun& run, MissionStepState&) const override {
                const MissionGroup* target = run.mission.FindGroup(group);
                if (!target) {
                    return std::unexpected(std::format("le groupe « {} » n'est pas apparu", group));
                }
                return Missions::CountAlive(run.simulation.GetScene(), target->members) == 0 ? 0 : Waiting;
            }

            std::optional<MissionObjective> Describe(const Scene& scene, const ActiveMission& mission, const MissionStepState&,
                                                     const Math::WorldPosition& eye) const override {
                const MissionGroup* target = mission.FindGroup(group);
                if (!target) {
                    return std::nullopt;
                }
                MissionObjective objective{.text = {}, .distance = 0.0, .marker = std::nullopt, .enemy = true};
                int alive = 0;
                for (const Entity member : target->members) {
                    if (!scene.IsValid(member)) {
                        continue;
                    }
                    ++alive;
                    const Math::WorldPosition position = scene.GetWorldPosition(member);
                    const double distance = Math::Length(Math::Delta(eye, position));
                    if (!objective.marker || distance < objective.distance) { // le plus proche
                        objective.marker = position;
                        objective.distance = distance;
                    }
                }
                objective.text = std::format("{}/{} ennemis détruits", target->total - alive, target->total);
                return objective;
            }

            std::optional<Math::WorldPosition> GetWarpPoint(const Scene&, const ActiveMission& mission, const MissionStepState&) const override {
                const MissionGroup* target = mission.FindGroup(group);
                return target ? std::optional{target->area} : std::nullopt;
            }

            std::string Summarize(const MissionGraph& graph) const override {
                const GroupNode* spawn = FindSpawn(graph, group);
                if (!spawn) {
                    return {};
                }
                return std::format("Cible : {} ennemi{}, {}", spawn->count, spawn->count > 1 ? "s" : "", spawn->DescribeArea());
            }

            std::string FindProblem(const MissionGraph& graph) const override {
                return FindSpawn(graph, group) ? std::string{} : std::format("aucune étape ne fait apparaître le groupe « {} »", group);
            }
        };

        struct ReachNode final : MissionNode
        {
            std::string place;
            float distance = 0.0f;
            float arrival = 2000.0f;

            std::expected<Entity, std::string> Resolve(const MissionSite& site) const override { return FindPlace(site, place); }

            Result Start(MissionRun&, MissionStepState&) const override { return Waiting; }
            Result Update(MissionRun& run, MissionStepState& state) const override {
                const Scene& scene = run.simulation.GetScene();
                if (!scene.IsValid(state.place)) {
                    return std::unexpected("le lieu à atteindre n'existe plus");
                }
                const Math::WorldPosition point = Missions::GetPointAhead(scene, state.place, distance);
                const double left = Math::Length(Math::Delta(point, scene.GetWorldPosition(run.player)));
                return left <= static_cast<double>(std::max(arrival, 1.0f)) ? 0 : Waiting;
            }

            std::optional<MissionObjective> Describe(const Scene& scene, const ActiveMission& mission, const MissionStepState& state,
                                                     const Math::WorldPosition& eye) const override {
                const auto point = GetWarpPoint(scene, mission, state);
                if (!point) {
                    return std::nullopt;
                }
                return MissionObjective{.text = "atteindre le point", .distance = Math::Length(Math::Delta(eye, *point)), .marker = point};
            }

            std::optional<Math::WorldPosition> GetWarpPoint(const Scene& scene, const ActiveMission&, const MissionStepState& state) const override {
                return scene.IsValid(state.place) ? std::optional{Missions::GetPointAhead(scene, state.place, distance)} : std::nullopt;
            }

            std::string Summarize(const MissionGraph&) const override {
                return distance > 0.0f ? std::format("Point à atteindre : à {} {}", Kilometers(distance), DescribePlace(place))
                                       : "Point à atteindre : " + (place.empty() ? std::string("la station") : place);
            }
        };

        struct LandNode final : MissionNode
        {
            std::string planet;

            std::expected<Entity, std::string> Resolve(const MissionSite& site) const override {
                const Entity found = Missions::FindPlanet(site.scene, planet);
                if (found == NullEntity) {
                    return std::unexpected("destination introuvable (planète « " + planet + " »)");
                }
                return found;
            }

            Result Start(MissionRun&, MissionStepState&) const override { return Waiting; }
            Result Update(MissionRun& run, MissionStepState& state) const override {
                return Missions::HasLanded(run.simulation.GetScene(), run.player, state.place) ? 0 : Waiting;
            }

            std::optional<MissionObjective> Describe(const Scene& scene, const ActiveMission& mission, const MissionStepState& state,
                                                     const Math::WorldPosition& eye) const override {
                if (!scene.IsValid(state.place) || !scene.IsValid(mission.giver)) {
                    return std::nullopt;
                }
                // Au sol, et non au point de warp, qui est dans l'espace.
                const Math::WorldPosition ground = Missions::GetLandingPoint(scene, state.place, Missions::GetStation(scene, mission.giver));
                return MissionObjective{.text = "posez-vous", .distance = Math::Length(Math::Delta(eye, ground)), .marker = ground};
            }

            std::optional<Math::WorldPosition> GetWarpPoint(const Scene& scene, const ActiveMission& mission,
                                                            const MissionStepState& state) const override {
                if (!scene.IsValid(state.place) || !scene.IsValid(mission.giver)) {
                    return std::nullopt;
                }
                return Missions::GetApproach(scene, state.place, Missions::GetStation(scene, mission.giver));
            }

            std::string Summarize(const MissionGraph&) const override {
                return "Destination : se poser sur " + (planet.empty() ? std::string("?") : planet);
            }
            std::string FindProblem(const MissionGraph&) const override { return planet.empty() ? "choisir une planète" : ""; }
        };

        struct MessageNode final : MissionNode
        {
            std::string text = "Message";

            Result Start(MissionRun& run, MissionStepState&) const override {
                MissionState& missions = GetPlayerState(run.simulation.GetScene(), run.player).missions;
                missions.message = text;
                missions.messageSeconds = Missions::MessageSeconds;
                return 0;
            }
        };

        struct PayNode final : MissionNode
        {
            std::int32_t reward = 5000;

            Result Start(MissionRun& run, MissionStepState&) const override {
                const std::int32_t credits = std::max(reward, 0);
                Wallet::Add(run.simulation.GetScene(), run.player, credits);
                run.mission.paid = credits > std::numeric_limits<std::int32_t>::max() - run.mission.paid
                                       ? std::numeric_limits<std::int32_t>::max()
                                       : run.mission.paid + credits;
                return 0;
            }
        };

        // « Toutes » et « La première » : la règle est dans MissionNodeType::arrival.
        struct GateNode final : MissionNode
        {
        };

        struct TimerNode final : MissionNode
        {
            float seconds = 10.0f;
            std::string text; // montré au joueur avec le temps restant ; vide : une attente cachée

            Result Start(MissionRun&, MissionStepState&) const override { return Waiting; }
            Result Update(MissionRun&, MissionStepState& state) const override {
                return state.seconds >= static_cast<double>(seconds) ? 0 : Waiting;
            }

            std::optional<MissionObjective> Describe(const Scene&, const ActiveMission&, const MissionStepState& state,
                                                     const Math::WorldPosition&) const override {
                if (text.empty()) {
                    return std::nullopt;
                }
                const int left = static_cast<int>(std::ceil(std::max(static_cast<double>(seconds) - state.seconds, 0.0)));
                return MissionObjective{.text = std::format("{} : {}:{:02}", text, left / 60, left % 60)};
            }

            std::string Summarize(const MissionGraph&) const override {
                const int total = static_cast<int>(std::ceil(seconds));
                return text.empty() ? std::string{} : std::format("{} : {}:{:02}", text, total / 60, total % 60);
            }
        };

        struct SuccessNode final : MissionNode
        {
        };

        struct FailureNode final : MissionNode
        {
            bool Succeeds() const override { return false; }
        };

        template <typename T>
        ComponentBuilder<T> Add(std::vector<MissionNodeType>& types, std::string key, std::string label, MissionFamily family,
                                std::vector<MissionNodeType::Output> outputs = {{"done", "Ensuite"}},
                                MissionArrival arrival = MissionArrival::Any) {
            MissionNodeType& type = types.emplace_back();
            type.family = family;
            type.arrival = arrival;
            type.outputs = std::move(outputs);
            type.info.key = std::move(key);
            type.info.label = std::move(label);
            type.info.create = [] { return std::shared_ptr<void>(std::make_shared<T>()); };
            type.create = [] { return std::make_unique<T>(); };
            type.settings = [](MissionNode& node) -> void* { return static_cast<T*>(&node); };
            return ComponentBuilder<T>(type.info);
        }

        // Une étape qui fait apparaître un groupe, avec les réglages de GroupNode.
        template <typename T>
        ComponentBuilder<T> AddGroup(std::vector<MissionNodeType>& types, std::string key, std::string label, MissionFamily family) {
            return Add<T>(types, std::move(key), std::move(label), family)
                .Field("group", "Groupe", static_cast<std::string T::*>(&T::group))
                .Asset("prefab", "Ennemis (prefab)", static_cast<std::string T::*>(&T::prefab), AssetType::Prefab)
                .Field("count", "Nombre", static_cast<std::int32_t T::*>(&T::count), {.speed = 0.1, .min = 1.0, .max = 50.0, .decimals = 0});
        }
    }

    const std::vector<MissionNodeType>& GetMissionNodeTypes() {
        static const std::vector<MissionNodeType> types = [] {
            using enum MissionFamily;
            const FieldOptions meters{.speed = 100.0, .min = 0.0, .max = 1.0e8, .decimals = 0};
            std::vector<MissionNodeType> list;
            list.reserve(16); // ComponentBuilder garde une adresse, le temps de décrire les champs
            Add<StartNode>(list, "start", "Mission acceptée", Start);
            Add<DestroyNode>(list, "destroy", "Détruire un groupe", Objective).Field("group", "Groupe", &DestroyNode::group);
            Add<ReachNode>(list, "reach", "Atteindre un lieu", Objective)
                .Field("place", "Lieu (vide : la station)", &ReachNode::place)
                .Field("distance", "Distance devant (m)", &ReachNode::distance, meters)
                .Field("arrival", "Rayon d'arrivée (m)", &ReachNode::arrival, {.speed = 10.0, .min = 10.0, .max = 1.0e6, .decimals = 0});
            Add<LandNode>(list, "land", "Se poser sur une planète", Objective).Field("planet", "Planète", &LandNode::planet);
            AddGroup<GroundSpawnNode>(list, "groundSpawn", "Rejoindre des ennemis au sol", Objective)
                .Field("planet", "Planète", &GroundSpawnNode::planet)
                .Field("place", "Lieu (vide : sous la station)", &GroundSpawnNode::place)
                .Field("spread", "Écart (m)", &GroundSpawnNode::spread, {.speed = 0.5, .min = 0.0, .max = 1.0e4, .decimals = 1});
            AddGroup<SpawnNode>(list, "spawn", "Faire apparaître des ennemis", Action)
                .Field("place", "Lieu (vide : la station)", &SpawnNode::place)
                .Field("distance", "Distance devant (m)", &SpawnNode::distance, meters)
                .Field("spread", "Écart (m)", &SpawnNode::spread, {.speed = 0.5, .min = 0.0, .max = 1.0e4, .decimals = 1});
            Add<MessageNode>(list, "message", "Afficher un message", Action).Field("text", "Texte", &MessageNode::text);
            Add<PayNode>(list, "pay", "Payer", Action)
                .Field("reward", "Récompense (crédits)", &PayNode::reward, {.speed = 10.0, .min = 0.0, .max = 1.0e9, .decimals = 0});
            Add<GateNode>(list, "all", "Attendre toutes", Logic, {{"done", "Ensuite"}}, MissionArrival::All);
            Add<GateNode>(list, "first", "La première arrivée", Logic, {{"done", "Ensuite"}}, MissionArrival::First);
            Add<TimerNode>(list, "timer", "Minuterie", Logic)
                .Field("seconds", "Durée (s)", &TimerNode::seconds, {.speed = 0.1, .min = 0.0, .max = 86400.0, .decimals = 1})
                .Field("text", "Texte montré (vide : caché)", &TimerNode::text);
            Add<SuccessNode>(list, "success", "Réussite", End, {});
            Add<FailureNode>(list, "failure", "Échec", End, {});
            return list;
        }();
        return types;
    }

    namespace Missions {
        MissionGraph MakeGraph(const MissionGiverComponent& giver) {
            MissionGraph graph;
            graph.title = giver.title;
            graph.briefing = giver.briefing;
            int last = graph.AddStep("start", "start");
            // Rend les réglages de l'étape ajoutée au bout de la chaîne.
            const auto append = [&]<typename T>(std::type_identity<T>, const char* id) -> T& {
                const int step = graph.AddStep(id, id);
                graph.steps[static_cast<std::size_t>(last)].next[0].push_back(step);
                last = step;
                return static_cast<T&>(*graph.steps[static_cast<std::size_t>(step)].node);
            };
            switch (giver.kind) {
                case MissionKind::Destroy: {
                    SpawnNode& spawn = append(std::type_identity<SpawnNode>{}, "spawn");
                    spawn.prefab = giver.enemyPrefab;
                    spawn.count = std::clamp(giver.enemyCount, 1, 50);
                    spawn.distance = giver.distance;
                    spawn.spread = giver.spread;
                    append(std::type_identity<DestroyNode>{}, "destroy");
                    break;
                }
                case MissionKind::Reach: {
                    ReachNode& reach = append(std::type_identity<ReachNode>{}, "reach");
                    reach.distance = giver.distance;
                    reach.arrival = giver.arrival;
                    break;
                }
                case MissionKind::Deliver:
                    append(std::type_identity<LandNode>{}, "land").planet = giver.destination;
                    break;
            }
            append(std::type_identity<PayNode>{}, "pay").reward = giver.reward;
            append(std::type_identity<SuccessNode>{}, "success");
            return graph;
        }

        std::optional<std::int32_t> GetReward(const MissionGraph& graph) {
            std::int32_t reward = 0;
            int count = 0;
            for (const MissionStep& step : graph.steps) {
                if (const auto* pay = dynamic_cast<const PayNode*>(step.node.get())) {
                    reward = pay->reward;
                    ++count;
                }
            }
            return count > 1 ? std::nullopt : std::optional{reward};
        }

        std::int32_t CountEnemies(const MissionGraph& graph) {
            std::int32_t count = 0;
            for (const MissionStep& step : graph.steps) {
                if (const auto* spawn = dynamic_cast<const SpawnNode*>(step.node.get())) {
                    count += spawn->count;
                }
            }
            return count;
        }
    }
}
