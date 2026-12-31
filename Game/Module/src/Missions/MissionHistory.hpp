#pragma once

#include <cstdint>
#include <string>

namespace Flux::UI {
    class Context;
}

namespace Game {
    struct MissionState;

    // Page « Accomplies » de la fenêtre des missions (MissionLog.cpp).
    void DrawMissionHistory(Flux::UI::Context& ui, const MissionState& missions);
    // « 29/12/2026 à 20:14 », à l'heure de cet ordinateur ; vide si time (secondes depuis 1970) ne se lit pas.
    std::string FormatMissionTime(std::int64_t time);
}
