#pragma once

#include <Flux/Math/WorldPosition.hpp>
#include <Flux/Scene/Components/Core.hpp>
#include <Flux/Scene/SceneSerializer.hpp>

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class ComponentRegistry;
    class Scene;
}

// Composant et briques des missions du jeu (sortis du moteur le 2026-11-01).
namespace Game {
    // Sorte de mission d'un donneur.
    //  - Destroy : détruire un groupe d'ennemis qui apparaît à distance mètres devant la station où il se trouve (le -z
    //    de son vaisseau ; sans vaisseau, le sien), répartis sur un cercle de spread mètres. Chaque ennemi est un
    //    exemplaire de enemyPrefab (un vaisseau qui n'a pas de points de vie en reçoit) ; sans prefab, un cube rouge.
    //  - Reach (reconnaissance) : aller à moins de arrival mètres du même point, devant la station.
    //  - Deliver (livraison) : se poser sur la planète nommée destination (vaisseau au sol, ou à pied sur elle).
    enum class MissionKind : std::uint8_t { Destroy, Reach, Deliver };

    // Donneur de missions (un personnage non joueur) : à moins de reach mètres, F ouvre sa fenêtre de mission. Sa mission
    // est le graphe du fichier mission ; sans fichier, un petit graphe fait des autres champs (MissionNodes.hpp,
    // MakeGraph), dont reward crédits versés au portefeuille du joueur à la fin.
    struct MissionGiverComponent
    {
        std::string mission;         // .fluxmission, relatif aux assets
        MissionKind kind = MissionKind::Destroy;
        std::string title = "Chasse aux pirates";
        std::string briefing = "Des pirates rôdent près de la station. Détruisez tout le groupe.";
        std::string enemyPrefab;     // relatif aux assets (.prefab.json)
        std::int32_t enemyCount = 3;
        std::int32_t reward = 5000;  // crédits
        float distance = 500000.0f;  // m, de la station au centre du groupe : loin, on y va en warp
        float spread = 60.0f;        // m, rayon du cercle des ennemis
        float reach = 2.5f;          // m, du joueur au donneur pour lui parler
        float arrival = 2000.0f;     // m, Reach : distance du point qui compte comme atteint
        std::string destination;     // Deliver : nom de la planète où se poser
    };

    // Enregistre MissionGiverComponent (« missionGiver », même nom qu'au temps du moteur : les scènes se relisent).
    void RegisterMissionGiver(Flux::ComponentRegistry& registry);

    // Groupe d'ennemis à faire apparaître : count exemplaires de prefab (vide : des drones) à distance mètres devant une
    // station, sur un cercle de spread mètres.
    struct EnemyGroup
    {
        std::string prefab;
        std::int32_t count = 3;
        float distance = 500000.0f;
        float spread = 60.0f;
    };

    // Briques des missions sur la scène ; leur déroulement est dans Missions.cpp, les étapes dans MissionNodes.cpp.
    namespace Missions {
        // Donneur de missions à portée du personnage (le plus proche), NullEntity sinon.
        Flux::Entity FindGiver(const Flux::Scene& scene, Flux::Entity player);
        // Station du donneur (son vaisseau), ou lui-même hors de tout vaisseau : les lieux se comptent devant elle.
        Flux::Entity GetStation(const Flux::Scene& scene, Flux::Entity giver);
        // Point à distance mètres devant (-z) cette entité.
        Flux::Math::WorldPosition GetPointAhead(const Flux::Scene& scene, Flux::Entity frame, float distance);

        // La planète (PlanetComponent) de ce nom ; NullEntity si aucune.
        Flux::Entity FindPlanet(const Flux::Scene& scene, std::string_view name);
        // Où mène le warp vers cette planète : à 15 km au-dessus de ses plus hautes montagnes, du côté de la station.
        Flux::Math::WorldPosition GetApproach(const Flux::Scene& scene, Flux::Entity planet, Flux::Entity station);
        // Le sol (ou la mer) sous ce point : la marque de l'objectif. Refait le relief à chaque appel, environ 30 µs.
        Flux::Math::WorldPosition GetLandingPoint(const Flux::Scene& scene, Flux::Entity planet, Flux::Entity station);
        // Le joueur est posé sur la planète (son vaisseau au sol, ou lui à pied, près du relief).
        bool HasLanded(const Flux::Scene& scene, Flux::Entity player, Flux::Entity planet);

        // Fait apparaître le groupe devant frame, à la racine de la scène, tourné vers elle ; rend leurs racines.
        // Un prefab illisible : rien n'apparaît, et le message d'erreur.
        std::expected<std::vector<Flux::Entity>, std::string> SpawnEnemies(Flux::Scene& scene, const Flux::ComponentRegistry& components,
                                                                           const Flux::SceneSerializer::PrefabReader& prefabs,
                                                                           Flux::Entity frame, const EnemyGroup& group);

        // Ennemis au sol d'une planète, sous le point de GetApproach. Ils n'apparaissent qu'à l'approche du joueur : à moins
        // de GroundSpawnDistance mètres de l'axe et de GroundSpawnAltitude mètres au-dessus du plus haut relief.
        inline constexpr double GroundSpawnDistance = 3000.0;
        inline constexpr double GroundSpawnAltitude = 20000.0;
        bool IsNearGroundEnemies(const Flux::Scene& scene, Flux::Entity player, Flux::Entity planet, Flux::Entity station);
        // Pose le groupe (distance ne sert pas) sur le relief, en cercle ; chacun reçoit RaiderComponent et des points de
        // vie s'il n'en a pas. Un prefab illisible : rien n'apparaît, et le message d'erreur.
        std::expected<std::vector<Flux::Entity>, std::string> SpawnGroundEnemies(Flux::Scene& scene, const Flux::ComponentRegistry& components,
                                                                                 const Flux::SceneSerializer::PrefabReader& prefabs,
                                                                                 Flux::Entity planet, Flux::Entity station, const EnemyGroup& group);

        // Ennemis encore là (pas détruits).
        int CountAlive(const Flux::Scene& scene, std::span<const Flux::Entity> enemies);
    }
}
