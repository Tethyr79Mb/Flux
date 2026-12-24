#pragma once

#include "Experience.hpp"

#include <Flux/Scene/Components.hpp>

namespace Flux {
    class ComponentRegistry;
    class Scene;
    class Simulation;
}

// Attributs du personnage (force, agilité, endurance) et souffle. Une note de 5 laisse le personnage tel que réglé dans
// son composant « Personnage » ; chaque point au-dessus ou en dessous change ses effets de PerPoint. Portés par le
// personnage : la sauvegarde rapide les garde et le serveur les envoie au client.
//
// Un attribut de plus : un champ ici, une ligne dans Register, et son effet dans Update.
namespace Game {
    struct AttributesComponent
    {
        // Notes de Min à Max.
        float strength = 5.0f;  // hauteur du saut
        float agility = 5.0f;   // course, démarrages et arrêts
        float endurance = 5.0f; // durée de course
        // Souffle, de 0 (à bout) à 1 : courir le vide, le reste le remplit.
        float breath = 1.0f;
        // Mètres courus depuis la dernière note d'endurance gagnée.
        float enduranceExperience = 0.0f;
    };

    namespace Attributes {
        inline constexpr float Min = 1.0f;
        inline constexpr float Max = 10.0f;
        inline constexpr float Average = 5.0f;
        inline constexpr float PerPoint = 0.04f;

        inline constexpr float RunSeconds = 30.0f;     // course d'un souffle plein, endurance moyenne
        inline constexpr float RecoverySeconds = 12.0f; // de vide à plein
        // À bout de souffle, on ne recourt qu'à partir de là : sinon la course reprendrait par à-coups d'un pas.
        inline constexpr float RecoveredBreath = 0.25f;

        // Endurance : 10 km de course pour passer de 5 à 6, moitié plus pour chaque point suivant (132 km de 5 à 10).
        inline constexpr Experience::Curve EnduranceCurve{.cost = 10'000.0f, .reference = Average, .growth = 1.5f, .max = Max};

        // Facteur des effets d'une note : 1 à Average.
        float GetFactor(float rating);

        // Enregistre AttributesComponent (« attributes »).
        void Register(Flux::ComponentRegistry& registry);
        // Avant la physique : souffle et expérience de chaque joueur, puis effets de ses attributs sur son personnage. Un joueur sans
        // attributs reçoit les moyens (scènes et prefabs d'avant).
        void Update(Flux::Simulation& simulation, double deltaSeconds);
        // Fin du jeu : personnages comme réglés.
        void Reset(Flux::Scene& scene);
    }
}
