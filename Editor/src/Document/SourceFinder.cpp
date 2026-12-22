#include "Document/SourceFinder.hpp"

#include <fstream>
#include <regex>
#include <string>
#include <vector>

namespace FluxEditor {
    namespace {
        // Fichiers C++ des dossiers de code, sans les assets (gros, sans code).
        std::vector<std::filesystem::path> SourceFiles(const std::filesystem::path& root, std::string_view extension) {
            std::vector<std::filesystem::path> files;
            for (const char* folder : {"Sim", "Engine", "Game"}) {
                std::error_code error;
                std::filesystem::recursive_directory_iterator it(root / folder, error);
                for (; !error && it != std::filesystem::recursive_directory_iterator(); it.increment(error)) {
                    const std::filesystem::path& path = it->path();
                    if (it->is_directory(error)) {
                        const std::string name = path.filename().string();
                        if (name == "assets" || name.starts_with('.')) {
                            it.disable_recursion_pending();
                        }
                    } else if (path.extension() == extension) {
                        files.push_back(path);
                    }
                }
            }
            return files;
        }

        struct FoundLine
        {
            int number = 0;
            std::string text;
        };

        // Première ligne de file qui correspond à pattern.
        std::optional<FoundLine> FindLine(const std::filesystem::path& file, const std::regex& pattern) {
            std::ifstream stream(file);
            FoundLine line;
            while (std::getline(stream, line.text)) {
                ++line.number;
                if (std::regex_search(line.text, pattern)) {
                    return line;
                }
            }
            return std::nullopt;
        }

        std::string EscapeRegex(std::string_view text) {
            static const std::regex special(R"([.^$|()\[\]{}*+?\\])");
            return std::regex_replace(std::string(text), special, R"(\$&)");
        }
    }

    std::optional<SourceLocation> FindComponentSource(const std::filesystem::path& root, std::string_view key) {
        if (key.empty()) {
            return std::nullopt;
        }
        // registry.Register<WarpDriveComponent>("warpDrive", ...)
        const std::regex registration(R"(Register<\s*([\w:]+)\s*>\s*\(\s*")" + EscapeRegex(key) + R"(")");
        for (const std::filesystem::path& file : SourceFiles(root, ".cpp")) {
            const std::optional<FoundLine> line = FindLine(file, registration);
            std::smatch match;
            if (!line || !std::regex_search(line->text, match, registration)) {
                continue;
            }
            std::string type = match[1].str();
            if (const std::size_t colons = type.rfind("::"); colons != std::string::npos) {
                type.erase(0, colons + 2);
            }
            // La définition (pas une déclaration anticipée « struct X; »).
            const std::regex definition(R"(^\s*(struct|class)\s+(\w+\s+)?)" + type + R"(\b[^;]*$)");
            for (const char* extension : {".hpp", ".cpp"}) {
                for (const std::filesystem::path& candidate : SourceFiles(root, extension)) {
                    if (const std::optional<FoundLine> at = FindLine(candidate, definition)) {
                        return SourceLocation{candidate, at->number};
                    }
                }
            }
            return SourceLocation{file, line->number};
        }
        return std::nullopt;
    }
}
