#include "Document/EditorSession.hpp"

#include <Flux/Core/Log.hpp>
#include <Flux/Platform/Filesystem.hpp>

#include <nlohmann/json.hpp>

#include <fstream>
#include <string>

namespace FluxEditor {
    using namespace Flux;
    using Json = nlohmann::json;

    namespace {
        std::filesystem::path FilePath() {
            return Platform::GetExecutableDirectory() / "FluxEditor.session.json";
        }

        std::filesystem::path ReadPath(const Json& json, const char* key) {
            const auto found = json.find(key);
            return found != json.end() && found->is_string() ? Platform::PathFromUtf8(found->get<std::string>()) : std::filesystem::path{};
        }

        bool Exists(const std::filesystem::path& path, bool directory) {
            std::error_code error;
            return !path.empty() && (directory ? std::filesystem::is_directory(path, error) : std::filesystem::is_regular_file(path, error));
        }
    }

    EditorSession EditorSession::Load(const std::filesystem::path& project) {
        EditorSession session;
        std::ifstream file(FilePath(), std::ios::binary);
        if (!file.is_open()) {
            return session;
        }
        const Json json = Json::parse(file, nullptr, false);
        if (json.is_discarded() || !json.is_object() || ReadPath(json, "project").lexically_normal() != project.lexically_normal()) {
            return session;
        }
        if (const auto scenes = json.find("scenes"); scenes != json.end() && scenes->is_array()) {
            for (const Json& scene : *scenes) {
                if (scene.is_string()) {
                    std::filesystem::path path = Platform::PathFromUtf8(scene.get<std::string>());
                    if (Exists(path, false)) {
                        session.scenes.push_back(std::move(path));
                    }
                }
            }
        }
        if (std::filesystem::path active = ReadPath(json, "activeScene"); Exists(active, false)) {
            session.activeScene = std::move(active);
        }
        if (std::filesystem::path folder = ReadPath(json, "contentFolder"); Exists(folder, true)) {
            session.contentFolder = std::move(folder);
        }
        if (const auto list = json.find("contentList"); list != json.end() && list->is_boolean()) {
            session.contentList = list->get<bool>();
        }
        if (const auto width = json.find("contentTileWidth"); width != json.end() && width->is_number()) {
            session.contentTileWidth = width->get<float>(); // bornée par ContentBrowser
        }
        return session;
    }

    void EditorSession::Save(const std::filesystem::path& project) const {
        Json scenesJson = Json::array();
        for (const std::filesystem::path& scene : scenes) {
            if (!scene.empty()) {
                scenesJson.push_back(Platform::ToUtf8(scene));
            }
        }
        const Json json{{"format", "flux.editor-session"},
                        {"version", 1},
                        {"project", Platform::ToUtf8(project)},
                        {"scenes", scenesJson},
                        {"activeScene", Platform::ToUtf8(activeScene)},
                        {"contentFolder", Platform::ToUtf8(contentFolder)},
                        {"contentList", contentList},
                        {"contentTileWidth", contentTileWidth}};
        std::ofstream file(FilePath(), std::ios::binary | std::ios::trunc);
        file << json.dump(2);
        if (!file) {
            Log::Warning("session de l'éditeur non enregistrée");
        }
    }
}
