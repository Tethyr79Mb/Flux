#include "Missions/MissionHistory.hpp"

#include "HoloStyle.hpp"
#include "Missions/Missions.hpp"
#include "Player/Wallet.hpp"

#include <Flux/UI/Context.hpp>

#include <algorithm>
#include <ctime>
#include <format>
#include <limits>
#include <ranges>

namespace Game {
    using namespace Flux;

    std::string FormatMissionTime(std::int64_t time) {
        const auto seconds = static_cast<std::time_t>(time);
        std::tm local{};
#ifdef _WIN32
        const bool read = localtime_s(&local, &seconds) == 0;
#else
        const bool read = localtime_r(&seconds, &local) != nullptr;
#endif
        return read ? std::format("{:02}/{:02}/{} à {:02}:{:02}", local.tm_mday, local.tm_mon + 1, local.tm_year + 1900, local.tm_hour, local.tm_min)
                    : std::string{};
    }

    void DrawMissionHistory(UI::Context& ui, const MissionState& missions) {
        if (missions.history.empty()) {
            ui.Text("Aucune mission accomplie pour l'instant.");
            return;
        }
        std::int64_t earned = 0;
        for (const CompletedMission& mission : missions.history) {
            earned += mission.paid;
        }
        earned = std::min<std::int64_t>(earned, std::numeric_limits<std::int32_t>::max());
        ui.BeginChild("historique", 0.0f, 0.0f, false);
        ui.BeginSection("BILAN");
        const bool full = missions.history.size() >= Missions::MaxHistory; // les plus anciennes ont pu être oubliées
        ui.Stat(full ? "Dernières missions" : "Missions accomplies", std::to_string(missions.history.size()));
        ui.Stat("Crédits gagnés", Wallet::Format(static_cast<std::int32_t>(earned)), HoloStyle::Amber());
        ui.EndSection();
        ui.BeginSection("MISSIONS ACCOMPLIES");
        for (const CompletedMission& mission : missions.history | std::views::reverse) {
            ui.TaskRow(mission.title, mission.paid > 0 ? Wallet::Format(mission.paid) : std::string{}, UI::Context::TaskState::Done, HoloStyle::Amber());
            const std::string time = FormatMissionTime(mission.time);
            ui.HelpText(mission.giver.empty() ? time : mission.giver + ", " + time);
        }
        ui.EndSection();
        ui.EndChild();
    }
}
