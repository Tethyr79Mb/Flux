#include "Missions/MissionGraph.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cassert>
#include <format>
#include <utility>

namespace Game {
    using namespace Flux;

    const MissionNodeType* FindMissionNodeType(std::string_view key) {
        const std::vector<MissionNodeType>& types = GetMissionNodeTypes();
        const auto found = std::ranges::find_if(types, [&](const MissionNodeType& type) { return type.info.key == key; });
        return found != types.end() ? &*found : nullptr;
    }

    int MissionGraph::FindStep(std::string_view id) const {
        const auto found = std::ranges::find(steps, id, &MissionStep::id);
        return found != steps.end() ? static_cast<int>(found - steps.begin()) : -1;
    }

    int MissionGraph::AddStep(std::string id, std::string_view type) {
        const MissionNodeType* found = FindMissionNodeType(type);
        assert(found && "sorte d'étape inconnue");
        steps.push_back({.id = std::move(id), .type = found, .node = found->create(), .position = {},
                         .next = std::vector<std::vector<int>>(found->outputs.size())});
        return static_cast<int>(steps.size()) - 1;
    }

    int MissionGraph::CountLinksTo(int step) const {
        std::ptrdiff_t count = 0;
        for (const MissionStep& from : steps) {
            for (const std::vector<int>& targets : from.next) {
                count += std::ranges::count(targets, step);
            }
        }
        return static_cast<int>(count);
    }

    void MissionGraph::RemoveStep(int step) {
        steps.erase(steps.begin() + step);
        for (MissionStep& from : steps) {
            for (std::vector<int>& targets : from.next) {
                std::erase(targets, step);
                for (int& target : targets) {
                    target -= target > step ? 1 : 0;
                }
            }
        }
    }

    std::vector<int> MissionGraph::GetOrder() const {
        std::vector<int> missing(steps.size(), 0); // liens pas encore passés
        for (std::size_t i = 0; i < steps.size(); ++i) {
            missing[i] = CountLinksTo(static_cast<int>(i));
        }
        std::vector<int> order;
        order.reserve(steps.size());
        std::vector<bool> taken(steps.size(), false);
        while (order.size() < steps.size()) {
            const auto ready = [&](std::size_t i) { return !taken[i] && missing[i] <= 0; };
            std::size_t next = 0;
            while (next < steps.size() && !ready(next)) {
                ++next;
            }
            if (next == steps.size()) { // boucle, dans une mission en chantier : le reste tel quel
                next = static_cast<std::size_t>(std::ranges::find(taken, false) - taken.begin());
            }
            taken[next] = true;
            order.push_back(static_cast<int>(next));
            for (const std::vector<int>& targets : steps[next].next) {
                for (const int target : targets) {
                    --missing[static_cast<std::size_t>(target)];
                }
            }
        }
        return order;
    }

    bool MissionGraph::Leads(int from, int to) const {
        std::vector<bool> seen(steps.size(), false);
        std::vector<int> pending{from};
        while (!pending.empty()) {
            const int step = pending.back();
            pending.pop_back();
            if (step == to) {
                return true;
            }
            if (seen[static_cast<std::size_t>(step)]) {
                continue;
            }
            seen[static_cast<std::size_t>(step)] = true;
            for (const std::vector<int>& targets : steps[static_cast<std::size_t>(step)].next) {
                pending.insert(pending.end(), targets.begin(), targets.end());
            }
        }
        return false;
    }

    namespace {
        using Json = nlohmann::ordered_json; // les clés restent dans l'ordre où on les lit

        constexpr std::string_view FormatName = "flux.mission";

        // Champ facultatif : absent, value ne change pas.
        std::expected<void, std::string> ReadText(const Json& object, const char* key, std::string& value) {
            const auto found = object.find(key);
            if (found == object.end()) {
                return {};
            }
            if (!found->is_string()) {
                return std::unexpected(std::format("« {} » doit être un texte", key));
            }
            value = found->get<std::string>();
            return {};
        }

