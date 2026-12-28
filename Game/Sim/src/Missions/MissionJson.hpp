#pragma once

#include <nlohmann/json_fwd.hpp>

namespace Flux {
    class Scene;
}

namespace Game {
    struct ActiveMission;
}

// Avancement d'une mission en JSON : crédits versés, étapes par nom, groupes par identifiants de leurs entités. Commun à
// la sauvegarde rapide (Missions::Save) et au réseau (Missions::TakeUpdate) ; ni le graphe ni le donneur.
namespace Game::MissionJson {
    nlohmann::json Write(const Flux::Scene& scene, const ActiveMission& mission);
    // mission a déjà son graphe et une étape d'état par étape. Une étape retirée depuis est ignorée ; un texte abîmé lève
    // une exception de nlohmann.
    void Read(const Flux::Scene& scene, const nlohmann::json& data, ActiveMission& mission);
}
