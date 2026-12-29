#pragma once

#include "Missions/MissionGraph.hpp"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

// Les sortes d'étapes elles-mêmes sont dans MissionNodes.cpp (GetMissionNodeTypes).
namespace Game {
    struct MissionGiverComponent;
    struct MissionGroup;

    namespace Missions {
        // Mission d'un donneur sans fichier, faite de ses champs : faire apparaître et détruire un groupe, atteindre un
        // point ou se poser, puis payer.
        MissionGraph MakeGraph(const MissionGiverComponent& giver);
        // Crédits versés par la mission ; nullopt si plusieurs étapes paient (selon le chemin suivi).
        std::optional<std::int32_t> GetReward(const MissionGraph& graph);
        // Ennemis encore à détruire, dans la scène ou pas.
        std::int32_t CountLeft(const Flux::Scene& scene, const MissionGroup& group);
        // Fait apparaître le groupe quand un joueur, n'importe lequel, lance le warp vers son lieu (choix de Bruno : le temps du
        // voyage, ils se chargent) ou s'en approche sans warp, à moins de AppearDistance. Le retire quand plus personne n'y va
        // ni n'est à moins de VanishDistance du lieu ou de l'un d'eux. Revenus, les survivants repartent de ce lieu, en pleine
        // forme. true : il vient de changer ; une erreur si le groupe ne peut plus apparaître.
        inline constexpr double AppearDistance = 50000.0;
        inline constexpr double VanishDistance = 80000.0; // plus loin : pas d'aller-retour à la limite
        inline constexpr double GroupCheckInterval = 0.25; // s
        std::expected<bool, std::string> UpdateGroup(MissionRun& run, MissionGroup& group);
        // Ennemis que ses étapes peuvent faire apparaître, tous chemins confondus.
        std::int32_t CountEnemies(const MissionGraph& graph);
    }
}
