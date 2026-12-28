#pragma once

#include "Missions/MissionGraph.hpp"

#include <Flux/Math/WorldPosition.hpp>
#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class Scene;
    class Simulation;
}

// Missions du jeu : parler à un donneur (Interagir), accepter, puis suivre le graphe de sa mission (MissionGraph.hpp)
// jusqu'à une étape de fin. Les briques sur la scène (MissionGiverComponent, Missions::SpawnEnemies...) sont dans
// MissionGiver.hpp, les étapes dans MissionNodes.cpp ; le déroulement est ici, la fenêtre et les indications à l'écran
// au client (MissionsHud.cpp).
namespace Game {
    // Entités apparues pour une mission, retrouvées par leur nom.
    struct MissionGroup
    {
        std::string name;
        std::vector<Flux::Entity> members; // certaines détruites depuis
        std::int32_t total = 0;            // à l'apparition
        Flux::Math::WorldPosition area;    // centre, destination du warp
    };

    // Mission acceptée auprès d'un donneur, une seule à la fois.
    struct ActiveMission
    {
        Flux::Entity giver = Flux::NullEntity;
        std::shared_ptr<const MissionGraph> graph;
        std::vector<MissionStepState> steps; // une par étape du graphe
        std::vector<MissionGroup> groups;
        std::int32_t paid = 0; // crédits déjà versés

        const MissionGroup* FindGroup(std::string_view name) const {
            for (const MissionGroup& group : groups) {
                if (group.name == name) {
                    return &group;
                }
            }
            return nullptr;
        }
    };

    // Missions d'un joueur (PlayerStateComponent) : chacun la sienne.
    struct MissionState
    {
        std::optional<ActiveMission> mission;
        Flux::Entity window = Flux::NullEntity;    // donneur auquel le joueur parle (fenêtre ouverte)
        std::shared_ptr<const MissionGraph> offer; // sa mission, lue à l'ouverture de la fenêtre
        std::string message;                       // « Mission accomplie », en haut de l'écran
        double messageSeconds = 0.0;               // temps d'affichage restant, décompté par l'affichage
    };

    namespace Missions {
        inline constexpr double MessageSeconds = 5.0;

        // Mission d'un donneur : son fichier relu (modifié entre-temps, la nouvelle version est prise), ou ses champs.
        // Une erreur si elle ne peut pas se jouer.
        std::expected<std::shared_ptr<const MissionGraph>, std::string> LoadGraph(const Flux::Simulation& simulation, Flux::Entity giver);

        // Étape Interaction, pour chaque joueur : fait avancer sa mission ; Interagir près d'un donneur ouvre ou ferme
        // la discussion.
        void Interact(Flux::Simulation& simulation, double deltaSeconds);
        // Le joueur accepte la mission du donneur : ses premières étapes s'activent. En cas d'échec, rien ne change.
        std::expected<void, std::string> Accept(Flux::Simulation& simulation, Flux::Entity player, Flux::Entity giver);
        // Le joueur abandonne sa mission : ses groupes repartent avec elle.
        void Abandon(Flux::Simulation& simulation, Flux::Entity player);
        // Sauvegarde rapide : le donneur, l'état des étapes et les groupes (JSON) ; vide sans mission.
        std::string Save(const Flux::Scene& scene, const MissionState& state);
        void Load(Flux::Simulation& simulation, Flux::Entity player, std::string_view data);
    }
}
