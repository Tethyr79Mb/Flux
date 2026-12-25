#include "Flux/Core/Diagnostics.hpp"

#include "Flux/Core/Log.hpp"
#include "Flux/Platform/Filesystem.hpp"
#include "Platform/CrashHandler.hpp"

#include <algorithm>
#include <format>
#include <functional>
#include <vector>

namespace Flux {
    namespace {
        constexpr std::size_t KeptReports = 10;
        // Copies du programme lancées en même temps (deux clients pour essayer le réseau) : un journal chacune.
        constexpr int MaxCopies = 9;

        // Les rapports les plus récents seulement : un .dmp pèse quelques Mo. La date du nom donne l'ordre.
        void RemoveOldReports(const std::filesystem::path& directory, const std::string& prefix) {
            std::vector<std::string> reports;
            std::error_code error;
            for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
                const std::string name = Platform::ToUtf8(entry.path().filename());
                if (name.starts_with(prefix) && name.ends_with(".txt")) {
                    reports.push_back(name.substr(0, name.size() - 4));
                }
            }
            std::ranges::sort(reports, std::greater{});
            for (std::size_t i = KeptReports; i < reports.size(); ++i) {
                std::filesystem::remove(directory / Platform::PathFromUtf8(reports[i] + ".txt"), error);
                std::filesystem::remove(directory / Platform::PathFromUtf8(reports[i] + ".dmp"), error);
            }
        }

        std::filesystem::path OpenLog(const std::filesystem::path& directory, const DiagnosticsDesc& desc) {
            for (int copy = 1; copy <= MaxCopies; ++copy) {
                const std::string name = copy == 1 ? desc.program : std::format("{} ({})", desc.program, copy);
                const std::filesystem::path file = directory / Platform::PathFromUtf8(name + ".log");
                std::error_code error;
                if (std::filesystem::exists(file, error)) {
                    std::filesystem::rename(file, directory / Platform::PathFromUtf8(name + ".precedent.log"), error);
                    if (error) {
                        continue; // tenu par une autre copie encore lancée : ne pas effacer son journal
                    }
                }
                if (Log::WriteToFile(file)) {
                    return file;
                }
            }
            return {};
        }
    }

    void StartDiagnostics(const DiagnosticsDesc& desc) {
        const std::filesystem::path directory =
            desc.directory.empty() ? Platform::GetExecutableDirectory() / "Journaux" : desc.directory;
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        const std::string title = desc.version.empty() ? desc.program : desc.program + " " + desc.version;
        const std::filesystem::path log = OpenLog(directory, desc);
        if (log.empty()) {
            Log::Warning("Journal : impossible d'écrire dans {}", Platform::ToUtf8(directory));
        } else {
            Log::Info("{}, journal dans {}", title, Platform::ToUtf8(log));
        }
        const std::string prefix = desc.program + "-plantage-";
        RemoveOldReports(directory, prefix);
        Platform::InstallCrashHandler({.reportPrefix = directory / Platform::PathFromUtf8(prefix),
                                       .logFile = log,
                                       .title = title,
                                       .showMessage = desc.showMessage});
    }
}
