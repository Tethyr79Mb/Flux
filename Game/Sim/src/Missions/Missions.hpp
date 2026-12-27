#pragma once

#include <Flux/Math/WorldPosition.hpp>
#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class Scene;
    class Simulation;
}

// Missions du jeu : parler à un donneur (Interagir), accepter, puis détruire le groupe d'ennemis, atteindre le point ou se
// poser sur la planète (MissionKind). Les
// briques (MissionGiverComponent, Missions::SpawnEnemies...) sont dans MissionGiver.hpp ; le déroulement est ici, la
// fenêtre et les indications à l'écran au client (MissionsHud.cpp).
namespace Game {
    struct SimState;
    enum class MissionKind : std::uint8_t;

    // Mission acceptée auprès d'un donneur, une seule à la fois.
    struct ActiveMission
    {
        Flux::Entity giver = Flux::NullEntity;
        std::string title;
        std::vector<Flux::Entity> enemies; // Destroy : encore à détruire
        Flux::Math::WorldPosition area;    // destination du warp : où sont les ennemis, le point à atteindre, au-dessus de la planète
        std::int32_t reward = 0;           // crédits, lus sur le donneur à l'acceptation
        MissionKind kind{};
        Flux::Entity destination = Flux::NullEntity; // Deliver : la planète
        double arrival = 0.0;                        // Reach : m
    };

    // Missions d'un joueur (PlayerStateComponent) : chacun la sienne.
    struct MissionState
    {
        std::optional<ActiveMission> mission;
        Flux::Entity window = Flux::NullEntity; // donneur auquel le joueur parle (fenêtre ouverte)
        std::string message;                    // « Mission accomplie », en haut de l'écran
        double messageSeconds = 0.0;            // temps d'affichage restant, décompté par l'affichage
    };

    namespace Missions {
        inline constexpr double MessageSeconds = 5.0;

        // Étape Interaction, pour chaque joueur : mission accomplie (récompense versée) quand tous ses ennemis sont détruits ; Interagir
        // près d'un donneur ouvre ou ferme la discussion.
        void Interact(Flux::Simulation& simulation);
        // Le joueur accepte la mission du donneur : son groupe d'ennemis apparaît. En cas d'échec, rien ne change.
        std::expected<void, std::string> Accept(Flux::Simulation& simulation, Flux::Entity player, Flux::Entity giver);
        // Le joueur abandonne sa mission : son groupe repart avec elle.
        void Abandon(Flux::Simulation& simulation, Flux::Entity player);
        // Sauvegarde rapide : le donneur puis les ennemis encore en vie, par identifiant ; vide sans mission.
        std::string Save(const Flux::Scene& scene, const MissionState& state);
        void Load(Flux::Simulation& simulation, Flux::Entity player, std::string_view data);
    }
}