        std::expected<void, std::string> ReadStep(const Json& entry, MissionGraph& graph) {
            if (!entry.is_object()) {
                return std::unexpected("une étape est un objet { \"id\": ..., \"type\": ... }");
            }
            std::string id;
            std::string type;
            for (const auto& read : {ReadText(entry, "id", id), ReadText(entry, "type", type)}) {
                if (!read) {
                    return read;
                }
            }
            if (id.empty()) {
                return std::unexpected("une étape sans « id »");
            }
            const auto fail = [&id](std::string_view error) { return std::unexpected(std::format("étape « {} » : {}", id, error)); };
            if (graph.FindStep(id) >= 0) {
                return fail("ce nom est déjà pris");
            }
            if (!FindMissionNodeType(type)) {
                return fail(std::format("sorte « {} » inconnue", type));
            }
            for (const auto& [key, value] : entry.items()) {
                if (key != "id" && key != "type" && key != "position" && key != "settings" && key != "next") {
                    return fail(std::format("« {} » inconnu", key));
                }
            }
            MissionStep& step = graph.steps[static_cast<std::size_t>(graph.AddStep(std::move(id), type))];
            const auto failStep = [&step](std::string_view error) {
                return std::unexpected(std::format("étape « {} » : {}", step.id, error));
            };
            if (const auto position = entry.find("position"); position != entry.end()) {
                if (!position->is_array() || position->size() != 2 || !(*position)[0].is_number() || !(*position)[1].is_number()) {
                    return failStep("« position » doit être [x, y]");
                }
                step.position = {(*position)[0].get<float>(), (*position)[1].get<float>()};
            }
            if (const auto settings = entry.find("settings"); settings != entry.end()) {
                Json component = Json::object();
                component[step.type->info.key] = *settings;
                if (auto loaded = SceneSerializer::LoadComponent(step.type->info, step.type->settings(*step.node), component.dump()); !loaded) {
                    return failStep(loaded.error());
                }
            }
            return {};
        }

        // Une fois toutes les étapes lues : un lien peut mener à une étape écrite plus loin.
        std::expected<void, std::string> ReadLinks(const Json& entry, MissionGraph& graph, MissionStep& step) {
            const auto next = entry.find("next");
            if (next == entry.end()) {
                return {};
            }
            const auto fail = [&step](std::string_view error) {
                return std::unexpected(std::format("étape « {} » : {}", step.id, error));
            };
            if (!next->is_object()) {
                return fail("« next » doit être { \"sortie\": [\"étape\", ...] }");
            }
            for (const auto& [key, targets] : next->items()) {
                const auto output = std::ranges::find(step.type->outputs, key, &MissionNodeType::Output::key);
                if (output == step.type->outputs.end()) {
                    return fail(std::format("pas de sortie « {} »", key));
                }
                if (!targets.is_array()) {
                    return fail(std::format("la sortie « {} » doit être une liste d'étapes", key));
                }
                std::vector<int>& links = step.next[static_cast<std::size_t>(output - step.type->outputs.begin())];
                for (const Json& target : targets) {
                    const int index = target.is_string() ? graph.FindStep(target.get<std::string>()) : -1;
                    if (index < 0) {
                        return fail(std::format("lien vers une étape absente ({})", target.dump()));
                    }
                    if (!std::ranges::contains(links, index)) { // un lien en double compterait deux fois pour « Toutes »
                        links.push_back(index);
                    }
                }
            }
            return {};
        }
    }

    std::expected<MissionGraph, std::string> MissionFile::Parse(std::string_view text) {
        const Json document = Json::parse(text, nullptr, false);
        if (document.is_discarded() || !document.is_object()) {
            return std::unexpected("ce n'est pas du JSON valide");
        }
        const auto format = document.find("format");
        if (format == document.end() || !format->is_string() || format->get<std::string>() != FormatName) {
            return std::unexpected("ce n'est pas une mission (« format » : flux.mission)");
        }
        const auto version = document.find("version");
        if (version == document.end() || !version->is_number_integer() || version->get<std::int64_t>() < 1
            || version->get<std::int64_t>() > FormatVersion) {
            return std::unexpected(std::format("« version » inconnue, ce jeu lit jusqu'à {}", FormatVersion));
        }
        MissionGraph graph;
        for (const auto& read : {ReadText(document, "title", graph.title), ReadText(document, "briefing", graph.briefing)}) {
            if (!read) {
                return std::unexpected(read.error());
            }
        }
        const auto steps = document.find("steps");
        if (steps == document.end() || !steps->is_array()) {
            return std::unexpected("« steps » doit être la liste des étapes");
        }
        for (const Json& entry : *steps) {
            if (auto read = ReadStep(entry, graph); !read) {
                return std::unexpected(std::move(read.error()));
            }
        }
        for (std::size_t i = 0; i < graph.steps.size(); ++i) {
            if (auto read = ReadLinks((*steps)[i], graph, graph.steps[i]); !read) {
                return std::unexpected(std::move(read.error()));
            }
        }
        return graph;
    }

