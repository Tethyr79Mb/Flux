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
    struct PlayerStateComponent;

    // Ennemis d'une mission, retrouvés par leur nom. Ils ne sont dans la scène que si un joueur est près d'eux
    // (Missions::UpdateGroup) : le serveur ne simule pas ceux que personne ne voit.
    struct MissionGroup
    {
        std::string name;
        std::vector<Flux::Entity> members; // dans la scène, certaines détruites depuis
        std::int32_t away = 0;             // encore à détruire, mais pas dans la scène ; members est alors vide
        std::int32_t total = 0;            // au début
        Flux::Math::WorldPosition area;    // centre, destination du warp
        double unchecked = 0.0;            // s depuis la dernière recherche d'un joueur proche
    };

    // Mission acceptée auprès d'un donneur.
    struct ActiveMission
    {
        std::uint32_t id = 0; // la désigne dans MissionState et MissionRequest, jamais réutilisé ; 0 : aucune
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

    // Mission accomplie, pour l'historique. Des textes, pas d'entité ni de graphe : le donneur et le fichier ont pu changer.
    struct CompletedMission
    {
        std::string title;
        std::string giver;
        std::int32_t paid = 0;  // crédits
        std::int64_t time = 0;  // secondes depuis 1970 (UTC)
        bool operator==(const CompletedMission&) const = default;
    };

    // Ce que le joueur demande depuis une fenêtre : fait au pas suivant par Missions::Interact, ici ou sur le serveur
    // (MessageType::MissionRequest).
    struct MissionRequest
    {
        enum class Kind : std::uint8_t { Accept, CloseWindow, Abandon, Track };
        Kind kind = Kind::CloseWindow; // Accept et CloseWindow : la fenêtre du donneur
        std::uint32_t mission = 0;     // Abandon et Track : ActiveMission::id
    };

    // Missions d'un joueur (PlayerStateComponent) : chacun les siennes. Chez le client d'un serveur, une copie de celles
    // du serveur (Missions::ReadUpdate), que l'affichage lit comme en solo.
    struct MissionState
    {
        std::vector<ActiveMission> active; // dans l'ordre où il les a acceptées, au plus Missions::MaxActive
        // Mission suivie : ses objectifs, ses marques et sa destination de warp sont montrés. 0 seulement sans mission.
        std::uint32_t tracked = 0;
        std::uint32_t lastId = 0;
        std::vector<CompletedMission> history; // de la plus ancienne à la plus récente, au plus Missions::MaxHistory
        Flux::Entity window = Flux::NullEntity;    // donneur auquel le joueur parle (fenêtre ouverte)
        std::shared_ptr<const MissionGraph> offer; // sa mission, lue à l'ouverture de la fenêtre
        std::string message;                       // « Mission accomplie », en haut de l'écran
        double messageSeconds = 0.0;               // temps d'affichage restant, décompté par l'affichage
        std::optional<MissionRequest> request;
        bool changed = true;                       // serveur : à envoyer à son client (TakeUpdate)

        const ActiveMission* Find(std::uint32_t id) const {
            for (const ActiveMission& mission : active) {
                if (mission.id == id) {
                    return &mission;
                }
            }
            return nullptr;
        }
        const ActiveMission* GetTracked() const { return Find(tracked); }
        // Celle de ce donneur : une seule à la fois.
        const ActiveMission* FindFrom(Flux::Entity giver) const {
            for (const ActiveMission& mission : active) {
                if (mission.giver == giver) {
                    return &mission;
                }
            }
            return nullptr;
        }
    };

    namespace Missions {
        inline constexpr double MessageSeconds = 5.0;
        inline constexpr std::size_t MaxActive = 5; // par joueur
        inline constexpr std::size_t MaxHistory = 50; // au-delà, la plus ancienne est oubliée : sauvegarde et réseau restent petits

        // Mission d'un donneur : son fichier relu (modifié entre-temps, la nouvelle version est prise), ou ses champs.
        // Une erreur si elle ne peut pas se jouer.
        std::expected<std::shared_ptr<const MissionGraph>, std::string> LoadGraph(const Flux::Simulation& simulation, Flux::Entity giver);

        // Étape Interaction, pour chaque joueur : fait ce qu'il demande, avance ses missions ; Interagir près d'un donneur
        // ouvre ou ferme la discussion.
        void Interact(Flux::Simulation& simulation, double deltaSeconds);
        // Réponse du joueur dans la fenêtre du donneur, faite au pas suivant. Joué ici, la fenêtre reste ouverte jusqu'à ce pas :
        // Accepter ne vaut que devant un donneur. Chez le client d'un serveur (replicated), qui a la sienne, elle se ferme aussitôt.
        void AnswerWindow(MissionState& state, const MissionRequest& request, bool replicated);

        // Mission du joueur qui empêche de prendre celle de ce donneur : la sienne, ou le même fichier pris chez un autre.
        const ActiveMission* FindRunning(const Flux::Scene& scene, const MissionState& state, Flux::Entity giver);
        // Le joueur accepte la mission du donneur : ses premières étapes s'activent ; elle est suivie s'il n'en suivait
        // aucune. En cas d'échec, rien ne change.
        std::expected<void, std::string> Accept(Flux::Simulation& simulation, Flux::Entity player, Flux::Entity giver);
        // Le joueur abandonne une mission : ses groupes repartent avec elle. La suivante de la liste est alors suivie.
        void Abandon(Flux::Simulation& simulation, Flux::Entity player, std::uint32_t mission);
        void AbandonAll(Flux::Simulation& simulation, Flux::Entity player);
        void Track(const Flux::Scene& scene, PlayerStateComponent& state, std::uint32_t mission);
        // Sauvegarde rapide : pour chaque mission, le donneur, l'état des étapes et les groupes (JSON) ; vide sans mission.
        std::string Save(const Flux::Scene& scene, const MissionState& state);
        void Load(Flux::Simulation& simulation, Flux::Entity player, std::string_view data);

        // Une mission ou ses étapes ont changé : destination du warp, et envoi au client.
        void MarkChanged(const Flux::Scene& scene, PlayerStateComponent& state);
        // Serveur : fenêtre, missions et message du joueur pour son client (JSON), nullopt si rien n'a changé depuis
        // l'appel précédent. À envoyer après les entités que les missions ont fait apparaître.
        std::optional<std::string> TakeUpdate(const Flux::Scene& scene, MissionState& state);
        // Client : remplace la copie du joueur par ce que dit le serveur. Un texte abîmé ne change rien.
        std::expected<void, std::string> ReadUpdate(Flux::Scene& scene, Flux::Entity player, std::string_view text);
        // Client : temps des étapes en cours, pour les minuteries affichées ; le serveur seul les termine.
        void AdvanceClocks(MissionState& state, double deltaSeconds);
    }
}
