#include "Missions/MissionNodes.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/Missions.hpp"
#include "Navigation/Warp.hpp"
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

        // Un groupe d'ennemis dans l'espace, que les autres étapes retrouvent par son nom.
        struct SpawnNode final : MissionNode
        {
            std::string group = "ennemis";
            std::string prefab;
            std::int32_t count = 3;
            std::string place;
            float distance = 500000.0f;
            float spread = 60.0f;

            std::expected<Entity, std::string> Resolve(const MissionSite& site) const override {
                if (!prefab.empty()) {
                    if (const auto text = site.prefabs ? site.prefabs(prefab) : std::unexpected(std::string("aucun projet ouvert")); !text) {
                        return std::unexpected("ennemis introuvables (" + text.error() + ")");
                    }
                }
                return FindPlace(site, place);
            }

            Result Start(MissionRun& run, MissionStepState& state) const override {
                Scene& scene = run.simulation.GetScene();
                if (!scene.IsValid(state.place)) {
                    return std::unexpected(std::format("le lieu où faire apparaître « {} » n'existe plus", group));
                }
                // Le groupe existe dès maintenant pour les autres étapes ; ses vaisseaux n'apparaissent qu'à l'approche d'un joueur.
                run.mission.groups.push_back({.name = group,
                                              .members = {},
                                              .away = std::clamp(count, 1, 50),
                                              .total = std::clamp(count, 1, 50),
                                              .area = Missions::GetPointAhead(scene, state.place, distance)});
                if (const auto updated = Missions::UpdateGroup(run, run.mission.groups.back()); !updated) {
                    return std::unexpected(updated.error());
                }
                return 0;
            }

            std::string FindProblem(const MissionGraph& graph) const override {
                if (group.empty()) {
                    return "le groupe doit avoir un nom";
                }
                const auto same = std::ranges::count_if(graph.steps, [&](const MissionStep& step) {
                    const auto* spawn = dynamic_cast<const SpawnNode*>(step.node.get());
                    return spawn && spawn->group == group;
                });
                return same > 1 ? std::format("un autre groupe s'appelle « {} »", group) : std::string{};
            }
        };

        const SpawnNode* FindSpawn(const MissionGraph& graph, std::string_view group) {
            for (const MissionStep& step : graph.steps) {
                if (const auto* spawn = dynamic_cast<const SpawnNode*>(step.node.get()); spawn && spawn->group == group) {
                    return spawn;
                }
            }
            return nullptr;
        }

        constexpr double EnemyMarkDistance = 20000.0; // m : plus loin, le repère montre la zone

        struct DestroyNode final : MissionNode
        {
            std::string group = "ennemis";

            Result Start(MissionRun&, MissionStepState&) const override { return Waiting; }
            Result Update(MissionRun& run, MissionStepState&) const override {
                const MissionGroup* target = run.mission.FindGroup(group);
                if (!target) {
                    return std::unexpected(std::format("le groupe « {} » n'est pas apparu", group));
                }
                return Missions::CountLeft(run.simulation.GetScene(), *target) == 0 ? 0 : Waiting;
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
                const std::int32_t left = target->away + alive;
                objective.text = std::format("{}/{} ennemis détruits", target->total - left, target->total);
                // De loin, la zone, un point fixe : elle ne bouge pas avec leur patrouille (demande de Bruno). Sur place, ou près
                // d'un fuyard, le plus proche, pour le trouver.
                const double toArea = Math::Length(Math::Delta(eye, target->area));
                if (left > 0 && (!objective.marker || std::min(toArea, objective.distance) > EnemyMarkDistance)) {
                    objective.marker = target->area;
                    objective.distance = toArea;
                    objective.enemy = false;
                }
                return objective;
            }

            std::optional<Math::WorldPosition> GetWarpPoint(const Scene&, const ActiveMission& mission, const MissionStepState&) const override {
                const MissionGroup* target = mission.FindGroup(group);
                return target ? std::optional{target->area} : std::nullopt;
            }

            std::string Summarize(const MissionGraph& graph) const override {
                const SpawnNode* spawn = FindSpawn(graph, group);
                if (!spawn) {
                    return {};
                }
                return std::format("Cible : {} ennemi{}, à {} {}", spawn->count, spawn->count > 1 ? "s" : "", Kilometers(spawn->distance),
                                   DescribePlace(spawn->place));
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
            Add<SpawnNode>(list, "spawn", "Faire apparaître des ennemis", Action)
                .Field("group", "Groupe", &SpawnNode::group)
                .Asset("prefab", "Ennemis (prefab)", &SpawnNode::prefab, AssetType::Prefab)
                .Field("count", "Nombre", &SpawnNode::count, {.speed = 0.1, .min = 1.0, .max = 50.0, .decimals = 0})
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

        std::int32_t CountLeft(const Scene& scene, const MissionGroup& group) { return group.away + CountAlive(scene, group.members); }

        std::expected<bool, std::string> UpdateGroup(MissionRun& run, MissionGroup& group) {
            group.unchecked = 0.0;
            Scene& scene = run.simulation.GetScene();
            // Un joueur y est, ou son vaisseau est en warp vers là.
            const auto isNear = [&](const Math::WorldPosition& point, double distance) {
                const auto comes = [&](Entity player) {
                    if (!scene.IsValid(player)) {
                        return false;
                    }
                    if (Math::Length(Math::Delta(point, scene.GetWorldPosition(player))) <= distance) {
                        return true;
                    }
                    const Entity ship = scene.GetShip(player);
                    const auto* warp = ship != NullEntity ? scene.TryGet<WarpDriveComponent>(ship) : nullptr;
                    return warp && warp->stage != WarpStage::Off && Math::Length(Math::Delta(point, warp->target)) <= distance;
                };
                // Le joueur de la mission d'abord : GetPlayers est encore vide avant le premier pas.
                return comes(run.player) || std::ranges::any_of(run.simulation.GetPlayers(), comes);
            };
            const MissionGraph& graph = *run.mission.graph;
            // L'étape qui l'a fait venir : deux branches peuvent donner le même nom à leur groupe, une seule est passée.
            const SpawnNode* spawn = nullptr;
            Entity place = NullEntity;
            for (std::size_t i = 0; i < graph.steps.size() && !spawn; ++i) {
                const auto* candidate = dynamic_cast<const SpawnNode*>(graph.steps[i].node.get());
                if (candidate && candidate->group == group.name && run.mission.steps[i].status != MissionStepState::Status::Idle) {
                    spawn = candidate;
                    place = run.mission.steps[i].place;
                }
            }
            if (!spawn) {
                return false; // étape retirée depuis la sauvegarde : le groupe reste comme il est
            }
            if (group.away > 0) {
                if (!isNear(group.area, AppearDistance)) {
                    return false;
                }
                if (!scene.IsValid(place)) {
                    return std::unexpected(std::format("le lieu où faire apparaître « {} » n'existe plus", group.name));
                }
                auto spawned = SpawnEnemies(scene, run.simulation.GetComponents(), run.simulation.GetPrefabReader(), place,
                                            {.prefab = spawn->prefab, .count = group.away, .distance = spawn->distance, .spread = spawn->spread});
                if (!spawned) {
                    return std::unexpected("ennemis introuvables (" + spawned.error() + ")");
                }
                group.members = std::move(*spawned);
                group.away = 0;
                return true;
            }
            const std::int32_t alive = CountAlive(scene, group.members);
            if (alive == 0 || isNear(group.area, VanishDistance)) {
                return false;
            }
            // Un fuyard peut être loin du lieu, poursuivi par un joueur.
            for (const Entity member : group.members) {
                if (scene.IsValid(member) && isNear(scene.GetWorldPosition(member), VanishDistance)) {
                    return false;
                }
            }
            for (const Entity member : group.members) {
                if (scene.IsValid(member)) {
                    scene.DestroyEntity(member);
                }
            }
            group.members.clear();
            group.away = alive;
            return true;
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
