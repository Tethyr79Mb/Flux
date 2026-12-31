#pragma once

#include "Missions/MissionGraph.hpp"

#include <cstdint>
#include <optional>

// Les sortes d'étapes elles-mêmes sont dans MissionNodes.cpp (GetMissionNodeTypes).
namespace Game {
    struct MissionGiverComponent;

    namespace Missions {
        // Mission d'un donneur sans fichier, faite de ses champs : faire apparaître et détruire un groupe, atteindre un
        // point ou se poser, puis payer.
        MissionGraph MakeGraph(const MissionGiverComponent& giver);
        // Crédits versés par la mission ; nullopt si plusieurs étapes paient (selon le chemin suivi).
        std::optional<std::int32_t> GetReward(const MissionGraph& graph);
        // Ennemis que ses étapes peuvent faire apparaître, tous chemins confondus.
        std::int32_t CountEnemies(const MissionGraph& graph);
    }
}
