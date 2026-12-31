#include "Missions/MissionEditor.hpp"

#include "GameSim.hpp"
#include "Missions/MissionGiver.hpp"
#include "Missions/MissionGraph.hpp"

#include <Flux/Core/EditorExtensions.hpp>
#include <Flux/Scene/Scene.hpp>

#include <algorithm>
#include <format>
#include <iterator>
#include <utility>

namespace Game {
    using namespace Flux;

    namespace {
        const char* FamilyLabel(MissionFamily family) {
            switch (family) {
                case MissionFamily::Start: return "Départ";
                case MissionFamily::Objective: return "Objectifs";
                case MissionFamily::Action: return "Actions";
                case MissionFamily::Logic: return "Logique";
                case MissionFamily::End: return "Fin";
            }
            return "";
        }

        Math::LinearColor TypeColor(const MissionNodeType& type) {
            switch (type.family) {
                case MissionFamily::Start: return Math::LinearColor::FromSrgb8(46, 125, 80);
                case MissionFamily::Objective: return Math::LinearColor::FromSrgb8(44, 96, 168);
                case MissionFamily::Action: return Math::LinearColor::FromSrgb8(160, 98, 32);
                case MissionFamily::Logic: return Math::LinearColor::FromSrgb8(112, 76, 158);
                case MissionFamily::End: break;
            }
            return type.create()->Succeeds() ? Math::LinearColor::FromSrgb8(46, 125, 80) : Math::LinearColor::FromSrgb8(160, 52, 52);
        }

        // Une mission ouverte dans l'éditeur.
        class MissionDocument final : public GraphDocument {
            public:
            // Mission neuve : le départ et la réussite, reliés, avec la place d'un objectif entre les deux.
            MissionDocument() {
                m_graph.title = "Nouvelle mission";
                const int start = m_graph.AddStep("start", "start");
                const int success = m_graph.AddStep("success", "success");
                Step(success).position = {480.0f, 0.0f};
                Step(start).next[0].push_back(success);
            }

            std::expected<void, std::string> Read(std::string_view text) override {
                auto graph = MissionFile::Parse(text);
                if (!graph) {
                    return std::unexpected(std::move(graph.error()));
                }
                m_graph = std::move(*graph);
                return {};
            }
            std::string Write() const override { return MissionFile::ToString(m_graph); }

            const ComponentInfo& GetSettingsInfo() const override {
                static const ComponentInfo info = [] {
                    ComponentInfo mission;
                    mission.key = "mission";
                    mission.label = "Mission";
                    ComponentBuilder<MissionGraph>(mission)
                        .Field("title", "Titre", &MissionGraph::title)
                        .Field("briefing", "Ordre de mission", &MissionGraph::briefing);
                    return mission;
                }();
                return info;
            }
            void* GetSettings() override { return &m_graph; }

            int GetNodeCount() const override { return static_cast<int>(m_graph.steps.size()); }
            int GetNodeType(int node) const override { return static_cast<int>(Step(node).type - GetMissionNodeTypes().data()); }
            const std::string& GetNodeId(int node) const override { return Step(node).id; }
            Math::Vector2f GetNodePosition(int node) const override { return Step(node).position; }
            void SetNodePosition(int node, Math::Vector2f position) override { Step(node).position = position; }
            void* GetNodeSettings(int node) override { return Step(node).type->settings(*Step(node).node); }
            std::span<const int> GetLinks(int node, int output) const override { return Step(node).next[static_cast<std::size_t>(output)]; }

            int AddNode(int type, Math::Vector2f position) override {
                const std::string& key = GetMissionNodeTypes()[static_cast<std::size_t>(type)].info.key;
                // Nom lisible dans le fichier et dans une sauvegarde : « destroy », « destroy2 »...
                std::string id = key;
                for (int number = 2; m_graph.FindStep(id) >= 0; ++number) {
                    id = std::format("{}{}", key, number);
                }
                const int step = m_graph.AddStep(std::move(id), key);
                Step(step).position = position;
                return step;
            }
            void RemoveNode(int node) override { m_graph.RemoveStep(node); }

            std::expected<void, std::string> Link(int from, int output, int to) override {
                if (Step(to).type->family == MissionFamily::Start) {
                    return std::unexpected("aucun lien ne doit mener au départ");
                }
                if (m_graph.Leads(to, from)) {
                    return std::unexpected("ce lien ferait une boucle : une étape ne sert qu'une fois");
                }
                std::vector<int>& targets = Step(from).next[static_cast<std::size_t>(output)];
                if (!std::ranges::contains(targets, to)) {
                    targets.push_back(to);
                }
                return {};
            }
            void Unlink(int from, int output, int to) override { std::erase(Step(from).next[static_cast<std::size_t>(output)], to); }

            std::vector<GraphProblem> FindProblems() const override {
                std::vector<GraphProblem> problems;
                for (MissionProblem& problem : FindMissionProblems(m_graph)) {
                    problems.push_back({problem.step, std::move(problem.text)});
                }
                return problems;
            }

            private:
            MissionStep& Step(int index) { return m_graph.steps[static_cast<std::size_t>(index)]; }
            const MissionStep& Step(int index) const { return m_graph.steps[static_cast<std::size_t>(index)]; }

            MissionGraph m_graph;
        };

        GraphNodeState ToNodeState(MissionStepState::Status status) {
            switch (status) {
                case MissionStepState::Status::Idle: return GraphNodeState::Idle;
                case MissionStepState::Status::Active: return GraphNodeState::Active;
                case MissionStepState::Status::Done: return GraphNodeState::Done;
                case MissionStepState::Status::Stopped: return GraphNodeState::Stopped;
            }
            return GraphNodeState::Idle;
        }

        bool Watch(Scene& scene, Entity player, std::string_view asset, const GraphDocument& document, std::vector<GraphNodeState>& states) {
            const PlayerStateComponent* state = FindPlayerState(scene, player);
            if (!state) {
                return false;
            }
            for (const ActiveMission& mission : state->missions.active) {
                const auto* giver = scene.IsValid(mission.giver) ? scene.TryGet<MissionGiverComponent>(mission.giver) : nullptr;
                if (!giver || giver->mission != asset) {
                    continue;
                }
                // Par nom : le fichier a pu changer depuis que la mission est acceptée.
                states.assign(static_cast<std::size_t>(document.GetNodeCount()), GraphNodeState::Idle);
                for (std::size_t node = 0; node < states.size(); ++node) {
                    if (const int step = mission.graph->FindStep(document.GetNodeId(static_cast<int>(node))); step >= 0) {
                        states[node] = ToNodeState(mission.steps[static_cast<std::size_t>(step)].status);
                    }
                }
                return true;
            }
            return false;
        }
    }

    void RegisterMissionEditor(EditorExtensions& extensions) {
        GraphKind kind{.name = "Mission", .newLabel = "Nouvelle mission", .extension = ".fluxmission", .icon = UI::Icon::Graph,
                       .nodeTypes = {}, .create = [] { return std::make_unique<MissionDocument>(); }, .watch = Watch};
        for (const MissionNodeType& type : GetMissionNodeTypes()) {
            const bool start = type.family == MissionFamily::Start;
            GraphNodeType& node = kind.nodeTypes.emplace_back();
            node.label = type.info.label;
            node.family = FamilyLabel(type.family);
            node.color = TypeColor(type);
            node.input = !start;
            node.single = start;
            std::ranges::transform(type.outputs, std::back_inserter(node.outputs), &MissionNodeType::Output::label);
            node.settings = &type.info;
        }
        extensions.AddGraphKind(std::move(kind));
    }
}
