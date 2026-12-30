#pragma once

#include <Flux/Scene/Components/Core.hpp>

#include <cstdint>

namespace Flux {
    class ComponentRegistry;
    class Scene;
    class Simulation;
}

// Ascenseur : une plateforme qui descend et remonte en portant ceux qui sont dessus (Interagir). Sous un vaisseau, il
// sert de porte d'entrée : il ne descend que vaisseau posé ou amarré, et jusqu'au sol, même en pente.
namespace Game {
    // Sur une entité fixe, là où est le dessus de la plateforme en haut. Ses enfants : la plateforme (collision
    // « Mobile ») et les trappes (LiftHatchComponent). Enfant d'un vaisseau, d'une station, ou posé dans le monde.
    struct LiftComponent
    {
        float travel = 5.0f;    // m, course la plus longue ; moins si le sol est plus haut
        float speed = 1.2f;     // m/s
        float width = 2.0f;     // m, plateforme, selon x
        float depth = 2.0f;     // m, selon z
        float thickness = 0.2f; // m, du dessus de la plateforme à ce qui touche le sol
        float reach = 4.0f;     // m, d'où on l'appelle, autour du centre
        bool lowered = false;   // demandé en bas
        float drop = 0.0f;      // m déjà descendus : enregistrés avec la place de la plateforme (sauvegarde en jeu)
        // Pendant le jeu (non enregistrés).
        float velocity = 0.0f; // m/s, positive vers le bas
        float bottom = -1.0f;  // m, où la descente en cours s'arrêtera ; négatif : pas encore cherché
        bool arrived = false;  // en bas, posée : le sol n'est plus cherché
    };

    // Trappe que l'ascenseur ouvre avant de passer : elle tourne autour de son z.
    struct LiftHatchComponent
    {
        float angle = 90.0f;   // degrés, ouverte
        float duration = 1.2f; // s
        float turned = 0.0f;   // degrés déjà donnés à sa rotation : enregistrés avec elle
    };

    // Câbles qui portent la plateforme : modèle d'un mètre de long vers le bas, étiré selon la descente.
    struct LiftCableComponent
    {
        float length = 1.0f; // m, du modèle
    };

    void RegisterLift(Flux::ComponentRegistry& registry);

    namespace Lifts {
        // Ce qu'Interagir ferait pour ce personnage, à afficher.
        enum class Prompt : std::uint8_t {
            None,
            Call,     // la plateforme est à l'autre bout
            StepOn,   // elle est là : monter dessus
            GoDown,
            GoUp,
            Locked,   // vaisseau en vol, ou pilote aux commandes
        };
        Prompt GetPrompt(const Flux::Scene& scene, Flux::Entity character);

        // Étape Interaction, avant les sièges : Interagir sur la plateforme ou à côté.
        void Interact(Flux::Simulation& simulation);
        // Étape BeforePhysics : plateformes et trappes.
        void Update(Flux::Simulation& simulation, double deltaSeconds);
        // Fin du jeu : en haut, trappes fermées, comme dans l'éditeur.
        void Reset(Flux::Scene& scene);
    }
}