    std::string MissionFile::ToString(const MissionGraph& graph) {
        Json steps = Json::array();
        for (const MissionStep& step : graph.steps) {
            Json entry{{"id", step.id}, {"type", step.type->info.key}, {"position", {step.position.x, step.position.y}}};
            if (!step.type->info.fields.empty()) {
                entry["settings"] = Json::parse(SceneSerializer::SaveComponent(step.type->info, step.type->settings(*step.node))).front();
            }
            Json next = Json::object();
            for (std::size_t output = 0; output < step.next.size(); ++output) {
                for (const int target : step.next[output]) {
                    next[step.type->outputs[output].key].push_back(graph.steps[static_cast<std::size_t>(target)].id);
                }
            }
            if (!next.empty()) {
                entry["next"] = std::move(next);
            }
            steps.push_back(std::move(entry));
        }
        const Json document{{"format", std::string(FormatName)}, {"version", FormatVersion}, {"title", graph.title},
                            {"briefing", graph.briefing}, {"steps", std::move(steps)}};
        return document.dump(2) + '\n';
    }

    std::vector<MissionProblem> FindMissionProblems(const MissionGraph& graph) {
        std::vector<MissionProblem> problems;
        // Étapes atteintes depuis le départ, par n'importe quelle sortie.
        std::vector<bool> reached(graph.steps.size(), false);
        std::vector<int> pending;
        int starts = 0;
        for (std::size_t i = 0; i < graph.steps.size(); ++i) {
            if (graph.steps[i].type->family == MissionFamily::Start) {
                ++starts;
                reached[i] = true;
                pending.push_back(static_cast<int>(i));
            }
        }
        if (starts != 1) {
            problems.push_back({-1, starts == 0 ? "il manque l'étape de départ" : "une seule étape de départ est permise"});
        }
        bool ends = false;
        while (!pending.empty()) {
            const MissionStep& step = graph.steps[static_cast<std::size_t>(pending.back())];
            pending.pop_back();
            ends = ends || step.type->family == MissionFamily::End;
            for (const std::vector<int>& targets : step.next) {
                for (const int target : targets) {
                    if (!reached[static_cast<std::size_t>(target)]) {
                        reached[static_cast<std::size_t>(target)] = true;
                        pending.push_back(target);
                    }
                }
            }
        }
        if (!ends) {
            problems.push_back({-1, "aucun chemin ne mène à une étape de fin"});
        }
        for (std::size_t i = 0; i < graph.steps.size(); ++i) {
            const int index = static_cast<int>(i);
            if (!reached[i]) {
                problems.push_back({index, "aucun lien n'y mène depuis le départ"});
            }
            if (graph.steps[i].type->family == MissionFamily::Start && graph.CountLinksTo(index) > 0) {
                problems.push_back({index, "aucun lien ne doit mener au départ"});
            }
            // Une étape ne sert qu'une fois : revenir sur elle bloquerait celles qui attendent tous leurs liens.
            const bool loops = std::ranges::any_of(graph.steps[i].next, [&](const std::vector<int>& targets) {
                return std::ranges::any_of(targets, [&](int target) { return graph.Leads(target, index); });
            });
            if (loops) {
                problems.push_back({index, "un chemin revient sur elle : pas de boucle"});
            }
            if (std::string problem = graph.steps[i].node->FindProblem(graph); !problem.empty()) {
                problems.push_back({index, std::move(problem)});
            }
        }
        return problems;
    }
}
