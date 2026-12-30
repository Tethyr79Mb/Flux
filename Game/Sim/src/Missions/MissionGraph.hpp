#pragma once

#include <Flux/Math/Vector2.hpp>
#include <Flux/Math/WorldPosition.hpp>
#include <Flux/Scene/ComponentRegistry.hpp>
#include <Flux/Scene/SceneSerializer.hpp>

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Flux {
    class Scene;
    class Simulation;
}

// Mission en graphe (fichier .fluxmission, JSON) : des étapes reliées par leurs sorties. Une étape s'active quand on y
// arrive, puis se termine par une de ses sorties, qui active les suivantes ; plusieurs peuvent être actives à la fois.
// Chacune ne sert qu'une fois par partie : pas de boucle, une mission finit toujours. Le graphe ne change pas pendant
// le jeu : l'état de la partie est dans ActiveMission (Missions.hpp).
//     { "format": "flux.mission", "version": 1, "title": "...", "briefing": "...",
//       "steps": [ { "id": "depart", "type": "start", "position": [0, 0], "next": { "done": ["pirates"] } },
//                  { "id": "pirates", "type": "spawn", "settings": { "group": "pirates" }, "next": { ... } } ] }
namespace Game {
    struct ActiveMission;
    struct MissionGraph;

    // Une étape au travail : la partie, le joueur, sa mission.
    struct MissionRun
    {
        Flux::Simulation& simulation;
        Flux::Entity player;
        ActiveMission& mission;
    };

    // Ce qu'une étape cherche dans la scène avant que la mission commence.
    struct MissionSite
    {
        const Flux::Scene& scene;
        const Flux::SceneSerializer::PrefabReader& prefabs;
        Flux::Entity giver;
    };

    // État d'une étape pendant la partie.
    struct MissionStepState
    {
        // Stopped : arrêtée avant sa fin, une autre branche étant arrivée la première.
        enum class Status : std::uint8_t { Idle, Active, Done, Stopped };
        Status status = Status::Idle;
        std::int32_t arrivals = 0;                // liens arrivés jusqu'à elle
        double seconds = 0.0;                     // temps passé active
        Flux::Entity place = Flux::NullEntity;    // rendu par MissionNode::Resolve
    };

    // Objectif en cours, pour l'affichage.
    struct MissionObjective
    {
        std::string text;                                 // « 1/3 ennemis détruits »
        double distance = 0.0;                            // m, de l'œil au but ; vaut avec marker
        std::optional<Flux::Math::WorldPosition> marker;  // marque à l'écran
        bool enemy = false;                               // losange d'un ennemi, sinon cercle d'un lieu
    };

    // Réglages et travail d'une étape. Une classe par sorte (MissionNodes.cpp), sans état : il est dans MissionStepState.
    class MissionNode {
        public:
        // Rendu par Start et Update : numéro de la sortie prise, ou l'étape continue.
        static constexpr int Waiting = -1;
        using Result = std::expected<int, std::string>;

        virtual ~MissionNode() = default;

        // Avant de commencer (et après une sauvegarde relue) : l'entité dont dépend l'étape, NullEntity si aucune. Une
        // erreur refuse la mission entière, au lieu de la bloquer en route.
        virtual std::expected<Flux::Entity, std::string> Resolve(const MissionSite&) const { return Flux::Entity{Flux::NullEntity}; }
        // L'étape s'active.
        virtual Result Start(MissionRun&, MissionStepState&) const { return 0; }
        // À chaque pas tant qu'elle est active.
        virtual Result Update(MissionRun&, MissionStepState&) const { return Waiting; }

        // Objectif actif : ce que l'écran montre, et où mène le warp.
        virtual std::optional<MissionObjective> Describe(const Flux::Scene&, const ActiveMission&, const MissionStepState&,
                                                         const Flux::Math::WorldPosition& /*eye*/) const {
            return std::nullopt;
        }
        virtual std::optional<Flux::Math::WorldPosition> GetWarpPoint(const Flux::Scene&, const ActiveMission&, const MissionStepState&) const {
            return std::nullopt;
        }
        // Ce que l'étape demande, sans la scène (fenêtre du donneur, étapes faites ou à venir du journal) ; vide : rien.
        virtual std::string Summarize(const MissionGraph&) const { return {}; }
        // Réglage impossible, vu sans la scène ; vide : rien à dire.
        virtual std::string FindProblem(const MissionGraph&) const { return {}; }
        // Étape de fin : réussite ou échec.
        virtual bool Succeeds() const { return true; }
    };

    enum class MissionFamily : std::uint8_t { Start, Objective, Action, Logic, End };
    // Liens qu'il faut pour activer une étape : le premier arrivé, tous, ou le premier en arrêtant les étapes encore
    // actives qui y mènent.
    enum class MissionArrival : std::uint8_t { Any, All, First };

    // Sorte d'étape : ses noms, ses sorties et ses réglages, décrits comme les champs d'un composant.
    struct MissionNodeType
    {
        struct Output
        {
            std::string key;   // dans le fichier
            std::string label; // dans l'éditeur
        };
        MissionFamily family = MissionFamily::Action;
        MissionArrival arrival = MissionArrival::Any;
        std::vector<Output> outputs;
        Flux::ComponentInfo info; // clé, nom et champs
        std::function<std::unique_ptr<MissionNode>()> create;
        std::function<void*(MissionNode&)> settings; // instance que lisent les champs de info
    };

    // Toutes les sortes, dans l'ordre du menu de l'éditeur : une table fixe du jeu (MissionNodes.cpp).
    const std::vector<MissionNodeType>& GetMissionNodeTypes();
    const MissionNodeType* FindMissionNodeType(std::string_view key);

    struct MissionStep
    {
        std::string id; // unique dans la mission ; la sauvegarde s'en sert
        const MissionNodeType* type = nullptr;
        std::unique_ptr<MissionNode> node;
        Flux::Math::Vector2f position;      // dans l'éditeur
        std::vector<std::vector<int>> next; // par sortie de type : indices des étapes qu'elle active
    };

    struct MissionGraph
    {
        std::string title;
        std::string briefing;
        std::vector<MissionStep> steps;

        int FindStep(std::string_view id) const; // -1 : aucune
        // Ajoute une étape de cette sorte, qui doit exister ; rend son indice.
        int AddStep(std::string id, std::string_view type);
        int CountLinksTo(int step) const;
        // Retire l'étape et les liens qui y mènent ; les indices des suivantes baissent d'un.
        void RemoveStep(int step);
        // Étapes dans l'ordre de la partie : chacune après toutes celles qui y mènent, sinon dans l'ordre du fichier.
        std::vector<int> GetOrder() const;
        // Un chemin mène de from à to (vrai aussi si c'est la même étape).
        bool Leads(int from, int to) const;
    };

    // Défaut d'une mission lisible mais pas jouable ; step -1 : la mission entière.
    struct MissionProblem
    {
        int step = -1;
        std::string text;
    };

    namespace MissionFile {
        inline constexpr int FormatVersion = 1;

        // Erreur (quoi et où, en français) : texte abîmé, sorte ou réglage inconnu, lien vers une étape absente.
        std::expected<MissionGraph, std::string> Parse(std::string_view text);
        std::string ToString(const MissionGraph& graph);
    }
    // Vide : la mission peut se jouer. À part de Parse, pour que l'éditeur ouvre une mission en chantier.
    std::vector<MissionProblem> FindMissionProblems(const MissionGraph& graph);
}
